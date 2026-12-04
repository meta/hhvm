// Copyright (c) Facebook, Inc. and its affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

#![allow(clippy::todo)]

pub mod dump_expr_tree;

use std::fmt;
use std::sync::Arc;
use std::time::Duration;
use std::time::Instant;

use aast_parser::AastParser;
use aast_parser::Error as AastError;
use aast_parser::rust_aast_parser_types::Env as AastEnv;
use aast_parser::rust_aast_parser_types::ParserProfile;
use aast_parser::rust_aast_parser_types::ParserResult;
use anyhow::Result;
use anyhow::anyhow;
use bstr::ByteSlice;
use bytecode_printer::Context;
use env::emitter::Emitter;
use error::Error;
use error::ErrorKind;
use hash::HashSet;
use hhbc::FatalOp;
use hhbc::Unit;
use options::HhbcFlags;
use options::Hhvm;
use options::Options;
use options::ParserOptions;
use oxidized::ast;
use oxidized::experimental_features::FeatureName;
use oxidized::namespace_env::Env as NamespaceEnv;
use oxidized::namespace_env::Mode;
use oxidized::naming_phase_error::NamingPhaseError;
use oxidized::parsing_error::ParsingError;
use oxidized::pos::Pos;
use parser_core_types::indexed_source_text::IndexedSourceText;
use parser_core_types::source_text::SourceText;
use parser_core_types::syntax_error::ErrorType;
use relative_path::Prefix;
use relative_path::RelativePath;
use serde::Deserialize;
use serde::Serialize;
use thiserror::Error;

/// Common input needed for compilation.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct NativeEnv {
    pub filepath: RelativePath,
    pub hhvm: Hhvm,
    pub hhbc_flags: HhbcFlags,
    pub flags: EnvFlags,
}

impl Default for NativeEnv {
    fn default() -> Self {
        Self {
            filepath: RelativePath::make(Prefix::Dummy, Default::default()),
            hhvm: Default::default(),
            hhbc_flags: HhbcFlags::default(),
            flags: EnvFlags::default(),
        }
    }
}

#[derive(Debug, Default, Clone, clap::Args, Serialize, Deserialize)]
pub struct EnvFlags {
    /// Enable features only allowed in systemlib
    #[clap(long)]
    pub is_systemlib: bool,

    /// Mutate the program as if we're in the debugger REPL
    #[clap(long)]
    pub for_debugger_eval: bool,

    /// Disable namespace elaboration for toplevel definitions
    #[clap(long)]
    pub disable_toplevel_elaboration: bool,

    /// Dump IR instead of HHAS
    #[clap(long)]
    pub dump_ir: bool,

    /// Compile files using the IR pass
    #[clap(long)]
    pub enable_ir: bool,
}

impl NativeEnv {
    fn to_options(&self) -> Options {
        Options {
            hhvm: Hhvm {
                parser_options: self.hhvm.parser_options.clone(),
                ..self.hhvm.clone()
            },
            hhbc: self.hhbc_flags.clone(),
            ..Default::default()
        }
    }
}

/// Compilation profile. All times are in seconds,
/// except when they are ignored and should not be reported,
/// such as in the case hhvm.log_extern_compiler_perf is false.
#[derive(Debug, Default)]
pub struct Profile {
    pub parser_profile: ParserProfile,

    /// Time in seconds spent in emitter.
    pub codegen_t: Duration,

    /// Time in seconds spent in bytecode_printer.
    pub printing_t: Duration,

    /// Time taken by bc_to_ir
    pub bc_to_ir_t: Duration,

    /// Time taken by ir_to_bc
    pub ir_to_bc_t: Duration,

    /// Emitter arena allocation volume in bytes.
    pub codegen_bytes: u64,

    /// Peak stack size during codegen
    pub rewrite_peak: u64,
    pub emitter_peak: u64,

    /// Was the log_extern_compiler_perf flag set?
    pub log_enabled: bool,
}

impl Profile {
    pub fn fold(a: Self, b: Self) -> Profile {
        Profile {
            parser_profile: a.parser_profile.fold(b.parser_profile),

            codegen_t: a.codegen_t + b.codegen_t,
            printing_t: a.printing_t + b.printing_t,
            codegen_bytes: a.codegen_bytes + b.codegen_bytes,

            bc_to_ir_t: a.bc_to_ir_t + b.bc_to_ir_t,
            ir_to_bc_t: a.ir_to_bc_t + b.ir_to_bc_t,

            rewrite_peak: std::cmp::max(a.rewrite_peak, b.rewrite_peak),
            emitter_peak: std::cmp::max(a.emitter_peak, b.emitter_peak),

            log_enabled: a.log_enabled | b.log_enabled,
        }
    }

    pub fn total_t(&self) -> Duration {
        self.parser_profile.total_t
            + self.codegen_t
            + self.bc_to_ir_t
            + self.ir_to_bc_t
            + self.printing_t
    }
}

/// Compile Hack source code, write HHAS text to `writer`.
/// Update `profile` with stats from any passes that run,
/// even if the compiler ultimately returns Err.
pub fn from_text(
    writer: &mut dyn std::io::Write,
    source_text: SourceText<'_>,
    native_env: &NativeEnv,
    profile: &mut Profile,
) -> Result<()> {
    let mut emitter = create_emitter(native_env);
    let mut unit = emit_unit_from_text(
        &mut emitter,
        &native_env.flags,
        source_text,
        profile,
        &elab::CodegenOpts {
            emit_checked_unsafe_cast: native_env.hhbc_flags.emit_checked_unsafe_cast,
            ..Default::default()
        },
    )?;

    if native_env.flags.enable_ir {
        let bc_to_ir_t = Instant::now();
        let ir = bc_to_ir::bc_to_ir(unit);
        profile.bc_to_ir_t = bc_to_ir_t.elapsed();

        let ir_to_bc_t = Instant::now();
        unit = ir_to_bc::ir_to_bc(ir);
        profile.ir_to_bc_t = ir_to_bc_t.elapsed();
    }

    unit_to_string(native_env, writer, &unit, profile)?;
    Ok(())
}

fn rewrite_and_emit<'p, 'd>(
    emitter: &mut Emitter,
    namespace_env: Arc<NamespaceEnv>,
    mut ast: ast::Program,
    profile: &'p mut Profile,
) -> Result<Unit, Error> {
    // First rewrite and modify `ast` in place.
    stack_limit::reset();
    let result = rewrite_program::rewrite_program(emitter, &mut ast, Arc::clone(&namespace_env));
    profile.rewrite_peak = stack_limit::peak() as u64;
    stack_limit::reset();
    let unit = match result {
        Ok(()) => {
            // Rewrite ok, now emit.
            emit_unit::emit_unit(emitter, namespace_env, ast)
        }
        Err(e) => match e.into_kind() {
            ErrorKind::IncludeTimeFatalException(fatal_op, pos, msg) => {
                emit_unit::emit_fatal_unit(fatal_op, pos, msg)
            }
            ErrorKind::Unrecoverable(x) => Err(Error::unrecoverable(x)),
        },
    };
    profile.emitter_peak = stack_limit::peak() as u64;
    unit
}

pub fn unit_from_text(
    source_text: SourceText<'_>,
    native_env: &NativeEnv,
    profile: &mut Profile,
) -> Result<Unit> {
    let opts = &elab::CodegenOpts {
        emit_checked_unsafe_cast: native_env.hhbc_flags.emit_checked_unsafe_cast,
        ..Default::default()
    };
    unit_from_text_with_opts(source_text, native_env, profile, opts)
}

pub fn unit_from_text_with_opts(
    source_text: SourceText<'_>,
    native_env: &NativeEnv,
    profile: &mut Profile,
    opts: &elab::CodegenOpts,
) -> Result<Unit> {
    let mut emitter = create_emitter(native_env);
    emit_unit_from_text(&mut emitter, &native_env.flags, source_text, profile, opts)
}

pub fn unit_to_string(
    native_env: &NativeEnv,
    writer: &mut dyn std::io::Write,
    unit: &Unit,
    profile: &mut Profile,
) -> Result<()> {
    if native_env.flags.dump_ir {
        let ir = bc_to_ir::bc_to_ir(unit.clone());
        struct FmtFromIo<'a>(&'a mut dyn std::io::Write);
        impl fmt::Write for FmtFromIo<'_> {
            fn write_str(&mut self, s: &str) -> fmt::Result {
                self.0.write_all(s.as_bytes()).map_err(|_| fmt::Error)
            }
        }
        let print_result;
        (print_result, profile.printing_t) = profile_rust::time(|| {
            let verbose = false;
            ir::print_unit(&mut FmtFromIo(writer), &ir, verbose)
        });
        print_result?;
    } else {
        let print_result;
        (print_result, profile.printing_t) = profile_rust::time(|| {
            bytecode_printer::print_unit(&Context::new(Some(&native_env.filepath)), writer, unit)
        });
        print_result?;
    }
    Ok(())
}

fn create_namespace_env(emitter: &Emitter) -> NamespaceEnv {
    NamespaceEnv::empty(
        emitter.options().hhvm.aliased_namespaces_cloned().collect(),
        Mode::ForCodegen,
        emitter
            .options()
            .hhvm
            .parser_options
            .disable_xhp_element_mangling,
    )
}

fn emit_unit_from_text(
    emitter: &mut Emitter,
    flags: &EnvFlags,
    source_text: SourceText<'_>,
    profile: &mut Profile,
    opts: &elab::CodegenOpts,
) -> Result<Unit> {
    profile.log_enabled = emitter.options().log_extern_compiler_perf();

    let namespace_env = Arc::new(create_namespace_env(emitter));
    let path = source_text.file_path_rc();

    let parse_result = parse_file(
        emitter.options(),
        source_text,
        !flags.disable_toplevel_elaboration,
        Arc::clone(&namespace_env),
        flags.is_systemlib,
        emitter.for_debugger_eval,
        profile,
    );

    let ((unit, profile), codegen_t) = match parse_result {
        Ok((mut ast, active_experimental_features)) => {
            match elab::elaborate_program_for_codegen(
                Arc::clone(&namespace_env),
                &path,
                &mut ast,
                opts,
                create_parser_options(emitter.options()),
                active_experimental_features,
            ) {
                Ok(()) => profile_rust::time(move || {
                    (
                        rewrite_and_emit(emitter, namespace_env, ast, profile),
                        profile,
                    )
                }),
                Err(errs) => {
                    profile_rust::time(move || (emit_fatal_naming_phase_error(&errs[0]), profile))
                }
            }
        }
        Err(ParseError(pos, msg, fatal_op)) => {
            profile_rust::time(move || (emit_fatal(fatal_op, pos, msg), profile))
        }
    };
    profile.codegen_t = codegen_t;
    match unit {
        Ok(unit) => Ok(unit),
        Err(e) => Err(anyhow!("Unhandled Emitter error: {}", e)),
    }
}

fn emit_fatal_naming_phase_error(err: &NamingPhaseError) -> Result<Unit, Error> {
    match err {
        NamingPhaseError::Naming(_) => todo!(),
        NamingPhaseError::NastCheck(_) => todo!(),
        NamingPhaseError::UnexpectedHint(_) => todo!(),
        NamingPhaseError::MalformedAccess(_) => todo!(),
        NamingPhaseError::ExperimentalFeature(_) => todo!(),
        NamingPhaseError::Parsing(err) => emit_fatal_parsing_error(err),
    }
}

fn emit_fatal_parsing_error(err: &ParsingError) -> Result<Unit, Error> {
    match err {
        ParsingError::FixmeFormat(_) => todo!(),
        ParsingError::HhIgnoreComment(_) => todo!(),
        ParsingError::ParsingError {
            pos,
            msg,
            quickfixes: _,
        } => emit_unit::emit_fatal_unit(FatalOp::Parse, pos.clone(), msg.clone()),
        ParsingError::XhpParsingError { .. } => todo!(),
        ParsingError::PackageConfigError { .. } => todo!(),
    }
}

fn emit_fatal(fatal_op: FatalOp, pos: Pos, msg: impl Into<String>) -> Result<Unit, Error> {
    emit_unit::emit_fatal_unit(fatal_op, pos, msg)
}

fn create_emitter(native_env: &NativeEnv) -> Emitter {
    Emitter::new(
        NativeEnv::to_options(native_env),
        native_env.flags.is_systemlib,
        native_env.flags.for_debugger_eval,
        native_env.filepath.clone(),
    )
}

fn create_parser_options(opts: &Options) -> ParserOptions {
    ParserOptions {
        codegen: true,
        no_parser_readonly_check: false,
        ..opts.hhvm.parser_options.clone()
    }
}

#[derive(Error, Debug)]
#[error("{0}: {1}")]
pub(crate) struct ParseError(Pos, String, FatalOp);

fn parse_file(
    opts: &Options,
    source_text: SourceText<'_>,
    elaborate_namespaces: bool,
    namespace_env: Arc<NamespaceEnv>,
    is_systemlib: bool,
    for_debugger_eval: bool,
    profile: &mut Profile,
) -> Result<(ast::Program, HashSet<FeatureName>), ParseError> {
    let aast_env = AastEnv {
        mode: namespace_env.mode,
        php5_compat_mode: !opts.hhbc.uvs,
        is_systemlib,
        for_debugger_eval,
        elaborate_namespaces,
        parser_options: create_parser_options(opts),
        ..AastEnv::default()
    };

    let indexed_source_text = IndexedSourceText::new(source_text);
    let ast_result = AastParser::from_text_with_namespace_env(
        &aast_env,
        namespace_env,
        &indexed_source_text,
        HashSet::default(),
    );
    match ast_result {
        Err(AastError::Other(msg)) => Err(ParseError(Pos::NONE, msg, FatalOp::Parse)),
        Err(AastError::NotAHackFile()) => Err(ParseError(
            Pos::NONE,
            "Not a Hack file".to_string(),
            FatalOp::Parse,
        )),
        Err(AastError::ParserFatal(syntax_error, pos)) => Err(ParseError(
            pos,
            syntax_error.message.to_string(),
            FatalOp::Parse,
        )),
        Ok(ast) => match ast {
            ParserResult { syntax_errors, .. } if !syntax_errors.is_empty() => {
                let syntax_error = syntax_errors
                    .iter()
                    .find(|e| e.error_type == ErrorType::RuntimeError)
                    .unwrap_or(&syntax_errors[0]);
                let pos = indexed_source_text
                    .relative_pos(syntax_error.start_offset, syntax_error.end_offset);
                Err(ParseError(
                    pos.into(),
                    syntax_error.message.to_string(),
                    match syntax_error.error_type {
                        ErrorType::ParseError => FatalOp::Parse,
                        ErrorType::RuntimeError => FatalOp::Runtime,
                    },
                ))
            }
            ParserResult {
                lowerer_parsing_errors,
                ..
            } if !lowerer_parsing_errors.is_empty() => {
                let (pos, msg) = lowerer_parsing_errors.into_iter().next().unwrap();
                Err(ParseError(pos, msg, FatalOp::Parse))
            }
            ParserResult {
                errors,
                aast,
                profile: parser_profile,
                active_experimental_features,
                ..
            } => {
                profile.parser_profile = parser_profile;
                let mut errors = errors.iter().filter(|e| {
                    e.code() != 2086
                        /* Naming.MethodNeedsVisibility */
                        && e.code() != 2102
                        /* Naming.UnsupportedTraitUseAs */
                        && e.code() != 2103
                });
                match errors.next() {
                    Some(e) => Err(ParseError(
                        e.pos().clone(),
                        e.msg().to_str_lossy().into_owned(),
                        FatalOp::Parse,
                    )),
                    None => Ok((aast, active_experimental_features)),
                }
            }
        },
    }
}

pub fn expr_to_string_lossy(flags: &EnvFlags, expr: &ast::Expr) -> String {
    use print_expr::Context;

    let opts = Options::default();
    let emitter = Emitter::new(
        opts,
        flags.is_systemlib,
        flags.for_debugger_eval,
        RelativePath::make(Prefix::Dummy, Default::default()),
    );
    let ctx = Context::new(&emitter);

    print_expr::expr_to_string_lossy(ctx, expr)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn codegen_keeps_readonly_check_enabled() {
        for no_parser_readonly_check in [false, true] {
            let opts = Options {
                hhvm: Hhvm {
                    parser_options: ParserOptions {
                        no_parser_readonly_check,
                        ..Default::default()
                    },
                    ..Default::default()
                },
                ..Default::default()
            };
            let parser_options = create_parser_options(&opts);
            assert!(parser_options.codegen);
            assert!(
                !parser_options.no_parser_readonly_check,
                "readonly checking must remain enabled during codegen"
            );
        }
    }
}
