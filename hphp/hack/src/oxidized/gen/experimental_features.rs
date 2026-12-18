// Copyright (c) Facebook, Inc. and its affiliates.
//
// This source code is licensed under the MIT license found in the
// LICENSE file in the "hack" directory of this source tree.
//
// @generated SignedSource<<fa9b9ad22adfa3144ca6a473e1bffbf0>>
//
// To regenerate this file, run:
//   buck run @fbcode//mode/dev-nosan-lg fbcode//hphp/hack/src:oxidized_regen

use arena_trait::TrivialDrop;
use eq_modulo_pos::EqModuloPos;
use no_pos_hash::NoPosHash;
use ocamlrep::FromOcamlRep;
use ocamlrep::FromOcamlRepIn;
use ocamlrep::ToOcamlRep;
use serde::Deserialize;
use serde::Serialize;
use strum::Display;
use strum::EnumIter;
use strum::EnumString;
use strum::IntoStaticStr;

#[allow(unused_imports)]
use crate::*;

#[derive(
    Clone,
    Copy,
    Debug,
    Deserialize,
    EnumString,
    Eq,
    EqModuloPos,
    FromOcamlRep,
    FromOcamlRepIn,
    Hash,
    NoPosHash,
    Ord,
    PartialEq,
    PartialOrd,
    Serialize,
    ToOcamlRep
)]
#[rust_to_ocaml(attr = "deriving (eq, ord, show)")]
#[repr(u8)]
pub enum FeatureStatus {
    /// An Unstable feature can only be enabled if the allow_unstable_features
    /// parser option is set, or in an .hhi.
    Unstable,
    /// A Preview feature can always be enabled.
    Preview,
    Migration,
    Deprecated,
    /// An OngoingRelease feature is always considered enabled.
    OngoingRelease,
}
impl TrivialDrop for FeatureStatus {}
arena_deserializer::impl_deserialize_in_arena!(FeatureStatus);

/// Experimental features are enabled with a file attribute
/// <<file:__EnableUnstableFeatures('feature_name')>> where the feature name is
/// one of these construcors written in snake_case.
#[derive(
    Clone,
    Copy,
    Debug,
    Deserialize,
    Display,
    EnumIter,
    EnumString,
    Eq,
    EqModuloPos,
    FromOcamlRep,
    FromOcamlRepIn,
    Hash,
    IntoStaticStr,
    NoPosHash,
    Ord,
    PartialEq,
    PartialOrd,
    Serialize,
    ToOcamlRep
)]
#[rust_to_ocaml(attr = "deriving (eq, ord, show)")]
#[strum(serialize_all = "snake_case")]
#[repr(u8)]
pub enum FeatureName {
    UnionIntersectionTypeHints,
    ExpressionTrees,
    Readonly,
    ModuleReferences,
    ContextAliasDeclaration,
    ContextAliasDeclarationShort,
    TypeConstMultipleBounds,
    TypeConstSuperBound,
    ClassConstDefault,
    /// No-op: the upcast expression was removed. Kept as a recognized
    /// name so configs that still list "upcast_expression" (e.g.
    /// www/.hhconfig and www/.hhvmconfig.hdf) keep parsing. Remove once
    /// www's config drops it.
    UpcastExpression,
    RequireConstraint,
    NewtypeSuperBounds,
    CaseTypes,
    CaseTypeWhereClauses,
    RecursiveCaseTypes,
    ModuleLevelTraits,
    ModuleLevelTraitsExtensions,
    PipeAwait,
    MatchStatements,
    StrictSwitch,
    ClassType,
    FunctionReferences,
    FunctionTypeOptionalParams,
    AwaitInSplice,
    OpenTuples,
    TypeSplat,
    ExpressionTreeNestedBindings,
    LikeTypeHints,
    ShapeAndTupleDestructuring,
    ExpressionTreeShapeCreation,
    NoDisjointUnion,
    SimpliHack,
    PolymorphicFunctionHints,
    PolymorphicLambda,
    ExpressionTreeCoalesceOperator,
    ExpressionTreeNullsafeObjGet,
    /// "named_parameters": can use named parameters in function declarations
    /// `function f(int $x, named int $y);
    NamedParameters,
    /// "xhp_type_constants": allows type constants in XHP attribute declarations
    /// `attribute MyClass::TMyType attr;`
    XhpTypeConstants,
    CapturePipeVariables,
    AllowExtendedAwaitSyntax,
    AllowConditionalAwaitSyntax,
    ExpressionTreeHackArrays,
    ExpressionTreeSubscript,
    ShapeFieldPunning,
    RepresentableAs,
    ClassAliasesEverywhere,
    TestFeature,
    WithRefinementAlias,
    ShapeSplatConcrete,
    ShapeSplatTypeParameters,
    ShapeSplatExpression,
    /// "named_parameters_meth_caller": allows [meth_caller] to reference methods
    /// with named parameters. Requires HHVM support for forwarding named arguments.
    NamedParametersMethCaller,
    ObjectType,
}
impl TrivialDrop for FeatureName {}
arena_deserializer::impl_deserialize_in_arena!(FeatureName);
