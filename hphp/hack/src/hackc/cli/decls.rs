// Copyright (c) Meta Platforms, Inc. and affiliates.
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

use anyhow::Result;
use clap::Args;
use relative_path::Prefix;
use relative_path::RelativePath;

/// Decls subcommand options
#[derive(Args, Debug, Default)]
pub(crate) struct Opts {
    #[command(flatten)]
    pub files: crate::FileOpts,
}

pub(crate) fn json_decls(hackc_opts: crate::Opts, opts: Opts) -> Result<()> {
    let filenames = opts.files.gather_input_files()?;
    let dp_opts = hackc_opts.decl_opts();
    for path in filenames {
        // Parse decls
        let text = std::fs::read(&path)?;
        let filename = RelativePath::make(Prefix::Root, path.clone());
        let parsed_file = direct_decl_parser::parse_decls_for_bytecode(&dp_opts, filename, &text);
        serde_json::to_writer_pretty(&mut std::io::stdout(), &parsed_file)?;
    }
    Ok(())
}
