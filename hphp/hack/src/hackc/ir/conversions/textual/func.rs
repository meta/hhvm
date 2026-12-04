// Copyright (c) Facebook, Inc. and its affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.

use std::borrow::Cow;
use std::collections::HashSet;
use std::sync::Arc;

use anyhow::Error;
use bstr::ByteSlice;
use ir::BlockId;
use ir::ClassName;
use ir::Func;
use ir::FunctionFlags;
use ir::FunctionName;
use ir::Immediate;
use ir::IncDecOp;
use ir::Instr;
use ir::InstrId;
use ir::IrRepr;
use ir::LocId;
use ir::LocalId;
use ir::Maybe;
use ir::MethodFlags;
use ir::MethodName;
use ir::SpecialClsRef;
use ir::StringId;
use ir::ValueId;
use ir::VerifyRetKind;
use ir::instr::HasLoc;
use ir::instr::HasLocals;
use ir::instr::Hhbc;
use ir::instr::Predicate;
use ir::instr::Special;
use ir::instr::Terminator;
use ir::instr::Textual;
use itertools::Itertools;
use log::trace;
use naming_special_names_rust::special_idents;
use regex::Regex;

use crate::class;
use crate::class::IsStatic;
use crate::hack;
use crate::lower;
use crate::mangle;
use crate::mangle::FieldName;
use crate::mangle::GlobalName;
use crate::mangle::Intrinsic;
use crate::mangle::TypeName;
use crate::mangle::VarName;
use crate::member_op;
use crate::textual;
use crate::textual::Expr;
use crate::textual::NOTNULL;
use crate::textual::Sid;
use crate::textual::TextualFile;
use crate::typed_value;
use crate::types::convert_ty;
use crate::util;

type Result<T = (), E = Error> = std::result::Result<T, E>;

/// Functions are defined as taking a param bundle.
///
/// f(params: HackParams): mixed;
pub(crate) fn write_function(txf: &mut TextualFile<'_>, function: ir::Function) -> Result {
    trace!("Convert Function {}", function.name);

    let func_info = FuncInfo::Function(FunctionInfo {
        name: function.name,
        attrs: function.body.attrs,
        flags: function.flags,
    });

    lower_and_write_func(txf, textual::Ty::VoidPtr, function.body, func_info)
}

fn add_attr<'a>(attr: &mut Option<Vec<Cow<'a, str>>>, s: impl Into<Cow<'a, str>>) {
    match attr {
        Some(attr) => attr.push(s.into()),
        None => *attr = Some(vec![s.into()]),
    }
}

fn extract_awaitable_and_type_constant(user_type: StringId) -> (bool, Option<String>) {
    let awaitable_pattern = Regex::new(r"Awaitable<(.*?)>").unwrap();
    let user_string = user_type.as_str();

    let (is_awaitable, type_string) = {
        if let Some(captures) = awaitable_pattern.captures(user_string) {
            if let Some(matched) = captures.get(1) {
                (true, matched.as_str())
            } else {
                // this should be unreachable, but we can avoid a panic by considering the match
                // failed.
                (false, user_string)
            }
        } else {
            (false, user_string)
        }
    };
    let is_type_const = if type_string.contains("::") {
        Some(type_string.to_owned())
    } else {
        None
    };
    (is_awaitable, is_type_const)
}

fn compute_func_ty<'a>(attr: &mut Option<Vec<Cow<'a, str>>>, ty: &ir::TypeInfo) -> textual::Ty {
    let (is_awaitable, type_const_opt) = ty
        .user_type
        .map_or((false, None), extract_awaitable_and_type_constant);

    if is_awaitable {
        add_attr(attr, ".awaitable")
    }

    if let Some(type_const) = type_const_opt {
        add_attr(attr, format!(".const_type=\"{}\"", type_const))
    }

    let enforced = ir::EnforceableType::from_type_info(ty);
    if enforced.is_this() {
        add_attr(attr, ".this")
    }
    let is_nullable = enforced
        .modifiers
        .contains(ir::TypeConstraintFlags::Nullable);
    let ty = convert_ty(&enforced);
    let base_is_notnull = match ty.nullable() {
        textual::ThreeValuedBool::No => true,
        _ => false,
    };
    if !is_nullable && base_is_notnull {
        add_attr(attr, NOTNULL);
        // because of type aliases, it is difficult to assert nonnullness on other types
    }
    let is_typevar = enforced
        .modifiers
        .contains(ir::TypeConstraintFlags::TypeVar);
    if is_typevar {
        let name = match enforced.ty {
            ir::BaseType::Class(cid) => TypeName::Class(cid),
            _ => unreachable!(),
        };
        let text = format!("{}=\"{}\"", textual::TYPEVAR, name.display());
        add_attr(attr, text);
        textual::Ty::mixed_ptr()
    } else {
        convert_ty(&enforced)
    }
}

fn compute_func_params<'b>(
    params: &[(ir::Param, Option<ir::DefaultValue>)],
    this_ty: textual::Ty,
) -> Vec<(textual::Param<'b>, LocalId)> {
    let mut result = Vec::new();

    let this_ty_is_void_ptr = match this_ty {
        textual::Ty::VoidPtr => true,
        _ => false,
    };

    let this_lid = LocalId::Named(ir::intern(special_idents::THIS));
    // Prepend the 'this' parameter.
    let this_attrs = if this_ty_is_void_ptr {
        None
    } else {
        Some(vec![Cow::Borrowed(NOTNULL)].into_boxed_slice())
    };
    let this_param = textual::Param {
        name: VarName::Local(this_lid),
        attrs: this_attrs,
        ty: this_ty,
    };
    result.push((this_param, this_lid));

    for (p, _) in params {
        let mut attrs = None;
        if p.is_variadic {
            add_attr(&mut attrs, textual::VARIADIC);
        }
        let ty = compute_func_ty(&mut attrs, &p.ty());
        let lid = LocalId::Named(p.name);
        let param = textual::Param {
            name: VarName::Local(lid),
            attrs: attrs.map(Vec::into_boxed_slice),
            ty,
        };
        result.push((param, lid));
    }

    result
}

fn compute_func_ret_ty<'a>(ti: &ir::TypeInfo) -> textual::Return<'a> {
    let mut attrs = None;
    let ty = compute_func_ty(&mut attrs, ti);
    textual::Return {
        attrs: attrs.map(Vec::into_boxed_slice),
        ty,
    }
}

pub(crate) fn lower_and_write_func(
    txf: &mut TextualFile<'_>,
    this_ty: textual::Ty,
    func: ir::Func,
    func_info: FuncInfo<'_>,
) -> Result {
    fn lower_and_write_func_(
        txf: &mut TextualFile<'_>,
        this_ty: textual::Ty,
        func: ir::Func,
        mut func_info: FuncInfo<'_>,
    ) -> Result {
        let func = lower::lower_func(func, &mut func_info);
        ir::verify::verify_func(&func, &Default::default());

        write_func(txf, this_ty, func, Arc::new(func_info))
    }

    let has_defaults = func.repr.params.iter().any(|(_, dv)| dv.is_some());
    if has_defaults {
        // When a function has defaults we need to split it into multiple
        // functions which each take a different number of parameters,
        // initialize them and then forward on to the function that takes all
        // the parameters.
        if let Some(inits) = split_default_func(&func, &func_info) {
            for init in inits {
                lower_and_write_func_(txf, this_ty.clone(), init, func_info.clone())?;
            }
        }
    }

    lower_and_write_func_(txf, this_ty, func, func_info)
}

const WRAPPER_ATTRIBUTE_NAME: &str = "__wrapperattribute";

fn wrapper_attribute() -> ClassName {
    ClassName::intern(WRAPPER_ATTRIBUTE_NAME)
}

fn is_wrapper_attribute(classid: ClassName) -> bool {
    classid.as_str() == WRAPPER_ATTRIBUTE_NAME
}

/// Given a Func that has default parameters make a version of the function with
/// those parameters stripped out (one version is returned with each successive
/// parameter removed).
fn split_default_func(orig_func: &Func, func_info: &FuncInfo<'_>) -> Option<Vec<Func>> {
    let mut result = Vec::new();
    let loc = ir::LocId::from_usize(0); // LocId 0 must be Func::span

    // Caution here: If we have varargs then the final param is "magic".  Since
    // we're before lowering the 0ReifiedGenerics param won't exist yet.
    let mut max_params = orig_func.repr.params.len();
    let min_params = orig_func
        .repr
        .params
        .iter()
        .take_while(|(_, dv)| dv.is_none())
        .count();
    if min_params == max_params {
        return None;
    }

    let has_reified = orig_func.is_reified();
    let mut variadic_idx = None;
    if orig_func.repr.params[max_params - 1].0.is_variadic {
        max_params -= 1;
        variadic_idx = Some(max_params);
    }

    for param_count in min_params..max_params {
        let mut func = orig_func.clone();
        func.attributes.push(ir::Attribute {
            name: wrapper_attribute(),
            arguments: vec![].into(),
        });

        let target_bid = func.repr.params[param_count].1.as_ref().map(|dv| dv.init);
        func.repr.params.truncate(param_count);
        for i in min_params..param_count {
            func.repr.params[i].1 = None;
        }

        // replace the entrypoint with a jump to the initializer.
        if let Some(target_bid) = target_bid {
            let mut block = Vec::new();

            if let Some(variadic_idx) = variadic_idx {
                // We need to fake up setting an empty variadic parameter.
                let new_vec = func.repr.alloc_imm(ir::TypedValue::vec(vec![]).into());
                let lid = LocalId::Named(orig_func.repr.params[variadic_idx].0.name);
                let iid = func
                    .repr
                    .alloc_instr(Instr::Hhbc(Hhbc::SetL(new_vec.into(), lid, loc)));
                block.push(iid);
            }

            let iid = func
                .repr
                .alloc_instr(Instr::Terminator(ir::instr::Terminator::Jmp(
                    target_bid, loc,
                )));
            block.push(iid);
            func.repr.block_mut(IrRepr::ENTRY_BID).iids = block;
        }

        // And turn the 'enter' calls into a tail call into the non-default
        // function.
        let exit_bid = {
            let mut block = ir::Block::default();
            let mut params = Vec::new();
            for (param, _) in &orig_func.repr.params {
                let instr = Instr::Hhbc(Hhbc::CGetL(LocalId::Named(param.name), loc));
                let iid = func.repr.alloc_instr(instr);
                block.iids.push(iid);
                params.push(ValueId::from(iid));
            }
            if has_reified {
                let name = ir::intern(hhbc_string_utils::reified::GENERICS_LOCAL_NAME);
                let instr = Instr::Hhbc(Hhbc::CGetL(LocalId::Named(name), loc));
                let iid = func.repr.alloc_instr(instr);
                block.iids.push(iid);
                params.push(ValueId::from(iid));
            }
            let instr = match func_info {
                FuncInfo::Function(fi) => Instr::simple_call(fi.name, &params, loc),
                FuncInfo::Method(mi) => {
                    let this_str = ir::intern(special_idents::THIS);
                    let instr = Instr::Hhbc(Hhbc::CGetL(LocalId::Named(this_str), loc));
                    let receiver = func.repr.alloc_instr(instr);
                    block.iids.push(receiver);
                    Instr::simple_method_call(mi.name, receiver.into(), &params, loc)
                }
            };
            let iid = func.repr.alloc_instr(instr);
            block.iids.push(iid);
            let iid = func
                .repr
                .alloc_instr(Instr::ret(iid.into(), VerifyRetKind::None, loc));
            block.iids.push(iid);

            func.repr.alloc_bid(block)
        };

        for instr in func.repr.instrs.iter_mut() {
            match instr {
                Instr::Terminator(Terminator::Enter(bid, _)) => *bid = exit_bid,
                _ => {}
            }
        }

        result.push(func);
    }

    Some(result)
}

fn write_func(
    txf: &mut TextualFile<'_>,
    this_ty: textual::Ty,
    mut func: ir::Func,
    func_info: Arc<FuncInfo<'_>>,
) -> Result {
    let params = std::mem::take(&mut func.repr.params);
    let (tx_params, param_lids): (Vec<_>, Vec<_>) =
        compute_func_params(&params, this_ty).into_iter().unzip();

    let ret_ty = compute_func_ret_ty(&func.return_type());

    let lids = func
        .repr
        .body_instrs()
        .flat_map(HasLocals::locals)
        .cloned()
        .collect::<HashSet<_>>();
    // TODO(arr): figure out how to provide more precise types
    let local_ty = textual::Ty::VoidPtr;
    let locals = lids
        .into_iter()
        .filter(|lid| !param_lids.contains(lid))
        .sorted_by(cmp_lid)
        .zip(std::iter::repeat(&local_ty))
        .collect::<Vec<_>>();

    let name = match *func_info {
        FuncInfo::Method(ref mi) => match mi.name {
            name if name.is_86cinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::ConstInit(mi.class.name))
            }
            name if name.is_86pinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::PropInit(mi.class.name))
            }
            name if name.is_86sinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::StaticInit(mi.class.name))
            }
            name if name.is_86constinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::StaticConstInit(mi.class.name))
            }
            _ => mangle::FunctionName::method(mi.class.name, mi.is_static, mi.name),
        },
        FuncInfo::Function(ref fi) => mangle::FunctionName::Function(fi.name),
    };

    let span = ir::SrcLoc::from_span(&func.span);

    let attributes = textual::FuncAttributes {
        is_async: func_info.is_async(),
        is_curry: false,
        is_final: func_info.attrs().is_final(),
        is_abstract: func_info.attrs().is_abstract(),
        is_wrapper: func.attributes.iter().any(|a| is_wrapper_attribute(a.name)),
    };

    // TODO(aorenste) move of `func` occurs in the lambda below, so I clone it to
    // pass it to `write_instance_stub`. Might not be necessary to pass it there.
    let coeffects = func.coeffects.static_coeffects.clone();

    txf.define_function(
        &name,
        Some(&span),
        &attributes,
        &coeffects,
        &tx_params,
        &ret_ty,
        &locals,
        {
            let func_info = Arc::clone(&func_info);
            |fb| {
                let mut func = rewrite_jmp_ops(func);
                ir::passes::clean::run(&mut func);

                let mut state = FuncState::new(fb, &func, func_info);

                for bid in func.repr.block_ids() {
                    write_block(&mut state, bid)?;
                }

                Ok(())
            }
        },
    )?;

    // For a user static method also generate an instance stub which forwards to
    // the static method.

    match (&*func_info, name) {
        (
            FuncInfo::Method(
                mi @ MethodInfo {
                    is_static: IsStatic::Static,
                    ..
                },
            ),
            mangle::FunctionName::Method(..) | mangle::FunctionName::Unmangled(..),
        ) => {
            write_instance_stub(txf, mi, &coeffects, &tx_params, &ret_ty, &span)?;
        }
        _ => {}
    }

    Ok(())
}

pub(crate) fn write_func_decl(
    txf: &mut TextualFile<'_>,
    this_ty: textual::Ty,
    mut func: ir::Func,
    func_info: Arc<FuncInfo<'_>>,
) -> Result {
    let params = std::mem::take(&mut func.repr.params);
    let param_tys = compute_func_params(&params, this_ty)
        .into_iter()
        .map(|(param, _)| textual::Ty::clone(&param.ty))
        .collect_vec();

    let ret_ty = compute_func_ret_ty(&func.return_type()).ty;

    let name = match *func_info {
        FuncInfo::Method(ref mi) => match mi.name {
            name if name.is_86cinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::ConstInit(mi.class.name))
            }
            name if name.is_86pinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::PropInit(mi.class.name))
            }
            name if name.is_86sinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::StaticConstInit(mi.class.name))
            }
            name if name.is_86constinit() => {
                mangle::FunctionName::Intrinsic(Intrinsic::StaticInit(mi.class.name))
            }
            _ => mangle::FunctionName::method(mi.class.name, mi.is_static, mi.name),
        },
        FuncInfo::Function(ref fi) => mangle::FunctionName::Function(fi.name),
    };

    let attributes = textual::FuncAttributes {
        is_async: func_info.is_async(),
        is_final: func_info.attrs().is_final(),
        is_curry: false,
        is_abstract: func_info.attrs().is_abstract(),
        is_wrapper: func.attributes.iter().any(|a| is_wrapper_attribute(a.name)),
    };

    txf.declare_function(&name, &attributes, &param_tys, &ret_ty)?;

    Ok(())
}

/// For each static method we also write a non-static version of the method so
/// that callers of 'self::foo()' don't have to know if foo is static or
/// non-static.
fn write_instance_stub(
    txf: &mut TextualFile<'_>,
    method_info: &MethodInfo<'_>,
    coeffects: &[ir::Ctx],
    tx_params: &[textual::Param<'_>],
    ret_ty: &textual::Return<'_>,
    span: &ir::SrcLoc,
) -> Result {
    let name_str = mangle::FunctionName::method(
        method_info.class.name,
        IsStatic::NonStatic,
        method_info.name,
    );
    let attributes = textual::FuncAttributes {
        is_wrapper: true,
        ..Default::default()
    };

    let mut tx_params = tx_params.to_vec();
    let inst_ty = method_info.non_static_ty();
    tx_params[0].ty = inst_ty.clone();

    let locals = Vec::default();
    txf.define_function(
        &name_str,
        Some(span),
        &attributes,
        coeffects,
        &tx_params,
        ret_ty,
        &locals,
        |fb| {
            fb.comment("forward to the static method")?;
            let this_str = ir::intern(special_idents::THIS);
            let this_lid = LocalId::Named(this_str);
            let this = fb.load(&inst_ty, textual::Expr::deref(this_lid))?;
            let static_this = hack::call_builtin(fb, hack::Builtin::GetStaticClass, [this])?;
            let target = mangle::FunctionName::method(
                method_info.class.name,
                IsStatic::Static,
                method_info.name,
            );

            let mut tx_params = tx_params.clone();
            // If the static method is declared in a trait, this removes the last [self] argument, since it should
            // be given dynamically during the analysis.
            if method_info.declared_in_trait() {
                tx_params.pop();
            }
            let params: Vec<Sid> = std::iter::once(Ok(static_this))
                .chain(
                    tx_params
                        .iter()
                        .skip(1)
                        .map(|param| fb.load(&param.ty, textual::Expr::deref(param.name.clone()))),
                )
                .try_collect()?;

            let call = fb.call(&target, params)?;
            fb.ret(call, VerifyRetKind::None)?;
            Ok(())
        },
    )?;

    Ok(())
}

fn write_block(state: &mut FuncState<'_, '_, '_>, bid: BlockId) -> Result {
    trace!("  Block {bid}");
    let block = state.func.repr.block(bid);

    let params = block
        .params
        .iter()
        .map(|iid| state.alloc_sid_for_iid(*iid))
        .collect_vec();
    // The entry BID is always included for us.
    if bid != IrRepr::ENTRY_BID {
        state.fb.write_label(bid, &params)?;
    }

    // All the non-terminators.
    let n_iids = block.iids.len() - 1;
    for iid in &block.iids[..n_iids] {
        write_instr(state, *iid)?;
    }

    // The terminator.
    write_terminator(state, block.terminator_iid())?;

    // Exception handler.
    let handler = state.func.repr.catch_target(bid);
    if handler != BlockId::NONE {
        state.fb.write_exception_handler(handler)?;
    }

    Ok(())
}

#[allow(clippy::todo)]
fn write_instr(state: &mut FuncState<'_, '_, '_>, iid: InstrId) -> Result {
    let instr = state.func.repr.instr(iid);
    trace!("    Instr {iid}: {instr:?}");

    state.update_loc(instr.loc_id())?;

    // In general don't write directly to `w` here - isolate the formatting to
    // the `textual` crate.

    match *instr {
        Instr::Call(ref call) => write_call(state, iid, call)?,
        Instr::Hhbc(Hhbc::CreateCl {
            ref operands,
            clsid,
            loc: _,
        }) => {
            let ty = class::non_static_ty(clsid).deref();
            let cons = mangle::FunctionName::Intrinsic(Intrinsic::Construct(clsid));
            let obj = state.fb.write_expr_stmt(textual::Expr::Alloc(ty))?;
            let mut operands = operands
                .iter()
                .map(|vid| state.lookup_vid(*vid))
                .collect_vec();
            // Prepend the implied 'this' pointer
            let this = if state.func_info.is_method() {
                state.load_this()?.into()
            } else {
                textual::Expr::null()
            };
            operands.insert(0, this);
            state.fb.call_static(&cons, obj.into(), operands)?;
            state.set_iid(iid, obj);
        }
        Instr::Hhbc(
            Hhbc::CGetL(lid, _)
            | Hhbc::CGetQuietL(lid, _)
            | Hhbc::CUGetL(lid, _)
            | Hhbc::ConsumeL(lid, _),
        ) => write_load_var(state, iid, lid)?,
        Instr::Hhbc(Hhbc::IsUnsetL(lid, _)) => {
            let result = state.call_builtin(
                hack::Builtin::Hhbc(hack::Hhbc::IsUnsetL),
                [Expr::deref(lid)],
            )?;
            state.set_iid(iid, result);
        }
        Instr::Hhbc(Hhbc::CGetS([field, class], _, _)) => {
            let class_id = lookup_constant_string(state.func, class).map(ClassName::from_bytes);
            let field_str = lookup_constant_string(state.func, field);
            let output = if let Some(field_str) = field_str {
                let field = util::escaped_string(field_str.as_bytes().as_bstr());
                let this = match class_id {
                    None => {
                        // "C"::foo
                        state.lookup_vid(class)
                    }
                    Some(cid) => {
                        // C::foo
                        // This isn't created by HackC but can be created by infer
                        // lowering.
                        state.load_static_class(cid?)?.into()
                    }
                };
                state.call_builtin(hack::Builtin::FieldGet, (this, field))?
            } else {
                // Although the rest of these are technically valid they're
                // basically impossible to produce with HackC.
                panic!("Unhandled CGetS");
            };
            state.set_iid(iid, output);
        }
        Instr::Hhbc(Hhbc::SetS([field, class, value], _, _)) => {
            // Note that "easy" SetS are lowered before this point.
            let class_str = lookup_constant_string(state.func, class);
            let field_str = lookup_constant_string(state.func, field);
            let value = state.lookup_vid(value);
            match (class_str, field_str) {
                (None, Some(f)) => {
                    // $x::foo
                    let obj = state.lookup_vid(class);
                    let field = ir::PropName::from_bytes(f)?;
                    state.store_mixed(
                        Expr::field(obj, textual::Ty::unknown(), FieldName::prop(field)),
                        value.clone(),
                    )?;
                }
                // Although the rest of these are technically valid they're
                // basically impossible to produce with HackC.
                _ => {
                    panic!("Unhandled SetS");
                }
            }

            state.set_iid(iid, value);
        }
        Instr::Hhbc(Hhbc::IncDecL(lid, op, _)) => write_inc_dec_l(state, iid, lid, op)?,
        Instr::Hhbc(Hhbc::NewObjD(clsid, _)) => {
            // NewObjD allocates a default initialized object; constructor invocation is a
            // *separate* instruction. Thus we can translate it directly as textual Alloc
            // instruction.
            let ty = class::non_static_ty(clsid).deref();
            let obj = state.fb.write_expr_stmt(Expr::Alloc(ty))?;
            // HHVM calls 86pinit via NewObjD (and friends) when necessary. We
            // can't be sure so just call it explicitly.
            state.fb.call_static(
                &mangle::FunctionName::Intrinsic(Intrinsic::PropInit(clsid)),
                obj.into(),
                (),
            )?;
            state.set_iid(iid, obj);
        }
        Instr::Hhbc(Hhbc::InstanceOfD(target, cid, nullable, _)) => {
            let ty = class::non_static_ty(cid).deref();
            let target = Box::new(state.lookup_vid(target));
            // The result of __sil_instanceof is unboxed int, but we need a boxed HackBool
            let output = state.call_builtin(
                hack::Builtin::Bool,
                [Expr::InstanceOf(target, ty, nullable)],
            )?;
            state.set_iid(iid, output);
        }
        Instr::Hhbc(Hhbc::ResolveClass(cid, _)) => {
            let vid = state.load_static_class(cid)?;
            state.set_iid(iid, vid);
        }
        Instr::Hhbc(Hhbc::ResolveClsMethodD(cid, method, _)) => {
            let that = state.load_static_class(cid)?;
            let name = mangle::FunctionName::Method(TypeName::StaticClass(cid), method);
            let expr = state.fb.write_alloc_curry(name, Some(that.into()), ())?;
            state.set_iid(iid, expr);
        }
        Instr::Hhbc(Hhbc::ResolveFunc(func_id, _)) => {
            let name = mangle::FunctionName::Function(func_id);
            let expr = state.fb.write_alloc_curry(name, None, ())?;
            state.set_iid(iid, expr);
        }
        Instr::Hhbc(Hhbc::ResolveMethCaller(func_id, _)) => {
            // ResolveMethCaller is weird in that HackC builds a function which
            // calls the method.
            let name = mangle::FunctionName::Function(func_id);
            let that = textual::Expr::null();
            let expr = state.fb.write_alloc_curry(name, None, [that])?;
            state.set_iid(iid, expr);
        }
        Instr::Hhbc(Hhbc::SelfCls(_)) => {
            let method_info = state
                .func_info
                .expect_method("SelfCls used in non-method context");
            let cid = method_info.class.name;
            let vid = state.load_static_class(cid)?;
            state.set_iid(iid, vid);
        }
        Instr::Hhbc(Hhbc::SetL(vid, lid, _)) => {
            write_set_var(state, lid, vid)?;
            // SetL emits the input as the output.
            state.copy_iid(iid, vid);
        }
        Instr::Hhbc(Hhbc::This(_)) => write_load_this(state, iid)?,
        Instr::Hhbc(Hhbc::UnsetL(lid, _)) => {
            state.store_mixed(
                textual::Expr::deref(lid),
                textual::Expr::Const(textual::Const::Null),
            )?;
        }
        Instr::MemberOp(ref mop) => member_op::write(state, iid, mop)?,
        Instr::Special(Special::Textual(Textual::AssertFalse(vid, _))) => {
            // I think "prune_not" means "stop if this expression IS true"...
            let pred = hack::expr_builtin(hack::Builtin::IsTrue, [state.lookup_vid(vid)]);
            state.fb.prune_not(pred)?;
        }
        Instr::Special(Special::Textual(Textual::AssertTrue(vid, _))) => {
            // I think "prune" means "stop if this expression IS NOT true"...
            let pred = hack::expr_builtin(hack::Builtin::IsTrue, [state.lookup_vid(vid)]);
            state.fb.prune(pred)?;
        }
        Instr::Special(Special::Textual(Textual::Deref(..))) => {
            // Do nothing - the expectation is that this will be emitted as a
            // Expr inlined in the target instruction (from lookup_iid()).
        }
        Instr::Special(Special::Textual(Textual::HackBuiltin {
            ref target,
            ref values,
            loc: _,
        })) => write_builtin(state, iid, target, values)?,
        Instr::Special(Special::Textual(Textual::LoadGlobal { id, is_const })) => {
            let name = match is_const {
                false => GlobalName::Global(id),
                true => GlobalName::GlobalConst(id),
            };
            let var = VarName::global(name);
            let expr = state.load_mixed(textual::Expr::deref(var))?;
            state.set_iid(iid, expr);
        }
        Instr::Special(Special::Textual(Textual::String(s))) => {
            let expr = {
                let s = util::escaped_string(s.as_bytes().as_bstr());
                let s = hack::expr_builtin(hack::Builtin::String, [s]);
                state.fb.write_expr_stmt(s)?
            };
            state.set_iid(iid, expr);
        }

        Instr::Special(Special::Copy(vid)) => {
            write_copy(state, iid, vid)?;
        }
        Instr::Special(Special::IrToBc(..)) => todo!(),
        Instr::Special(Special::Param) => todo!(),
        Instr::Special(Special::Select(vid, _idx)) => {
            textual_todo! {
                let vid = state.lookup_vid(vid);
                let expr = state.fb.write_expr_stmt(vid)?;
                state.set_iid(iid, expr);
            }
        }
        Instr::Special(Special::Tmp(..)) => todo!(),
        Instr::Special(Special::Tombstone) => todo!(),

        Instr::Hhbc(ref hhbc) => {
            // This should only handle instructions that can't be rewritten into
            // a simpler form (like control flow and generic calls). Everything
            // else should be handled in lower().
            textual_todo! {
                message = ("Non-lowered hhbc instr: {hhbc:?} (from {})",
                           ir::print::formatters::FmtFullLoc(state.func.repr.loc(hhbc.loc_id()))),
                use ir::instr::HasOperands;
                let name = mangle::FunctionName::Unmangled(format!("TODO_hhbc_{}", hhbc));
                let operands = instr
                    .operands()
                    .iter()
                    .map(|vid| state.lookup_vid(*vid))
                    .collect_vec();
                let output = state.fb.call(&name,operands)?;
                state.set_iid(iid, output);
            }
        }

        Instr::Terminator(_) => unreachable!(),
    }

    Ok(())
}

#[allow(clippy::todo)]
fn write_copy(state: &mut FuncState<'_, '_, '_>, iid: InstrId, vid: ValueId) -> Result {
    use hack::Builtin;
    use textual::Const;
    use typed_value::typed_value_expr;

    match vid.full() {
        ir::FullInstrId::Imm(cid) => {
            let imm = state.func.repr.imm(cid);
            let expr = match imm {
                Immediate::Bool(false) => Expr::Const(Const::False),
                Immediate::Bool(true) => Expr::Const(Const::True),
                Immediate::Dir => todo!(),
                Immediate::EnumClassLabel(..) => todo!(),
                Immediate::File => todo!(),
                Immediate::Float(f) => Expr::Const(Const::Float(*f)),
                Immediate::FuncCred => todo!(),
                Immediate::Int(i) => {
                    hack::expr_builtin(Builtin::Int, [Expr::Const(Const::Int(*i))])
                }
                Immediate::LazyClass(_cid) => todo!(),
                Immediate::Method => todo!(),
                Immediate::Named(..) => todo!(),
                Immediate::NewCol(..) => todo!(),
                Immediate::Null => Expr::Const(Const::Null),
                Immediate::String(s) => {
                    let s = util::escaped_string(s.as_bytes());
                    hack::expr_builtin(Builtin::String, [Expr::Const(Const::String(s))])
                }
                Immediate::Uninit => Expr::Const(Const::Null),
                Immediate::Vec(_) | Immediate::Dict(_) | Immediate::Keyset(_) => {
                    typed_value_expr(&imm.clone().try_into().unwrap())
                }
            };

            let expr = state.fb.write_expr_stmt(expr)?;
            state.set_iid(iid, expr);
        }
        ir::FullInstrId::Instr(instr) => state.copy_iid(iid, ValueId::from_instr(instr)),
        ir::FullInstrId::None => unreachable!(),
    }
    Ok(())
}

fn write_terminator(state: &mut FuncState<'_, '_, '_>, iid: InstrId) -> Result {
    let terminator = match state.func.repr.instr(iid) {
        Instr::Terminator(terminator) => terminator,
        _ => unreachable!(),
    };
    trace!("    Instr {iid}: {terminator:?}");

    state.update_loc(terminator.loc_id())?;

    match *terminator {
        Terminator::Enter(bid, _) | Terminator::Jmp(bid, _) => {
            state.fb.jmp(&[bid], ())?;
        }
        Terminator::Exit(msg, _) => {
            let msg = state.lookup_vid(msg);
            state.call_builtin(hack::Builtin::Hhbc(hack::Hhbc::Exit), [msg])?;
            state.fb.unreachable()?;
        }
        Terminator::Fatal(msg, _, _) => {
            let msg = state.lookup_vid(msg);
            state.call_builtin(hack::Builtin::Hhbc(hack::Hhbc::Fatal), [msg])?;
            state.fb.unreachable()?;
        }
        Terminator::JmpArgs(bid, ref params, _) => {
            let params = params.iter().map(|v| state.lookup_vid(*v)).collect_vec();
            state.fb.jmp(&[bid], params)?;
        }
        Terminator::JmpOp {
            cond: _,
            pred: _,
            targets: [true_bid, false_bid],
            loc: _,
        } => {
            // We just need to emit the jmp - the rewrite_jmp_ops() pass should
            // have already inserted assert in place on the target bids.
            state.fb.jmp(&[true_bid, false_bid], ())?;
        }
        Terminator::MemoGet(..) | Terminator::MemoGetEager(..) => {
            // This should have been lowered.
            unreachable!();
        }
        Terminator::Ret(vid, kind, _) => {
            let sid = state.lookup_vid(vid);
            state.fb.ret(sid, kind)?;
        }
        Terminator::Unreachable => {
            state.fb.unreachable()?;
        }

        Terminator::CallAsync(..)
        | Terminator::IterInit(..)
        | Terminator::IterNext(..)
        | Terminator::NativeImpl(..)
        | Terminator::RetCSuspended(..)
        | Terminator::RetM(..)
        | Terminator::SSwitch { .. }
        | Terminator::Switch { .. }
        | Terminator::ThrowAsTypeStructException { .. } => {
            state.write_todo(&format!("{}", terminator))?;
            state.fb.unreachable()?;
        }

        Terminator::Throw(vid, _) => {
            let expr = state.lookup_vid(vid);
            state.fb.throw(expr)?;
        }
    }

    Ok(())
}

fn write_builtin(
    state: &mut FuncState<'_, '_, '_>,
    iid: InstrId,
    target: &str,
    values: &[ValueId],
) -> Result {
    let params = values
        .iter()
        .map(|vid| state.lookup_vid(*vid))
        .collect_vec();
    let target = mangle::FunctionName::Unmangled(target.to_string());
    let output = state.fb.call(&target, params)?;
    state.set_iid(iid, output);
    Ok(())
}

fn write_load_this(state: &mut FuncState<'_, '_, '_>, iid: InstrId) -> Result {
    let sid = state.load_this()?;
    state.set_iid(iid, sid);
    Ok(())
}

fn write_load_var(state: &mut FuncState<'_, '_, '_>, iid: InstrId, lid: LocalId) -> Result {
    let sid = state.load_mixed(textual::Expr::deref(lid))?;
    state.set_iid(iid, sid);
    Ok(())
}

fn write_set_var(state: &mut FuncState<'_, '_, '_>, lid: LocalId, vid: ValueId) -> Result {
    let value = state.lookup_vid(vid);
    state.store_mixed(textual::Expr::deref(lid), value)
}

fn write_call(state: &mut FuncState<'_, '_, '_>, iid: InstrId, call: &ir::Call) -> Result {
    use ir::FCallArgsFlags;
    use ir::instr::CallDetail;

    let ir::Call {
        ref operands,
        context,
        ref detail,
        flags,
        num_rets,
        ref inouts,
        ref readonly,
        // TODO(named_params): We should support writing calls with named args.
        named_arg_names: _,
        loc: _,
    } = *call;

    let in_trait = state.func_info.declared_in_trait();

    if !inouts.as_ref().map_or(true, |inouts| inouts.is_empty()) {
        textual_todo! {
            state.fb.comment("TODO: inouts")?;
        }
    }

    let readonly: HashSet<u32> = if let Some(readonly) = readonly.as_ref() {
        readonly.iter().copied().collect()
    } else {
        HashSet::default()
    };

    if num_rets >= 2 {
        textual_todo! {
            state.fb.comment("TODO: num_rets >= 2")?;
        }
    }

    // flags &= FCallArgsFlags::LockWhileUnwinding - ignored
    let is_async = flags & FCallArgsFlags::HasAsyncEagerOffset != 0;

    let args = detail.args(operands);
    let mut args = args
        .iter()
        .copied()
        .enumerate()
        .map(|(idx, vid)| {
            let arg = state.lookup_vid(vid);
            if readonly.contains(&(idx as u32)) {
                // For readonly we'll pass the arg through a function that the
                // model can recognize so it understands that it needs some
                // extra analysis.
                hack::expr_builtin(hack::Builtin::SilReadonly, [arg])
            } else {
                arg
            }
        })
        .collect_vec();

    // Argument Order:
    // <params> <splat> <generics>

    // A 'generic' is a call with explicit generics:
    //   foo<int>(5)
    let mut generics = None;
    if flags & FCallArgsFlags::HasGenerics != 0 {
        generics = args.pop();
    }

    // A 'splat' is a call with an expanded array:
    //   foo(1, 2, ...$a)
    let mut splat = None;
    if flags & FCallArgsFlags::HasUnpack != 0 {
        // 'unpack' means that the last arg was a splat.
        splat = args.pop();
    }

    if flags & FCallArgsFlags::SkipRepack != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::SkipRepack")?;
        }
    }
    if flags & FCallArgsFlags::SkipCoeffectsCheck != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::SkipCoeffectsCheck")?;
        }
    }
    if flags & FCallArgsFlags::EnforceMutableReturn != 0 {
        // todo!();
    }
    if flags & FCallArgsFlags::EnforceReadonlyThis != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::EnforceReadonlyThis")?;
        }
    }
    if flags & FCallArgsFlags::ExplicitContext != 0 {
        if context != StringId::EMPTY {
            // For analysis context shouldn't really matter. For now with a
            // calling context just report it as a comment.
            let context = util::escaped_string(context.as_str().as_bytes());
            state.fb.comment(&format!("ExplicitContext: {context}"))?;
        }
    }
    if flags & FCallArgsFlags::HasInOut != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::HasInOut")?;
        }
    }
    if flags & FCallArgsFlags::EnforceInOut != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::EnforceInOut")?;
        }
    }
    if flags & FCallArgsFlags::EnforceReadonly != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::EnforceReadonly")?;
        }
    }
    if flags & FCallArgsFlags::NumArgsStart != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::NumArgsStart")?;
        }
    }

    if flags & FCallArgsFlags::HasNamedArgs != 0 {
        textual_todo! {
            state.fb.comment("TODO: FCallArgsFlags::HasNamedArgs")?;
        }
    }

    if let Some(splat) = splat {
        // For a splat we'll pass the splat through a function that the model
        // can recognize so it understands that it needs some extra analysis.
        let splat = hack::call_builtin(state.fb, hack::Builtin::SilSplat, [splat])?;
        args.push(splat.into());
    }

    if let Some(generics) = generics {
        // Mark the generics for the model.
        let generics = hack::call_builtin(state.fb, hack::Builtin::SilGenerics, [generics])?;
        args.push(generics.into());
    }

    let mut output = match *detail {
        CallDetail::FCallClsMethodD { clsid, method } => {
            // C::foo()
            let target = mangle::FunctionName::method(clsid, IsStatic::Static, method);
            let this = state.load_static_class(clsid)?;
            state.fb.call_static(&target, this.into(), args)?
        }
        CallDetail::FCallClsMethodM { method } => {
            // $c::foo()

            // TODO: figure out better typing. If this is coming from a
            // `classname` parameter we at least have a lower-bound.
            let target = mangle::FunctionName::untyped_method(method);
            let obj = state.lookup_vid(detail.class(operands));
            state.fb.call_virtual(&target, obj, args)?
        }
        CallDetail::FCallClsMethodSD { clsref, method } => match clsref {
            SpecialClsRef::SelfCls => {
                // self::foo() - Static call to the method in the current class.
                let mi = state.expect_method_info();
                let is_static = mi.is_static;
                // constants (and the constinit and cinit methods) defined in a trait should live in the
                // trait's own class object, whereas mutable fields/properties live in the class object of the
                // *using* class (accessed via self). This makes a difference if a constant is directly referenced
                // from the trait, as in TMyTrait::MYCONST, as we won't know what self is at that point
                let target = if in_trait && !method.is_86constinit() && !method.is_86cinit() {
                    let base = ClassName::intern("__self__");
                    mangle::FunctionName::method(base, is_static, method)
                } else {
                    mangle::FunctionName::method(mi.class.name, is_static, method)
                };
                let this = state.load_this()?;
                state.fb.call_static(&target, this.into(), args)?
            }
            SpecialClsRef::LateBoundCls => {
                // static::foo() - Virtual call to the method in the current class.

                // Note: Use an untyped method call instead of typed to make
                // textual happier.
                //
                //   let mi = state.expect_method_info();
                //   let target = FunctionName::method(mi.class.name, mi.is_static, method);
                let target = mangle::FunctionName::untyped_method(method);

                let this = state.load_this()?;
                state.fb.call_virtual(&target, this.into(), args)?
            }
            SpecialClsRef::ParentCls => {
                // parent::foo() - Static call to the method in the parent class.
                let mi = state.expect_method_info();
                let is_static = mi.is_static;
                let target = if in_trait {
                    let base = ClassName::intern("__parent__");
                    mangle::FunctionName::method(base, is_static, method)
                } else {
                    let base = if let Maybe::Just(base) = mi.class.base {
                        base
                    } else {
                        // Uh oh. We're asking to call parent::foo() when we don't
                        // have a known parent. This can happen in a trait...
                        ClassName::intern("__parent__")
                    };
                    mangle::FunctionName::method(base, is_static, method)
                };
                let this = state.load_this()?;
                state.fb.call_static(&target, this.into(), args)?
            }
            _ => unreachable!(),
        },
        CallDetail::FCallCtor => unreachable!(),
        CallDetail::FCallFunc => {
            // $foo()
            let target = detail.target(operands);
            let target = state.lookup_vid(target);
            let name = mangle::FunctionName::Intrinsic(Intrinsic::Invoke(TypeName::Unknown));
            state.fb.call_virtual(&name, target, args)?
        }
        CallDetail::FCallFuncD { func } => {
            // foo()
            let target = mangle::FunctionName::Function(func);
            // A top-level function is called like a class static in a special
            // top-level class. Its 'this' pointer is null.
            state.fb.call_static(&target, textual::Expr::null(), args)?
        }
        CallDetail::FCallObjMethod { .. } => state.write_todo("FCallObjMethod")?,
        CallDetail::FCallObjMethodD { flavor, method } => {
            // $x->y()

            // This should have been handled in lowering.
            assert!(flavor != ir::ObjMethodOp::NullSafe);

            // TODO: need to try to figure out the type.
            let target = mangle::FunctionName::untyped_method(method);
            let obj = state.lookup_vid(detail.obj(operands));
            state.fb.call_virtual(&target, obj, args)?
        }
    };

    if is_async {
        output = state.call_builtin(hack::Builtin::Hhbc(hack::Hhbc::Await), [output])?;
    }

    state.set_iid(iid, output);
    Ok(())
}

fn write_inc_dec_l(
    state: &mut FuncState<'_, '_, '_>,
    iid: InstrId,
    lid: LocalId,
    op: IncDecOp,
) -> Result {
    let builtin = match op {
        IncDecOp::PreInc => hack::Hhbc::Add,
        IncDecOp::PostInc => hack::Hhbc::Add,
        IncDecOp::PreDec => hack::Hhbc::Sub,
        IncDecOp::PostDec => hack::Hhbc::Sub,
        _ => unreachable!(),
    };

    let pre = state.load_mixed(textual::Expr::deref(lid))?;
    let one = state.call_builtin(hack::Builtin::Int, [1])?;
    let post = state.call_builtin(hack::Builtin::Hhbc(builtin), (pre, one))?;
    state.store_mixed(textual::Expr::deref(lid), post)?;

    let sid = match op {
        IncDecOp::PreInc | IncDecOp::PreDec => pre,
        IncDecOp::PostInc | IncDecOp::PostDec => post,
        _ => unreachable!(),
    };
    state.set_iid(iid, sid);

    Ok(())
}

pub(crate) struct FuncState<'a, 'b, 'c> {
    pub(crate) fb: &'a mut textual::FuncBuilder<'b, 'c>,
    pub(crate) func: &'a ir::Func,
    iid_mapping: ir::InstrIdMap<textual::Expr>,
    func_info: Arc<FuncInfo<'a>>,
}

impl<'a, 'b, 'c> FuncState<'a, 'b, 'c> {
    fn new(
        fb: &'a mut textual::FuncBuilder<'b, 'c>,
        func: &'a ir::Func,
        func_info: Arc<FuncInfo<'a>>,
    ) -> Self {
        Self {
            fb,
            func,
            iid_mapping: Default::default(),
            func_info,
        }
    }

    pub fn alloc_sid_for_iid(&mut self, iid: InstrId) -> Sid {
        let sid = self.fb.alloc_sid();
        self.set_iid(iid, sid);
        sid
    }

    pub(crate) fn call_builtin(
        &mut self,
        target: hack::Builtin,
        params: impl textual::VarArgs,
    ) -> Result<Sid> {
        hack::call_builtin(self.fb, target, params)
    }

    pub(crate) fn copy_iid(&mut self, iid: InstrId, input: ValueId) {
        let expr = self.lookup_vid(input);
        self.set_iid(iid, expr);
    }

    fn expect_method_info(&self) -> &MethodInfo<'_> {
        self.func_info.expect_method("not in class context")
    }

    /// Loads the static singleton for a class.
    fn load_static_class(&mut self, cid: ClassName) -> Result<textual::Sid> {
        // this used to go via $this when within the same class, but that doesn't play
        // well with infer's modular analysis, so we now call lazy_class_initialize
        // unconditionally
        let cname = TypeName::Class(cid);
        let ty = textual::Ty::Type(cname);
        self.fb.lazy_class_initialize(&ty)
    }

    pub(crate) fn load_mixed(&mut self, src: impl Into<textual::Expr>) -> Result<Sid> {
        self.fb.load(&textual::Ty::mixed_ptr(), src)
    }

    fn load_this(&mut self) -> Result<textual::Sid> {
        let var = LocalId::Named(ir::intern(special_idents::THIS));
        let mi = self.expect_method_info();
        let ty = mi.class_ty();
        let this = self.fb.load(&ty, textual::Expr::deref(var))?;
        Ok(this)
    }

    pub(crate) fn lookup_iid(&self, iid: InstrId) -> textual::Expr {
        if let Some(expr) = self.iid_mapping.get(&iid) {
            return expr.clone();
        }

        // The iid wasn't found.  Maybe it's a "special" reference (like a
        // Deref()) - pessimistically look for that.
        match self.func.repr.instr(iid) {
            Instr::Special(Special::Textual(Textual::Deref(lid))) => {
                return textual::Expr::deref(*lid);
            }
            _ => {}
        }

        panic!("failed to look up iid {iid}");
    }

    /// Look up a ValueId in the FuncState and return an Expr representing
    /// it. For InstrIds and complex Immediates return an Expr containing the
    /// (already emitted) Sid. For simple Immediates use an Expr representing the
    /// value directly.
    pub(crate) fn lookup_vid(&mut self, vid: ValueId) -> textual::Expr {
        match vid.full() {
            ir::FullInstrId::Instr(iid) => self.lookup_iid(iid),
            ir::FullInstrId::Imm(c) => {
                use hack::Builtin;
                use ir::CollectionType;
                let c = self.func.repr.imm(c);
                match c {
                    Immediate::Bool(false) => hack::expr_builtin(Builtin::Bool, [false]),
                    Immediate::Bool(true) => hack::expr_builtin(Builtin::Bool, [true]),
                    Immediate::Int(i) => hack::expr_builtin(Builtin::Int, [*i]),
                    Immediate::LazyClass(cid) => {
                        let ty = TypeName::Class(*cid);
                        textual::Expr::Const(textual::Const::LazyClass(ty))
                    }
                    Immediate::Null => textual::Expr::null(),
                    Immediate::String(s) => {
                        let s = util::escaped_string(s.as_bytes().as_bstr());
                        hack::expr_builtin(Builtin::String, [s])
                    }
                    Immediate::EnumClassLabel(..) => {
                        textual::Expr::Const(textual::Const::EnumClassLabel)
                    }
                    Immediate::Vec(_) | Immediate::Dict(_) | Immediate::Keyset(_) => {
                        textual_todo! { textual::Expr::null() }
                    }
                    Immediate::Dir => textual_todo! { textual::Expr::null() },
                    Immediate::Float(f) => hack::expr_builtin(Builtin::Float, [f.to_f64()]),
                    Immediate::File => textual_todo! { textual::Expr::null() },
                    Immediate::FuncCred => textual_todo! { textual::Expr::null() },
                    Immediate::Method => textual_todo! { textual::Expr::null() },
                    Immediate::NewCol(CollectionType::ImmMap) => {
                        hack::expr_builtin(Builtin::Hhbc(hack::Hhbc::NewColImmMap), ())
                    }
                    Immediate::NewCol(CollectionType::ImmSet) => {
                        hack::expr_builtin(Builtin::Hhbc(hack::Hhbc::NewColImmSet), ())
                    }
                    Immediate::NewCol(CollectionType::ImmVector) => {
                        hack::expr_builtin(Builtin::Hhbc(hack::Hhbc::NewColImmVector), ())
                    }
                    Immediate::NewCol(CollectionType::Map) => {
                        hack::expr_builtin(Builtin::Hhbc(hack::Hhbc::NewColMap), ())
                    }
                    Immediate::NewCol(CollectionType::Pair) => {
                        hack::expr_builtin(Builtin::Hhbc(hack::Hhbc::NewColPair), ())
                    }
                    Immediate::NewCol(CollectionType::Set) => {
                        hack::expr_builtin(Builtin::Hhbc(hack::Hhbc::NewColSet), ())
                    }
                    Immediate::NewCol(CollectionType::Vector) => {
                        hack::expr_builtin(Builtin::Hhbc(hack::Hhbc::NewColVector), ())
                    }
                    Immediate::Uninit => textual::Expr::null(),
                    Immediate::Named(..) | Immediate::NewCol(_) => unreachable!(),
                }
            }
            ir::FullInstrId::None => unreachable!(),
        }
    }

    pub(crate) fn set_iid(&mut self, iid: InstrId, expr: impl Into<textual::Expr>) {
        let expr = expr.into();
        let old = self.iid_mapping.insert(iid, expr);
        assert!(old.is_none());
    }

    pub(crate) fn store_mixed(
        &mut self,
        dst: impl Into<textual::Expr>,
        src: impl Into<textual::Expr>,
    ) -> Result {
        self.fb.store(dst, src, &textual::Ty::mixed_ptr())
    }

    pub(crate) fn update_loc(&mut self, loc: LocId) -> Result {
        if loc != LocId::NONE {
            let new = &self.func.repr.locs[loc];
            self.fb.write_loc(new)?;
        }
        Ok(())
    }

    pub(crate) fn write_todo(&mut self, msg: &str) -> Result<Sid> {
        textual_todo! {
            message = ("TODO: {msg}"),
            let target = mangle::FunctionName::Unmangled(format!("TODO_{msg}"));
            self.fb.call(&target, ())
        }
    }
}

/// Convert from a deterministic jump model to a non-deterministic model.
///
/// In Textual instead of "jump if" you say "jump to a, b" and then in 'a' and 'b'
/// you say "stop if my condition isn't met".
///
/// This inserts the needed 'assert_true' and 'assert_false' statements but
/// leaves the original JmpOp as a marker for where to jump to.
fn rewrite_jmp_ops(mut func: ir::Func) -> ir::Func {
    for bid in func.repr.block_ids() {
        match *func.repr.terminator(bid) {
            Terminator::JmpOp {
                cond,
                pred,
                targets: [mut true_bid, mut false_bid],
                loc,
            } => {
                // We need to rewrite this jump. Because we don't allow critical
                // edges we can just insert the 'assert' at the start of the
                // target block since we must be the only caller.
                trace!("    JmpOp at {bid} needs to be rewritten");
                match pred {
                    Predicate::Zero => {
                        std::mem::swap(&mut true_bid, &mut false_bid);
                    }
                    Predicate::NonZero => {}
                }

                let iid =
                    func.repr
                        .alloc_instr(Instr::Special(Special::Textual(Textual::AssertTrue(
                            cond, loc,
                        ))));
                func.repr.block_mut(true_bid).iids.insert(0, iid);

                let iid =
                    func.repr
                        .alloc_instr(Instr::Special(Special::Textual(Textual::AssertFalse(
                            cond, loc,
                        ))));
                func.repr.block_mut(false_bid).iids.insert(0, iid);
            }
            _ => {}
        }
    }

    func
}

#[derive(Clone)]
pub(crate) enum FuncInfo<'a> {
    Function(FunctionInfo),
    Method(MethodInfo<'a>),
}

impl<'a> FuncInfo<'a> {
    pub(crate) fn is_method(&self) -> bool {
        match self {
            FuncInfo::Function(_) => false,
            FuncInfo::Method(_) => true,
        }
    }

    pub(crate) fn expect_method(&self, why: &str) -> &MethodInfo<'a> {
        match self {
            FuncInfo::Function(_) => panic!("{}", why),
            FuncInfo::Method(mi) => mi,
        }
    }

    pub(crate) fn name_id(&self) -> ir::StringId {
        match self {
            FuncInfo::Function(fi) => fi.name.as_string_id(),
            FuncInfo::Method(mi) => mi.name.as_string_id(),
        }
    }

    pub(crate) fn attrs(&self) -> &ir::Attr {
        match self {
            FuncInfo::Function(fi) => &fi.attrs,
            FuncInfo::Method(mi) => &mi.attrs,
        }
    }

    pub(crate) fn declared_in_trait(&self) -> bool {
        match self {
            FuncInfo::Function(_) => false,
            FuncInfo::Method(mi) => mi.declared_in_trait(),
        }
    }

    pub(crate) fn is_async(&self) -> bool {
        match self {
            FuncInfo::Function(fi) => fi.flags.contains(FunctionFlags::ASYNC),
            FuncInfo::Method(mi) => mi.flags.contains(MethodFlags::IS_ASYNC),
        }
    }
}

// Extra data associated with a (non-class) function that aren't stored on the
// Func.
#[derive(Clone)]
pub(crate) struct FunctionInfo {
    pub(crate) name: FunctionName,
    pub(crate) attrs: ir::Attr,
    pub(crate) flags: FunctionFlags,
}

// Extra data associated with class methods that aren't stored on the Func.
#[derive(Clone)]
pub(crate) struct MethodInfo<'a> {
    pub(crate) name: MethodName,
    pub(crate) attrs: ir::Attr,
    pub(crate) class: &'a ir::Class,
    pub(crate) is_static: IsStatic,
    pub(crate) flags: MethodFlags,
}

impl MethodInfo<'_> {
    pub(crate) fn non_static_ty(&self) -> textual::Ty {
        class::non_static_ty(self.class.name)
    }

    pub(crate) fn class_ty(&self) -> textual::Ty {
        class::class_ty(self.class.name, self.is_static)
    }

    pub(crate) fn declared_in_trait(&self) -> bool {
        self.class.is_trait()
    }
}

/// Compare locals such that named ones go first followed by unnamed ones.
/// Ordering for named locals is stable and is based on their source names.
/// Unnamed locals have only their id which may differ accross runs. In which
/// case the IR would be non-deterministic and hence unstable ordering would be
/// the least of our concerns.
fn cmp_lid(x: &LocalId, y: &LocalId) -> std::cmp::Ordering {
    match (x, y) {
        (LocalId::Named(x_id), LocalId::Named(y_id)) => x_id.cmp(y_id),
        (LocalId::Named(_), LocalId::Unnamed(_)) => std::cmp::Ordering::Less,
        (LocalId::Unnamed(_), LocalId::Named(_)) => std::cmp::Ordering::Greater,
        (LocalId::Unnamed(x_id), LocalId::Unnamed(y_id)) => x_id.cmp(y_id),
    }
}

pub(crate) fn lookup_constant(func: &Func, mut vid: ValueId) -> Option<&ir::Immediate> {
    use ir::FullInstrId;
    loop {
        match vid.full() {
            FullInstrId::Instr(iid) => {
                let instr = func.repr.instr(iid);
                match instr {
                    // If the pointed-at instr is a copy then follow it and try
                    // again.
                    Instr::Special(Special::Copy(copy)) => {
                        vid = *copy;
                    }
                    // SetL's output is just its input, updating the local is a
                    // side-effect. Follow the input and try again.
                    Instr::Hhbc(Hhbc::SetL(input_vid, _, _)) => {
                        vid = *input_vid;
                    }
                    _ => return None,
                }
            }
            FullInstrId::Imm(cid) => {
                return Some(func.repr.imm(cid));
            }
            FullInstrId::None => {
                return None;
            }
        }
    }
}

pub(crate) fn lookup_constant_string(func: &Func, vid: ValueId) -> Option<ir::BytesId> {
    match lookup_constant(func, vid) {
        Some(Immediate::String(id)) => Some(*id),
        _ => None,
    }
}
