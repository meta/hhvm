// Copyright (c) Facebook, Inc. and its affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

use std::fs::File;
use std::io::Write;
use std::io::stdout;
use std::path::Path;
use std::path::PathBuf;
use std::sync::Arc;

use anyhow::Context;
use anyhow::Result;
use clap::Args;
use clap::Parser;
use compile::EnvFlags;
use compile::NativeEnv;
use compile::Profile;
use decl_provider::DeclProvider;
use decl_provider::SelfProvider;
use hhvm_options::HhvmOptions;
use multifile_rust as multifile;
use options::HhbcFlags;
use options::Hhvm;
use options::ParserOptions;
use parking_lot::Mutex;
use parser_core_types::source_text::SourceText;
use rayon::prelude::*;
use relative_path::Prefix;
use relative_path::RelativePath;

use crate::FileOpts;
use crate::util::SyncWrite;

#[derive(Args, Debug)]
pub struct Opts {
    /// Output file. Creates it if necessary
    #[clap(short = 'o')]
    output_file: Option<PathBuf>,

    #[command(flatten)]
    files: FileOpts,

    #[command(flatten)]
    single_file_opts: SingleFileOpts,
}

#[derive(Parser, Debug)]
pub(crate) struct SingleFileOpts {
    #[command(flatten)]
    pub(crate) env_flags: EnvFlags,

    #[command(flatten)]
    hhvm_options: HhvmOptions,

    /// Unwrap concurrent blocks as a regular sequence of awaits.
    ///
    /// Currently, used only for infer/textual.
    #[clap(long, action, hide(true))]
    pub(crate) unwrap_concurrent: bool,

    /// The level of verbosity (can be set multiple times)
    #[clap(long = "verbose", action(clap::ArgAction::Count))]
    pub(crate) verbosity: u8,
}

pub fn run(opts: &mut Opts) -> Result<()> {
    if opts.single_file_opts.verbosity > 1 {
        eprintln!("hackc compile options/flags: {:#?}", opts);
    }

    let writer: SyncWrite = match &opts.output_file {
        None => Mutex::new(Box::new(stdout())),
        Some(output_file) => Mutex::new(Box::new(File::create(output_file)?)),
    };

    let files = opts.files.gather_input_files()?;

    // Collect a Vec first so we process all files - not just up to the first failure.
    files
        .into_par_iter()
        .map(|path| process_one_file(&path, opts, &writer))
        .collect::<Vec<_>>()
        .into_iter()
        .collect()
}

/// Process a single physical file by breaking it into multiple logical
/// files (using multifile) and then processing each of those with
/// process_single_file().
///
/// If an error occurs then continue to process as much as possible,
/// returning the first error that occurred.
fn process_one_file(f: &Path, opts: &Opts, w: &SyncWrite) -> Result<()> {
    let content = std::fs::read(f)?;
    let files = multifile::to_files(f, content)?;

    // Collect a Vec so we process all files - not just up to the first
    // failure.
    let results: Vec<Result<()>> = files
        .into_iter()
        .map(|(f, content)| {
            let f = f.as_ref();
            match process_single_file(
                &opts.single_file_opts,
                f.into(),
                content,
                &mut Profile::default(),
            ) {
                Err(e) => {
                    writeln!(w.lock(), "Error in file {}: {}", f.display(), e)?;
                    Err(e)
                }
                Ok(output) => {
                    w.lock().write_all(&output)?;
                    Ok(())
                }
            }
        })
        .collect();

    results.into_iter().collect()
}

pub(crate) fn native_env(filepath: RelativePath, opts: &SingleFileOpts) -> Result<NativeEnv> {
    let hhvm_options = &opts.hhvm_options;
    let hhvm_config = hhvm_options.to_config()?;
    let parser_options = ParserOptions {
        auto_namespace_map: auto_namespace_map().collect(),
        unwrap_concurrent: opts.unwrap_concurrent,
        ..hhvm_config::parser_options(&hhvm_config)?
    };
    let hhbc_flags = HhbcFlags::from_config(&hhvm_config)?;

    Ok(NativeEnv {
        filepath,
        hhbc_flags,
        hhvm: Hhvm {
            include_roots: Default::default(),
            parser_options,
        },
        flags: opts.env_flags.clone(),
    })
}

pub(crate) fn process_single_file(
    opts: &SingleFileOpts,
    filepath: PathBuf,
    content: Vec<u8>,
    profile: &mut Profile,
) -> Result<Vec<u8>> {
    if opts.verbosity > 1 {
        eprintln!("processing file: {}", filepath.display());
    }
    let filepath = RelativePath::make(Prefix::Dummy, filepath);
    let source_text = SourceText::make(Arc::new(filepath.clone()), &content);
    let env = native_env(filepath, opts)?;
    let mut output = Vec::new();
    let decl_provider = SelfProvider::wrap_existing_provider(
        None,
        env.to_decl_parser_options(),
        source_text.clone(),
    );
    compile::from_text(&mut output, source_text, &env, decl_provider, profile)?;
    if opts.verbosity >= 1 {
        eprintln!("{}: {:#?}", env.filepath.path().display(), profile);
    }
    Ok(output)
}

pub(crate) fn compile_from_text(hackc_opts: &mut crate::Opts, w: &mut impl Write) -> Result<()> {
    let files = hackc_opts.files.gather_input_files()?;
    for path in files {
        let source_text = std::fs::read(&path)
            .with_context(|| format!("Unable to read file '{}'", path.display()))?;
        let env = hackc_opts.native_env(path)?;
        let text = SourceText::make(Arc::new(env.filepath.clone()), &source_text);
        let decl_provider =
            SelfProvider::wrap_existing_provider(None, env.to_decl_parser_options(), text);
        let hhas = compile_impl(env, source_text, decl_provider)?;
        w.write_all(&hhas)?;
    }
    Ok(())
}

fn compile_impl(
    env: NativeEnv,
    source_text: Vec<u8>,
    decl_provider: Option<Arc<dyn DeclProvider>>,
) -> Result<Vec<u8>> {
    let text = SourceText::make(Arc::new(env.filepath.clone()), &source_text);
    let mut hhas = Vec::new();
    compile::from_text(
        &mut hhas,
        text,
        &env,
        decl_provider,
        &mut Default::default(), // profile
    )?;
    Ok(hhas)
}

pub(crate) fn daemon(hackc_opts: &mut crate::Opts) -> Result<()> {
    crate::daemon_loop(|path, w| {
        hackc_opts.files.filenames = vec![path];
        compile_from_text(hackc_opts, w)
    })
}

// TODO (T118266805): get these from nearest .hhconfig enclosing each file.
pub(crate) fn auto_namespace_map() -> impl Iterator<Item = (String, String)> {
    [
        ("Async", "HH\\Lib\\Async"),
        ("C", "FlibSL\\C"),
        ("Dict", "FlibSL\\Dict"),
        ("File", "HH\\Lib\\File"),
        ("IO", "HH\\Lib\\IO"),
        ("Keyset", "FlibSL\\Keyset"),
        ("Locale", "FlibSL\\Locale"),
        ("Math", "FlibSL\\Math"),
        ("OS", "HH\\Lib\\OS"),
        ("PHP", "FlibSL\\PHP"),
        ("PseudoRandom", "FlibSL\\PseudoRandom"),
        ("Regex", "FlibSL\\Regex"),
        ("SecureRandom", "FlibSL\\SecureRandom"),
        ("Str", "FlibSL\\Str"),
        ("Vec", "FlibSL\\Vec"),
    ]
    .into_iter()
    .map(|(k, v)| (k.into(), v.into()))
}
