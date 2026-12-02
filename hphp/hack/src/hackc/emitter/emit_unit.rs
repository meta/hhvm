// Copyright (c) Facebook, Inc. and its affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

#![feature(deref_patterns)]

mod emit_adata;
mod emit_attribute;
mod emit_body;
mod emit_class;
mod emit_class_alias;
mod emit_constant;
mod emit_expression;
mod emit_fatal;
mod emit_file_attributes;
mod emit_function;
mod emit_memoize_function;
mod emit_memoize_helpers;
mod emit_memoize_method;
mod emit_method;
mod emit_module;
mod emit_native_opcode;
mod emit_param;
mod emit_property;
mod emit_statement;
mod emit_type_constant;
mod emit_typedef;
mod emit_xhp;
mod generator;
mod opt_body;
mod reified_generics_helpers;
mod try_finally_rewriter;
mod xhp_attribute;

use std::sync::Arc;

use emit_class::emit_classes_from_program;
use emit_class_alias::emit_class_aliases_from_program;
use emit_constant::emit_constants_from_program;
use emit_file_attributes::emit_file_attributes_from_program;
use emit_function::emit_functions_from_program;
use emit_module::emit_module_use_from_program;
use emit_module::emit_modules_from_program;
use emit_typedef::emit_typedefs_from_program;
use env::Env;
use env::emitter::Emitter;
use error::Error;
use error::ErrorKind;
use error::Result;
use ffi::Maybe::*;
use hhbc::Fatal;
use hhbc::FatalOp;
use hhbc::Unit;
use oxidized::ast;
use oxidized::namespace_env;
use oxidized::pos::Pos;

// PUBLIC INTERFACE (ENTRY POINTS)

/// This is the entry point from hh_single_compile & fuzzer
pub fn emit_fatal_unit(op: FatalOp, pos: Pos, msg: impl Into<String>) -> Result<Unit> {
    Ok(Unit {
        fatal: Just(Fatal {
            op,
            loc: pos.into(),
            message: msg.into().into_bytes().into(),
        }),
        functions: Default::default(),
        classes: Default::default(),
        class_aliases: Default::default(),
        modules: Default::default(),
        typedefs: Default::default(),
        file_attributes: Default::default(),
        module_use: Default::default(),
        symbol_refs: Default::default(),
        constants: Default::default(),
    })
}

/// This is the entry point from hh_single_compile
pub fn emit_unit(
    emitter: &mut Emitter,
    namespace: Arc<namespace_env::Env>,
    ast: ast::Program,
) -> Result<Unit> {
    let result = emit_unit_(emitter, namespace, ast);
    match result {
        Err(e) => match e.into_kind() {
            ErrorKind::IncludeTimeFatalException(op, pos, msg) => emit_fatal_unit(op, pos, msg),
            ErrorKind::Unrecoverable(x) => Err(Error::unrecoverable(x)),
        },
        _ => result,
    }
}

fn emit_unit_(
    emitter: &mut Emitter,
    namespace: Arc<namespace_env::Env>,
    prog: ast::Program,
) -> Result<Unit> {
    let prog = prog.as_slice();
    let mut functions = emit_functions_from_program(emitter, prog)?;
    let classes = emit_classes_from_program(emitter, prog)?;
    let class_aliases = emit_class_aliases_from_program(emitter, prog)?;
    let modules = emit_modules_from_program(emitter, prog)?;
    let typedefs = emit_typedefs_from_program(emitter, prog)?;
    let (constants, mut const_inits) = {
        let mut env = Env::default(namespace);
        emit_constants_from_program(emitter, &mut env, prog)?
    };
    functions.append(&mut const_inits);
    let file_attributes = emit_file_attributes_from_program(emitter, prog)?;
    let _ = std::mem::take(&mut emitter.adata_state); // clear AdataState
    let module_use = emit_module_use_from_program(prog);
    let symbol_refs = emitter.finish_symbol_refs();
    let fatal = Nothing;

    Ok(Unit {
        classes: classes.into(),
        class_aliases: class_aliases.into(),
        modules: modules.into(),
        functions: functions.into(),
        typedefs: typedefs.into(),
        constants: constants.into(),
        file_attributes: file_attributes.into(),
        module_use,
        symbol_refs,
        fatal,
    })
}

#[derive(Clone, Copy, Debug)]
enum TypeRefinementInHint {
    Allowed,
    Disallowed,
}
