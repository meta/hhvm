// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.
//
// @generated SignedSource<<701f4ca7aac928af268ccd19d3c5ab1e>>
//
// To regenerate this file, run:
//   buck run @fbcode//mode/dev-nosan-lg fbcode//hphp/hack/src:oxidized_regen

#![allow(unused_imports)]
#![allow(unused_variables)]
#![allow(clippy::all)]
use super::node_mut::NodeMut;
use super::type_params::Params;
use super::visitor_mut::VisitorMut;
use crate::aast_defs::*;
use crate::aast_defs::{self};
use crate::ast_defs::*;
use crate::ast_defs::{self};
use crate::*;
impl<P: Params> NodeMut<P> for Abstraction {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_abstraction(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Abstraction::Concrete => Ok(()),
            Abstraction::Abstract => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Afield<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_afield(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Afield::AFvalue(a0) => a0.accept(c, v),
            Afield::AFkvalue(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for Argument<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_argument(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Argument::Ainout(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            Argument::Anormal(a0) => a0.accept(c, v),
            Argument::Anamed(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for AsExpr<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_as_expr(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            AsExpr::AsV(a0) => a0.accept(c, v),
            AsExpr::AsKv(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            AsExpr::AwaitAsV(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            AsExpr::AwaitAsKv(a0, a1, a2) => {
                a0.accept(c, v)?;
                a1.accept(c, v)?;
                a2.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for As_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_as_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.expr.accept(c, v)?;
        self.hint.accept(c, v)?;
        self.is_nullable.accept(c, v)?;
        self.enforce_deep.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Binop<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_binop(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.bop.accept(c, v)?;
        self.lhs.accept(c, v)?;
        self.rhs.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Block<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_block(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Bop {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_bop(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Bop::Plus => Ok(()),
            Bop::Minus => Ok(()),
            Bop::Star => Ok(()),
            Bop::Slash => Ok(()),
            Bop::Eqeq => Ok(()),
            Bop::Eqeqeq => Ok(()),
            Bop::Starstar => Ok(()),
            Bop::Diff => Ok(()),
            Bop::Diff2 => Ok(()),
            Bop::Ampamp => Ok(()),
            Bop::Barbar => Ok(()),
            Bop::Lt => Ok(()),
            Bop::Lte => Ok(()),
            Bop::Gt => Ok(()),
            Bop::Gte => Ok(()),
            Bop::Dot => Ok(()),
            Bop::Amp => Ok(()),
            Bop::Bar => Ok(()),
            Bop::Ltlt => Ok(()),
            Bop::Gtgt => Ok(()),
            Bop::Percent => Ok(()),
            Bop::Xor => Ok(()),
            Bop::Cmp => Ok(()),
            Bop::QuestionQuestion => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for CallExpr<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_call_expr(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.func.accept(c, v)?;
        self.targs.accept(c, v)?;
        self.args.accept(c, v)?;
        self.unpacked_arg.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for CaptureLid<P::Ex> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_capture_lid(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ex(c, &mut self.0)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Case<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_case(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Catch<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_catch(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)?;
        self.2.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassAbstractTypeconst {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_abstract_typeconst(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.as_constraint.accept(c, v)?;
        self.super_constraint.accept(c, v)?;
        self.default.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassAlias<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_alias(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.name.accept(c, v)?;
        self.tparams.accept(c, v)?;
        self.original.accept(c, v)?;
        self.original_tparams.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassConcreteTypeconst {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_concrete_typeconst(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.c_tc_type.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassConst<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_const(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.user_attributes.accept(c, v)?;
        self.type_.accept(c, v)?;
        self.id.accept(c, v)?;
        self.kind.accept(c, v)?;
        self.span.accept(c, v)?;
        self.doc_comment.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassConstKind<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_const_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ClassConstKind::CCAbstract(a0) => a0.accept(c, v),
            ClassConstKind::CCConcrete(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for ClassId<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_id(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ex(c, &mut self.0)?;
        self.1.accept(c, v)?;
        self.2.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassId_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_id_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ClassId_::CIparent => Ok(()),
            ClassId_::CIself => Ok(()),
            ClassId_::CIstatic => Ok(()),
            ClassId_::CIexpr(a0) => a0.accept(c, v),
            ClassId_::CIreified(a0) => a0.accept(c, v),
            ClassId_::CI(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for ClassPtrKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_ptr_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ClassPtrKind::CKclass => Ok(()),
            ClassPtrKind::CKenum => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for ClassReq {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_req(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassTypeconst {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_typeconst(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ClassTypeconst::TCAbstract(a0) => a0.accept(c, v),
            ClassTypeconst::TCConcrete(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for ClassTypeconstDef<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_typeconst_def(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.user_attributes.accept(c, v)?;
        self.name.accept(c, v)?;
        self.kind.accept(c, v)?;
        self.span.accept(c, v)?;
        self.doc_comment.accept(c, v)?;
        self.is_ctx.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassVar<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_var(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.final_.accept(c, v)?;
        self.xhp_attr.accept(c, v)?;
        self.abstract_.accept(c, v)?;
        self.readonly.accept(c, v)?;
        self.visibility.accept(c, v)?;
        self.type_.accept(c, v)?;
        self.id.accept(c, v)?;
        self.expr.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.doc_comment.accept(c, v)?;
        self.is_static.accept(c, v)?;
        self.span.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Class_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_class_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.span.accept(c, v)?;
        v.visit_en(c, &mut self.annotation)?;
        self.mode.accept(c, v)?;
        self.final_.accept(c, v)?;
        self.is_xhp.accept(c, v)?;
        self.has_xhp_keyword.accept(c, v)?;
        self.kind.accept(c, v)?;
        self.name.accept(c, v)?;
        self.tparams.accept(c, v)?;
        self.extends.accept(c, v)?;
        self.uses.accept(c, v)?;
        self.xhp_attr_uses.accept(c, v)?;
        self.xhp_category.accept(c, v)?;
        self.reqs.accept(c, v)?;
        self.implements.accept(c, v)?;
        self.consts.accept(c, v)?;
        self.typeconsts.accept(c, v)?;
        self.vars.accept(c, v)?;
        self.methods.accept(c, v)?;
        self.xhp_children.accept(c, v)?;
        self.xhp_attrs.accept(c, v)?;
        self.namespace.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.file_attributes.accept(c, v)?;
        self.docs_url.accept(c, v)?;
        self.enum_.accept(c, v)?;
        self.doc_comment.accept(c, v)?;
        self.emit_id.accept(c, v)?;
        self.internal.accept(c, v)?;
        self.module.accept(c, v)?;
        self.package.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ClassishKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_classish_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ClassishKind::Cclass(a0) => a0.accept(c, v),
            ClassishKind::Cinterface => Ok(()),
            ClassishKind::Ctrait => Ok(()),
            ClassishKind::Cenum => Ok(()),
            ClassishKind::CenumClass(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for CollectionTarg<P::Ex> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_collection_targ(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            CollectionTarg::CollectionTV(a0) => a0.accept(c, v),
            CollectionTarg::CollectionTKV(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for ConstraintKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_constraint_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ConstraintKind::ConstraintAs => Ok(()),
            ConstraintKind::ConstraintEq => Ok(()),
            ConstraintKind::ConstraintSuper => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Contexts {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_contexts(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for CtxRefinement {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ctx_refinement(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            CtxRefinement::CRexact(a0) => a0.accept(c, v),
            CtxRefinement::CRloose(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for CtxRefinementBounds {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ctx_refinement_bounds(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.lower.accept(c, v)?;
        self.upper.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Def<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_def(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        #[inline]
        fn helper0<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Sid, Vec<Def<Ex, En>>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        match self {
            Def::Fun(a0) => a0.accept(c, v),
            Def::Class(a0) => a0.accept(c, v),
            Def::ClassAlias(a0) => a0.accept(c, v),
            Def::Stmt(a0) => a0.accept(c, v),
            Def::Typedef(a0) => a0.accept(c, v),
            Def::Constant(a0) => a0.accept(c, v),
            Def::Namespace(a) => helper0(a, c, v),
            Def::NamespaceUse(a0) => a0.accept(c, v),
            Def::SetNamespaceEnv(a0) => a0.accept(c, v),
            Def::FileAttributes(a0) => a0.accept(c, v),
            Def::Module(a0) => a0.accept(c, v),
            Def::SetModule(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for DefaultCase<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_default_case(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for DestructureShape<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_destructure_shape(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.pos.accept(c, v)?;
        self.fields.accept(c, v)?;
        self.ellipsis.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for DestructureShapeField<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_destructure_shape_field(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.optional.accept(c, v)?;
        self.name.accept(c, v)?;
        self.target.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for DestructureTarget<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_destructure_target(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ex(c, &mut self.0)?;
        v.visit_en(c, &mut self.1)?;
        self.2.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for DestructureTarget_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_destructure_target_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            DestructureTarget_::DtLvar(a0) => a0.accept(c, v),
            DestructureTarget_::DtWildcard(a0) => a0.accept(c, v),
            DestructureTarget_::DtShape(a0) => a0.accept(c, v),
            DestructureTarget_::DtTuple(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for DestructureTuple<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_destructure_tuple(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.pos.accept(c, v)?;
        self.entries.accept(c, v)?;
        self.ellipsis.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for DestructureTupleEntry<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_destructure_tuple_entry(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.optional.accept(c, v)?;
        self.target.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Efun<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_efun(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.fun.accept(c, v)?;
        self.use_.accept(c, v)?;
        self.closure_class_name.accept(c, v)?;
        self.is_expr_tree_virtual_expr.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for EmitId {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_emit_id(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            EmitId::EmitId(a0) => a0.accept(c, v),
            EmitId::Anonymous => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Enum_ {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_enum_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.base.accept(c, v)?;
        self.constraint.accept(c, v)?;
        self.includes.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for EtSplice<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_et_splice(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.extract_client_type.accept(c, v)?;
        self.contains_await.accept(c, v)?;
        self.macro_variables.accept(c, v)?;
        self.temp_lid.accept(c, v)?;
        self.spliced_expr.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Expr<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_expr(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ex(c, &mut self.0)?;
        self.1.accept(c, v)?;
        self.2.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Expr_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_expr_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        #[inline]
        fn helper0<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<((Pos, VcKind), Option<Targ<Ex>>, Vec<Expr<Ex, En>>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper1<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(
                (Pos, KvcKind),
                Option<(Targ<Ex>, Targ<Ex>)>,
                Vec<Field<Ex, En>>,
            )>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper2<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Option<Expr<Ex, En>>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper3<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Expr<Ex, En>, OperatorNullFlavor, PropOrMethod)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)?;
            a.3.accept(c, v)
        }
        #[inline]
        fn helper4<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(ClassId<Ex, En>, Pstring, PropOrMethod)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper5<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(ClassId<Ex, En>, Pstring)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper6<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(FunctionPtrId<Ex, En>, Vec<Targ<Ex>>, FunctionPointerSource)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper7<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(String, Expr<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper8<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Hint, Expr<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper9<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(ast_defs::Uop, Expr<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper10<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Option<ast_defs::Bop>, Expr<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper11<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Lid, Expr<Ex, En>, Expr<Ex, En>, OperatorNullFlavor)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)?;
            a.3.accept(c, v)
        }
        #[inline]
        fn helper12<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Option<Expr<Ex, En>>, Expr<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper13<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Hint)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper14<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(
                ClassId<Ex, En>,
                Vec<Targ<Ex>>,
                Vec<Argument<Ex, En>>,
                Option<Expr<Ex, En>>,
                Ex,
            )>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)?;
            a.3.accept(c, v)?;
            v.visit_ex(c, &mut a.4)
        }
        #[inline]
        fn helper15<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Fun_<Ex, En>, Vec<CaptureLid<Ex>>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper16<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(ClassName, Vec<XhpAttribute<Ex, En>>, Vec<Expr<Ex, En>>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper17<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(ImportFlavor, Expr<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper18<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(ClassName, Option<CollectionTarg<Ex>>, Vec<Afield<Ex, En>>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper19<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(ClassName, Pstring)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper20<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Option<(Targ<Ex>, Targ<Ex>)>, Expr<Ex, En>, Expr<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper21<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Option<ClassName>, String)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper22<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Ex, Ex, HoleSource)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            v.visit_ex(c, &mut a.1)?;
            v.visit_ex(c, &mut a.2)?;
            a.3.accept(c, v)
        }
        match self {
            Expr_::Null => Ok(()),
            Expr_::True => Ok(()),
            Expr_::False => Ok(()),
            Expr_::Shape(a0) => a0.accept(c, v),
            Expr_::ValCollection(a) => helper0(a, c, v),
            Expr_::KeyValCollection(a) => helper1(a, c, v),
            Expr_::This => Ok(()),
            Expr_::Omitted => Ok(()),
            Expr_::Invalid(a0) => a0.accept(c, v),
            Expr_::Id(a0) => a0.accept(c, v),
            Expr_::Lvar(a0) => a0.accept(c, v),
            Expr_::Dollardollar(a0) => a0.accept(c, v),
            Expr_::Clone(a0) => a0.accept(c, v),
            Expr_::ArrayGet(a) => helper2(a, c, v),
            Expr_::ObjGet(a) => helper3(a, c, v),
            Expr_::ClassGet(a) => helper4(a, c, v),
            Expr_::ClassConst(a) => helper5(a, c, v),
            Expr_::Call(a0) => a0.accept(c, v),
            Expr_::FunctionPointer(a) => helper6(a, c, v),
            Expr_::Int(a0) => a0.accept(c, v),
            Expr_::Float(a0) => a0.accept(c, v),
            Expr_::String(a0) => a0.accept(c, v),
            Expr_::String2(a0) => a0.accept(c, v),
            Expr_::PrefixedString(a) => helper7(a, c, v),
            Expr_::Yield(a0) => a0.accept(c, v),
            Expr_::Await(a0) => a0.accept(c, v),
            Expr_::Delay(a0) => a0.accept(c, v),
            Expr_::ReadonlyExpr(a0) => a0.accept(c, v),
            Expr_::Tuple(a0) => a0.accept(c, v),
            Expr_::List(a0) => a0.accept(c, v),
            Expr_::DestructureShape(a0) => a0.accept(c, v),
            Expr_::DestructureTuple(a0) => a0.accept(c, v),
            Expr_::Cast(a) => helper8(a, c, v),
            Expr_::Unop(a) => helper9(a, c, v),
            Expr_::Binop(a0) => a0.accept(c, v),
            Expr_::Assign(a) => helper10(a, c, v),
            Expr_::Pipe(a) => helper11(a, c, v),
            Expr_::Eif(a) => helper12(a, c, v),
            Expr_::Is(a) => helper13(a, c, v),
            Expr_::As(a0) => a0.accept(c, v),
            Expr_::New(a) => helper14(a, c, v),
            Expr_::Efun(a0) => a0.accept(c, v),
            Expr_::Lfun(a) => helper15(a, c, v),
            Expr_::Xml(a) => helper16(a, c, v),
            Expr_::Import(a) => helper17(a, c, v),
            Expr_::Collection(a) => helper18(a, c, v),
            Expr_::ExpressionTree(a0) => a0.accept(c, v),
            Expr_::Lplaceholder(a0) => a0.accept(c, v),
            Expr_::MethodCaller(a) => helper19(a, c, v),
            Expr_::Pair(a) => helper20(a, c, v),
            Expr_::ETSplice(a0) => a0.accept(c, v),
            Expr_::EnumClassLabel(a) => helper21(a, c, v),
            Expr_::Hole(a) => helper22(a, c, v),
            Expr_::Package(a0) => a0.accept(c, v),
            Expr_::Nameof(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for ExpressionTree<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_expression_tree(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.class.accept(c, v)?;
        self.runtime_expr.accept(c, v)?;
        self.free_vars.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Field<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_field(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for FileAttribute<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_file_attribute(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.user_attributes.accept(c, v)?;
        self.namespace.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for FinallyBlock<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_finally_block(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for FunDef<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_fun_def(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.namespace.accept(c, v)?;
        self.file_attributes.accept(c, v)?;
        self.mode.accept(c, v)?;
        self.name.accept(c, v)?;
        self.fun.accept(c, v)?;
        self.internal.accept(c, v)?;
        self.module.accept(c, v)?;
        self.tparams.accept(c, v)?;
        self.where_constraints.accept(c, v)?;
        self.package.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for FunKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_fun_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            FunKind::FSync => Ok(()),
            FunKind::FAsync => Ok(()),
            FunKind::FGenerator => Ok(()),
            FunKind::FAsyncGenerator => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for FunParam<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_fun_param(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ex(c, &mut self.annotation)?;
        self.type_hint.accept(c, v)?;
        self.pos.accept(c, v)?;
        self.name.accept(c, v)?;
        self.info.accept(c, v)?;
        self.readonly.accept(c, v)?;
        self.splat.accept(c, v)?;
        self.callconv.accept(c, v)?;
        self.named.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.visibility.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for FunParamInfo<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_fun_param_info(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            FunParamInfo::ParamOptional(a0) => a0.accept(c, v),
            FunParamInfo::ParamRequired => Ok(()),
            FunParamInfo::ParamVariadic => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Fun_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_fun_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.span.accept(c, v)?;
        self.readonly_this.accept(c, v)?;
        v.visit_en(c, &mut self.annotation)?;
        self.readonly_ret.accept(c, v)?;
        self.tparams.accept(c, v)?;
        self.ret.accept(c, v)?;
        self.params.accept(c, v)?;
        self.ctxs.accept(c, v)?;
        self.unsafe_ctxs.accept(c, v)?;
        self.body.accept(c, v)?;
        self.fun_kind.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.external.accept(c, v)?;
        self.hidden.accept(c, v)?;
        self.doc_comment.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for FuncBody<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_func_body(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.fb_ast.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for FunctionPointerSource {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_function_pointer_source(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            FunctionPointerSource::Code => Ok(()),
            FunctionPointerSource::Lowered => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for FunctionPtrId<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_function_ptr_id(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            FunctionPtrId::FPId(a0) => a0.accept(c, v),
            FunctionPtrId::FPClassConst(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for Gconst<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_gconst(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_en(c, &mut self.annotation)?;
        self.mode.accept(c, v)?;
        self.name.accept(c, v)?;
        self.type_.accept(c, v)?;
        self.value.accept(c, v)?;
        self.namespace.accept(c, v)?;
        self.span.accept(c, v)?;
        self.emit_id.accept(c, v)?;
        self.module.accept(c, v)?;
        self.package.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for HfParamInfo {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_hf_param_info(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.kind.accept(c, v)?;
        self.readonlyness.accept(c, v)?;
        self.optional.accept(c, v)?;
        self.splat.accept(c, v)?;
        self.named.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Hint {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_hint(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for HintFun {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_hint_fun(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.is_readonly.accept(c, v)?;
        self.tparams.accept(c, v)?;
        self.param_tys.accept(c, v)?;
        self.param_info.accept(c, v)?;
        self.variadic_ty.accept(c, v)?;
        self.named_variadic_ty.accept(c, v)?;
        self.ctxs.accept(c, v)?;
        self.return_ty.accept(c, v)?;
        self.is_readonly_return.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for HintTparam {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_hint_tparam(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.name.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.constraints.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Hint_ {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_hint_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Hint_::Hprim(a0) => a0.accept(c, v),
            Hint_::Happly(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            Hint_::Hoption(a0) => a0.accept(c, v),
            Hint_::Hlike(a0) => a0.accept(c, v),
            Hint_::Hfun(a0) => a0.accept(c, v),
            Hint_::Htuple(a0) => a0.accept(c, v),
            Hint_::HclassPtr(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            Hint_::Hshape(a0) => a0.accept(c, v),
            Hint_::Haccess(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            Hint_::Hsoft(a0) => a0.accept(c, v),
            Hint_::Hrefinement(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            Hint_::Hmixed => Ok(()),
            Hint_::Hwildcard => Ok(()),
            Hint_::Hnonnull => Ok(()),
            Hint_::Habstr(a0) => a0.accept(c, v),
            Hint_::HvecOrDict(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            Hint_::Hthis => Ok(()),
            Hint_::Hdynamic => Ok(()),
            Hint_::Hnothing => Ok(()),
            Hint_::Hunion(a0) => a0.accept(c, v),
            Hint_::Hintersection(a0) => a0.accept(c, v),
            Hint_::HfunContext(a0) => a0.accept(c, v),
            Hint_::Hvar(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for HoleSource {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_hole_source(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            HoleSource::Typing => Ok(()),
            HoleSource::UnsafeCast(a0) => a0.accept(c, v),
            HoleSource::UnsafeNonnullCast => Ok(()),
            HoleSource::EnforcedCast(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for Id {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_id(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ImportFlavor {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_import_flavor(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ImportFlavor::Include => Ok(()),
            ImportFlavor::Require => Ok(()),
            ImportFlavor::IncludeOnce => Ok(()),
            ImportFlavor::RequireOnce => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for KvcKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_kvc_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            KvcKind::Map => Ok(()),
            KvcKind::ImmMap => Ok(()),
            KvcKind::Dict => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Lid {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_lid(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for LoopCond<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_loop_cond(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)?;
        self.2.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for LoopIter<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_loop_iter(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)?;
        self.2.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Method_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_method_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.span.accept(c, v)?;
        v.visit_en(c, &mut self.annotation)?;
        self.final_.accept(c, v)?;
        self.abstract_.accept(c, v)?;
        self.static_.accept(c, v)?;
        self.readonly_this.accept(c, v)?;
        self.visibility.accept(c, v)?;
        self.name.accept(c, v)?;
        self.tparams.accept(c, v)?;
        self.where_constraints.accept(c, v)?;
        self.params.accept(c, v)?;
        self.ctxs.accept(c, v)?;
        self.unsafe_ctxs.accept(c, v)?;
        self.body.accept(c, v)?;
        self.fun_kind.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.readonly_ret.accept(c, v)?;
        self.ret.accept(c, v)?;
        self.external.accept(c, v)?;
        self.hidden.accept(c, v)?;
        self.doc_comment.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ModuleDef<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_module_def(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_en(c, &mut self.annotation)?;
        self.name.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.file_attributes.accept(c, v)?;
        self.span.accept(c, v)?;
        self.mode.accept(c, v)?;
        self.doc_comment.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for NastShapeInfo {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_nast_shape_info(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.allows_unknown_fields.accept(c, v)?;
        self.field_map.accept(c, v)?;
        self.unknown_fields_type.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for NsKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ns_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            NsKind::NSNamespace => Ok(()),
            NsKind::NSClass => Ok(()),
            NsKind::NSClassAndNamespace => Ok(()),
            NsKind::NSFun => Ok(()),
            NsKind::NSConst => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for OperatorNullFlavor {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_operator_null_flavor(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            OperatorNullFlavor::Regular => Ok(()),
            OperatorNullFlavor::Nullsafe => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for OptionalKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_optional_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            OptionalKind::Optional => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for PackageMembership {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_package_membership(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            PackageMembership::PackageOverride(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            PackageMembership::PackageConfigAssignment(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for ParamKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_param_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ParamKind::Pinout(a0) => a0.accept(c, v),
            ParamKind::Pnormal => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for ParamNamed {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_param_named(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ParamNamed::ParamNamed => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for PatRefinement {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_pat_refinement(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.pos.accept(c, v)?;
        self.id.accept(c, v)?;
        self.hint.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for PatVar {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_pat_var(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.pos.accept(c, v)?;
        self.id.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Pattern {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_pattern(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Pattern::PVar(a0) => a0.accept(c, v),
            Pattern::PRefinement(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for Program<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_program(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for PropOrMethod {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_prop_or_method(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            PropOrMethod::IsProp => Ok(()),
            PropOrMethod::IsMethod => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for ReadonlyKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_readonly_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ReadonlyKind::Readonly => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Refinement {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_refinement(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Refinement::Rctx(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            Refinement::Rtype(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for ReifyKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_reify_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ReifyKind::Erased => Ok(()),
            ReifyKind::SoftReified => Ok(()),
            ReifyKind::Reified => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for RequireKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_require_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            RequireKind::RequireExtends => Ok(()),
            RequireKind::RequireImplements => Ok(()),
            RequireKind::RequireClass => Ok(()),
            RequireKind::RequireThisAs => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for ShapeElement {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_shape_element(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ShapeElement::SEField(a0) => a0.accept(c, v),
            ShapeElement::SESplat(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for ShapeExprField<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_shape_expr_field(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ShapeExprField::SFField(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            ShapeExprField::SFSplat(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for ShapeFieldInfo {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_shape_field_info(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.optional.accept(c, v)?;
        self.hint.accept(c, v)?;
        self.name.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for ShapeFieldName {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_shape_field_name(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            ShapeFieldName::SFlitStr(a0) => a0.accept(c, v),
            ShapeFieldName::SFclassname(a0) => a0.accept(c, v),
            ShapeFieldName::SFclassConst(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for SplatKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_splat_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            SplatKind::Splat => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Stmt<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_stmt(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for StmtMatch<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_stmt_match(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.expr.accept(c, v)?;
        self.arms.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for StmtMatchArm<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_stmt_match_arm(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.pat.accept(c, v)?;
        self.body.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Stmt_<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_stmt_(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        #[inline]
        fn helper0<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Vec<(Lid, Expr<Ex, En>)>, Block<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper1<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Block<Ex, En>, Block<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper2<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Block<Ex, En>, LoopCond<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper3<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(LoopCond<Ex, En>, Block<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        #[inline]
        fn helper4<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(
                Vec<Expr<Ex, En>>,
                Option<LoopCond<Ex, En>>,
                LoopIter<Ex, En>,
                Block<Ex, En>,
            )>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)?;
            a.3.accept(c, v)
        }
        #[inline]
        fn helper5<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, Vec<Case<Ex, En>>, Option<DefaultCase<Ex, En>>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper6<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Expr<Ex, En>, AsExpr<Ex, En>, Block<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper7<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Block<Ex, En>, Vec<Catch<Ex, En>>, FinallyBlock<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)?;
            a.2.accept(c, v)
        }
        #[inline]
        fn helper8<'node, P: Params + Params<Ex = Ex> + Params<En = En>, Ex, En>(
            a: &'node mut Box<(Option<Vec<Lid>>, Block<Ex, En>)>,
            c: &mut P::Context,
            v: &mut dyn VisitorMut<'node, Params = P>,
        ) -> Result<(), P::Error> {
            a.0.accept(c, v)?;
            a.1.accept(c, v)
        }
        match self {
            Stmt_::Noop => Ok(()),
            Stmt_::Fallthrough => Ok(()),
            Stmt_::Expr(a0) => a0.accept(c, v),
            Stmt_::Break => Ok(()),
            Stmt_::Continue => Ok(()),
            Stmt_::Throw(a0) => a0.accept(c, v),
            Stmt_::Return(a0) => a0.accept(c, v),
            Stmt_::YieldBreak => Ok(()),
            Stmt_::Awaitall(a) => helper0(a, c, v),
            Stmt_::Concurrent(a0) => a0.accept(c, v),
            Stmt_::If(a) => helper1(a, c, v),
            Stmt_::Do(a) => helper2(a, c, v),
            Stmt_::While(a) => helper3(a, c, v),
            Stmt_::Using(a0) => a0.accept(c, v),
            Stmt_::For(a) => helper4(a, c, v),
            Stmt_::Switch(a) => helper5(a, c, v),
            Stmt_::Match(a0) => a0.accept(c, v),
            Stmt_::Foreach(a) => helper6(a, c, v),
            Stmt_::Try(a) => helper7(a, c, v),
            Stmt_::Block(a) => helper8(a, c, v),
            Stmt_::Markup(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for Targ<P::Ex> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_targ(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ex(c, &mut self.0)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Tparam<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_tparam(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.variance.accept(c, v)?;
        self.name.accept(c, v)?;
        self.constraints.accept(c, v)?;
        self.reified.accept(c, v)?;
        self.user_attributes.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Tprim {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_tprim(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Tprim::Tnull => Ok(()),
            Tprim::Tvoid => Ok(()),
            Tprim::Tint => Ok(()),
            Tprim::Tbool => Ok(()),
            Tprim::Tfloat => Ok(()),
            Tprim::Tresource => Ok(()),
            Tprim::Tnum => Ok(()),
            Tprim::Tarraykey => Ok(()),
            Tprim::Tnoreturn => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for TupleExtra {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_tuple_extra(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            TupleExtra::Hextra(a0) => a0.accept(c, v),
            TupleExtra::Hsplat(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for TupleExtraInfo {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_tuple_extra_info(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.optional.accept(c, v)?;
        self.variadic.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for TupleInfo {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_tuple_info(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.required.accept(c, v)?;
        self.extra.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for TypeHint<P::Ex> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_type_hint(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_ex(c, &mut self.0)?;
        self.1.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for TypeRefinement {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_type_refinement(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            TypeRefinement::TRexact(a0) => a0.accept(c, v),
            TypeRefinement::TRloose(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for TypeRefinementBounds {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_type_refinement_bounds(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.lower.accept(c, v)?;
        self.upper.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Typedef<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_typedef(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_en(c, &mut self.annotation)?;
        self.name.accept(c, v)?;
        self.tparams.accept(c, v)?;
        self.as_constraint.accept(c, v)?;
        self.super_constraint.accept(c, v)?;
        self.assignment.accept(c, v)?;
        self.runtime_type.accept(c, v)?;
        self.user_attributes.accept(c, v)?;
        self.file_attributes.accept(c, v)?;
        self.mode.accept(c, v)?;
        self.namespace.accept(c, v)?;
        self.span.accept(c, v)?;
        self.emit_id.accept(c, v)?;
        self.is_ctx.accept(c, v)?;
        self.internal.accept(c, v)?;
        self.module.accept(c, v)?;
        self.docs_url.accept(c, v)?;
        self.doc_comment.accept(c, v)?;
        self.package.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for TypedefAssignment {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_typedef_assignment(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            TypedefAssignment::SimpleTypeDef(a0) => a0.accept(c, v),
            TypedefAssignment::CaseType(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for TypedefCaseTypeVariant {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_typedef_case_type_variant(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.hint.accept(c, v)?;
        self.where_constraints.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for TypedefVisibility {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_typedef_visibility(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            TypedefVisibility::Transparent => Ok(()),
            TypedefVisibility::Opaque => Ok(()),
            TypedefVisibility::OpaqueModule => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for TypedefVisibilityAndHint {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_typedef_visibility_and_hint(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.vis.accept(c, v)?;
        self.hint.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Uop {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_uop(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Uop::Utild => Ok(()),
            Uop::Unot => Ok(()),
            Uop::Uplus => Ok(()),
            Uop::Uminus => Ok(()),
            Uop::Uincr => Ok(()),
            Uop::Udecr => Ok(()),
            Uop::Upincr => Ok(()),
            Uop::Updecr => Ok(()),
            Uop::Usilence => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for UserAttribute<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_user_attribute(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.name.accept(c, v)?;
        self.params.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for UserAttributes<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_user_attributes(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for UsingStmt<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_using_stmt(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.is_block_scoped.accept(c, v)?;
        self.has_await.accept(c, v)?;
        self.exprs.accept(c, v)?;
        self.block.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for Variance {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_variance(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Variance::Covariant => Ok(()),
            Variance::Contravariant => Ok(()),
            Variance::Invariant => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for VcKind {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_vc_kind(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            VcKind::Vector => Ok(()),
            VcKind::ImmVector => Ok(()),
            VcKind::Vec => Ok(()),
            VcKind::Set => Ok(()),
            VcKind::ImmSet => Ok(()),
            VcKind::Keyset => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for Visibility {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_visibility(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            Visibility::Private => Ok(()),
            Visibility::Public => Ok(()),
            Visibility::Protected => Ok(()),
            Visibility::Internal => Ok(()),
            Visibility::ProtectedInternal => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for WhereConstraintHint {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_where_constraint_hint(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)?;
        self.2.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for XhpAttr<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_attr(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.0.accept(c, v)?;
        self.1.accept(c, v)?;
        self.2.accept(c, v)?;
        self.3.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for XhpAttrInfo {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_attr_info(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.like.accept(c, v)?;
        self.tag.accept(c, v)?;
        self.enum_values.accept(c, v)
    }
}
impl<P: Params> NodeMut<P> for XhpAttrTag {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_attr_tag(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            XhpAttrTag::Required => Ok(()),
            XhpAttrTag::LateInit => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for XhpAttribute<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_attribute(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            XhpAttribute::XhpSimple(a0) => a0.accept(c, v),
            XhpAttribute::XhpSpread(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for XhpChild {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_child(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            XhpChild::ChildName(a0) => a0.accept(c, v),
            XhpChild::ChildList(a0) => a0.accept(c, v),
            XhpChild::ChildUnary(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
            XhpChild::ChildBinary(a0, a1) => {
                a0.accept(c, v)?;
                a1.accept(c, v)
            }
        }
    }
}
impl<P: Params> NodeMut<P> for XhpChildOp {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_child_op(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            XhpChildOp::ChildStar => Ok(()),
            XhpChildOp::ChildPlus => Ok(()),
            XhpChildOp::ChildQuestion => Ok(()),
        }
    }
}
impl<P: Params> NodeMut<P> for XhpEnumValue {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_enum_value(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        match self {
            XhpEnumValue::XEVInt(a0) => a0.accept(c, v),
            XhpEnumValue::XEVString(a0) => a0.accept(c, v),
        }
    }
}
impl<P: Params> NodeMut<P> for XhpSimple<P::Ex, P::En> {
    fn accept<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        v.visit_xhp_simple(c, self)
    }
    fn recurse<'node>(
        &'node mut self,
        c: &mut P::Context,
        v: &mut dyn VisitorMut<'node, Params = P>,
    ) -> Result<(), P::Error> {
        self.name.accept(c, v)?;
        v.visit_ex(c, &mut self.type_)?;
        self.expr.accept(c, v)
    }
}
