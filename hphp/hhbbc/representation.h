/*
   +----------------------------------------------------------------------+
   | HipHop for PHP                                                       |
   +----------------------------------------------------------------------+
   | Copyright (c) 2010-present Facebook, Inc. (http://www.facebook.com)  |
   +----------------------------------------------------------------------+
   | This source file is subject to version 3.01 of the PHP license,      |
   | that is bundled with this package in the file LICENSE, and is        |
   | available through the world-wide-web at the following url:           |
   | http://www.php.net/license/3_01.txt                                  |
   | If you did not receive a copy of the PHP license and are unable to   |
   | obtain it through the world-wide-web, please send a note to          |
   | license@php.net so we can mail you a copy immediately.               |
   +----------------------------------------------------------------------+
*/
#pragma once

#include <list>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <variant>

#include "hphp/util/atomic-vector.h"
#include "hphp/util/compact-vector.h"
#include "hphp/util/copy-ptr.h"
#include "hphp/util/sha1.h"

#include "hphp/runtime/base/user-attributes.h"
#include "hphp/runtime/vm/coeffects.h"
#include "hphp/runtime/vm/constant.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/preclass.h"
#include "hphp/runtime/vm/type-alias.h"
#include "hphp/runtime/vm/type-constraint.h"

#include "hphp/hhbbc/bc.h"
#include "hphp/hhbbc/misc.h"
#include "hphp/hhbbc/options-util.h"
#include "hphp/hhbbc/src-loc.h"

namespace HPHP {
namespace HHBBC {

//////////////////////////////////////////////////////////////////////

struct IIndex;
struct ClassInfo2;

namespace php {

//////////////////////////////////////////////////////////////////////

struct ExnNode;
struct Func;
struct Unit;
struct WideFunc;

//////////////////////////////////////////////////////////////////////

struct SrcInfo {
  LineRange loc;
  LSString docComment;

  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * A basic block in our factored control flow graph.
 *
 * Blocks terminate on control flow, except exceptional control flow.
 * We keep a set of "throw exits" representing all possible early
 * exits due to exceptional control flow.
 */
struct Block {
  /*
   * Instructions in the block.  Never empty guarantee.
   */
  BytecodeVec hhbcs;

  /*
   * The id of this block's ExnNode, or NoExnNodeId if there is none.
   */
  ExnNodeId exnNodeId{NoExnNodeId};

  /*
   * Edges coming out of blocks are repesented in three ways:
   *
   *  - fallthrough edges (the end of the block unconditionally jumps
   *    to the named block).
   *
   *  - throwExit (the edges traversed for exceptions from this block)
   *
   *  - Taken edges (these are encoded in the last instruction in hhbcs).
   *
   * For the idea behind the factored exit edge thing, see "Efficient
   * and Precise Modeling of Exceptions for the Analysis of Java
   * Programs" (http://dl.acm.org/citation.cfm?id=316171).
   */
  BlockId fallthrough{NoBlockId};
  BlockId throwExit{NoBlockId};

  union {
    uint8_t initializer{0};
    struct {
      bool catchEntry: 1;
      bool multiPred: 1;
      bool multiSucc: 1;
      bool dead: 1;
    };
  };

  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * Exception regions.
 *
 * Each block in the program body can have a pointer to a node in the
 * exception handler tree.  This means they are in all the "exception
 * regions" for each node in the tree down to that node.  This
 * information is used to construct exception handling regions at emit
 * time.
 *
 * The catch region is described in bytecode.specification. Note though
 * that although it's not specified there, in addition to an entry offset,
 * these regions optionally list some information about iterators if the
 * reason the region is there is to free iterator variables.
 *
 * Exceptional control flow is also represented more explicitly with
 * factored exit edges (see php::Block).  This tree structure just
 * exists to get the EHEnts right.
 */

struct CatchRegion {
  BlockId catchEntry;
  Id iterId;
  template <typename SerDe> void serde(SerDe&);
};

struct ExnNode {
  ExnNodeId idx;
  uint32_t depth;
  CompactVector<ExnNodeId> children;
  ExnNodeId parent;
  CatchRegion region;
  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * Metadata about a parameter to a php function.
 */
struct Param {
  /*
   * Default value for this parameter, or KindOfUninit if it has no
   * default value.
   */
  TypedValue defaultValue;

  /*
   * Pointer to the block we'll enter for default-value initialization
   * of this parameter, or nullptr if this parameter had no default
   * value initializer.
   */
  BlockId dvEntryPoint;

  /*
   * User-visible version of the type constraint as a string.
   * Propagated for reflection.
   */
  LSString userTypeConstraint;

  /*
   * Information about the parameter's typehint and upperbounds, if any.
   *
   * NOTE: this is represented in the repo as a string type name and
   * some TypeConstraint::Flags.
   */
  TypeIntersectionConstraint typeConstraints;

  /*
   * Each parameter of a func can have arbitrary user attributes.
   */
  UserAttributeMap userAttributes;

  /*
   * Evalable php code that will give the default argument.  This is
   * redundant with the dv initializer, but gets propagated through
   * for reflection.
   */
  LSString phpCode;

  /*
   * Whether this parameter is passed as inout.
   */
  bool inout: 1;

  /*
   * Whether this inout parameter is out-only.
   */
  bool outOnly: 1;

  /*
   * Whether this parameter is passed as readonly.
   */
  bool readonly: 1;

  /*
   * Whether this parameter is a variadic capture.
   */
  bool isVariadic: 1;

  /*
   * Whether this parameter is optional in an abstract method
   */
  bool isOptional: 1;

  /*
   * Whether this parameter is named.
   */
  bool isNamed: 1;

  template <typename SerDe> void serde(SerDe&);
};

/*
 * Metadata about a local variable in a function.  Name may be
 * nullptr, for unnamed locals.
 */
struct Local {
  LSString  name;
  uint32_t id         : 31;
  uint32_t killed     : 1;
  uint32_t nameId     : 31;
  uint32_t unusedName : 1;

  template <typename SerDe> void serde(SerDe&);
};

using BlockVec = CompactVector<copy_ptr<Block>>;

using CompressedBytecode = CompactVector<char>;
using CompressedBytecodePtr = copy_ptr<CompactVector<char>>;

/*
 * Separate out the fields that need special attention when copying,
 * so that Func can just have default copy/move semantics.
 */
struct FuncBase {
  FuncBase() = default;
  FuncBase(const FuncBase&);
  FuncBase(FuncBase&&) = delete;
  FuncBase& operator=(const FuncBase&) = delete;

  /*
   * Catch regions form a tree structure.  The tree is hanging
   * off the func here, with children ids.  Each block that is
   * within a catch region has the index into this array of the
   * inner-most ExnNode protecting it.
   *
   * Note that this is updated during the concurrent analyze pass.
   */
  CompactVector<ExnNode> exnNodes;

  /*
   * Does this function have a native (C++) implementation?
   */
  bool isNative;

  /*
   * All owning pointers to blocks are in this vector, which has the
   * blocks in an unspecified order.  Blocks use BlockIds to represent
   * control flow arcs. The id of a block is its index in this vector.
   *
   * Use WideFunc to access this data.
   */
  CompressedBytecodePtr rawBlocks;
};

/*
 * Representation of a function or class method.
 */
struct Func : FuncBase {
  /*
  * An index, so we can lookup auxiliary structures efficiently. This
  * field is not serialized and its meaning is context dependent.
  */
  uint32_t idx{std::numeric_limits<uint32_t>::max()};

  /*
   * If this function is a method, it's index in the owning Class'
   * methods table (2^32-1 otherwise so that misuse will tend to cause
   * crashes).
   */
  uint32_t clsIdx{std::numeric_limits<uint32_t>::max()};

  /*
   * Basic information about the function.
   */
  LSString name;
  SrcInfo srcInfo;

  /*
   * If hhbbc flattens a trait, we keep the original filename of the file
   * that defined the trait in originalUnit to get to the srcLocs. This
   * ensures that backtraces and whatnot work correctly. Otherwise this is
   * nullptr. This field lives above `attrs` for alignment reasons.
   */
  LSString originalUnit{};

  Attr attrs;

  /*
   * Parameters and locals.
   *
   * There are at least as many locals as parameters (parameters are also
   * locals - the names of parameters are stored in the locals vector.)
   */
  CompactVector<Param> params;
  CompactVector<Local> locals;

  /*
   * Which unit defined this function.  If it is a method, the cls
   * field will be set to the class that contains it.
   */
  LSString unit;
  // The strict package of the unit that defined this function, kept when the
  // function is copied into another unit.
  LSString strictPackage{};
  Class* cls;

  /*
   * Entry point blocks for default value initializers.
   *
   * Note that in PHP you can declare functions where some of the
   * earlier parameters have default values, and later ones don't.  In
   * this case we'll have NoBlockIds after the first valid entry here.
   */
  CompactVector<BlockId> dvEntries;

  /*
   * The number of (nested) iterators used within this function.
   */
  IterId numIters;

  /*
   * Entry point to the function when the number of passed args is
   * equal to the number of parameters.
   */
  BlockId mainEntry;

  /*
   * User-visible return type specification as a string.  This is only
   * passed through to expose it to reflection.
   */
  LSString returnUserType;

  /*
   * The reference of the trait where the method was originally
   * defined.  This is used to detected if a method is imported
   * multiple times via different use-chains as the pair (name,
   * originalClass) uniquely identifies a method. If nullptr, the
   * "original" class is just the function's class.
   */
  LSString originalClass{};

  /*
   * The module where the method was initially defined, irrespective
   * of trait inlining.  If the requiresFromOriginalModule flag is set
   * then this field is exported to HHVM to implement the
   * Module Level Trait semantics.
   */
  LSString originalModuleName{};

  /*
   * This is the generated function for a closure body.  I.e. this
   * function contains the code that should run when the closure is
   * invoked.
   */
  bool isClosureBody : 1;

  /*
   * This is an async function.
   */
  bool isAsync : 1;

  /*
   * This is a generator.
   */
  bool isGenerator : 1;

  /*
   * This generator yields key value pairs.
   */
  bool isPairGenerator : 1;

  bool isMemoizeWrapper : 1;
  bool isMemoizeWrapperLSB : 1;

  bool isMemoizeImpl : 1;

  /*
   * This is a reified function.
   */
  bool isReified : 1;

  bool noContextSensitiveAnalysis: 1;

  bool hasInOutArgs : 1;

  bool sampleDynamicCalls : 1;

  bool hasCreateCl : 1; // Function has CreateCl opcode

  bool isReadonlyReturn : 1;

  bool isReadonlyThis : 1;

  /*
   * Method was originally declared in a trait with Module Level Trait semantics
   * (e.g. the <<__ModuleLevelTrait>> attribute was specified on the original trait).
   */
  bool fromModuleLevelTrait : 1;
  bool requiresFromOriginalModule : 1;

  bool hasNamedParams : 1;

  /*
   * Return type specified in the source code (ex. "function foo(): Bar").
   * HHVM checks if the a function's return value matches it's return type
   * constraint via the VerifyRetType* instructions. This field also includes
   * any upperbounds computed for the return type.
   */
  TypeIntersectionConstraint retTypeConstraints;

  /*
   * Contains the names of type params defined for this method or function
   */
  CompactVector<PackedStringPtr> typeParamNames;

  /*
   * Static coeffects in bit encoding
   */
  RuntimeCoeffects requiredCoeffects{RuntimeCoeffects::none()};
  RuntimeCoeffects coeffectEscapes{RuntimeCoeffects::none()};

  /*
   * Lists of all static coeffect names and coeffect rules
   */
  CompactVector<PackedStringPtr> staticCoeffects;
  CompactVector<CoeffectRule> coeffectRules;

  /*
   * User attribute list.
   */
  UserAttributeMap userAttributes;

  template <typename SerDe> void serde(SerDe&, Class* c = nullptr);
};

/*
 * Bytecode for a function (global function or class method). While
 * using extern-worker, this is stored separately and not within
 * php::Func.
 */
struct FuncBytecode {
  FuncBytecode() = default;
  FuncBytecode(SString name, CompressedBytecodePtr bc)
    : name{name}, bc{std::move(bc)} {}

  LSString name;
  CompressedBytecodePtr bc;

  /*
   * Bytecode is stored using copy_ptr, which allows multiple
   * functions to share the same bytecode if they're the same. This
   * gets lost if we serde the function, which can lead to increased
   * memory pressure.
   *
   * If s_reuser is non-nullptr during deserializing, it will be used
   * to try to find similar bytecode and reuse it, restoring the
   * sharing of copy_ptr (and maybe more).
   */
  using Reuser = folly_concurrent_hash_map_simd<SHA1, CompressedBytecodePtr>;
  static Reuser* s_reuser;

  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * A class property.
 *
 * Both static and instance properties use this structure.
 */
struct Prop {
  LSString name;
  Attr attrs;
  UserAttributeMap userAttributes;
  LSString docComment;

  LSString userType;
  TypeIntersectionConstraint typeConstraints;

  /*
   * The default value of the property, for properties with scalar
   * initializers.  May be KindOfUninit in some cases where the
   * property should not have an initial value (i.e. not even null).
   */
  TypedValue val;

  template <typename SerDe> void serde(SerDe&);
};

/*
 * A class constant.
 */
struct Const {
  LSString name;

  // The class that defined this constant.
  LSString cls;

  /*
   * The value will be KindOfUninit if the class constant is defined
   * using an 86cinit method.
   *
   */
  Optional<TypedValue> val;

  std::vector<PackedStringPtr> coeffects;

  SArray resolvedTypeStructure;

  ConstModifierFlags::Kind kind;

  using Invariance = PreClass::Const::Invariance;
  Invariance invariance : 2;
  bool isAbstract   : 1;
  bool isFromTrait  : 1;
  /*
   * Whether resolvedTypeStructure incorporates context sensitive
   * types. If true, the resolvedTypeStructure cannot be safely used
   * by classes other than the one which defined it.
   */
  bool contextInsensitive : 1;
  /*
   * Whether resolvedTypeStructure was determined in the current
   * worker.
   */
  bool resolvedLocally : 1 = false;

  template <typename SerDe> void serde(SerDe&);
};

/*
 * Similar to FuncBase - separate the fields that need special
 * attention when copying.
 */
struct ClassBase {
  ClassBase() = default;
  ClassBase(const ClassBase&);
  ClassBase(ClassBase&&) = delete;
  ClassBase& operator=(const ClassBase&) = delete;

  /*
   * Methods on the class. If there's an 86cinit, it must be last.
   */
  CompactVector<std::unique_ptr<php::Func>> methods;

  /*
   * Closures declared by this class.
   */
  CompactVector<std::unique_ptr<php::Class>> closures;
};

/*
 * Representation of a php class declaration.
 */
struct Class : ClassBase {
  /*
   * Basic information about the class.
   */
  LSString name;
  SrcInfo srcInfo;
  Attr attrs;

  /*
   * Pointer to the Class' associated ClassInfo2 (if any). Must be set
   * manually.
   */
  ClassInfo2* cinfo{nullptr};

  /*
   * Which unit defined this class.
   */
  LSString unit;

  /*
   * Which module this class was defined in.
   */
  LSString moduleName;

  /*
   * Name of the parent class.
   */
  LSString parentName;

  /*
   * If this class represents a closure, this points to the name of
   * the class that lexically contains the closure, if there was one.
   * If this class doesn't represent a closure, this will be nullptr.
   *
   * The significance of this is that closures created lexically
   * inside of a class run as if they were part of that class context
   * (with regard to access checks, etc).
   */
  LSString closureContextCls;

  /*
   * If this class represents a closure defined in a top level
   * function (not a method), this points to the name of that
   * function. Nullptr otherwise. (For closures defined within
   * classes, use closureContextCls).
   */
  LSString closureDeclFunc;

  /*
   * Names of inherited interfaces.
   */
  CompactVector<PackedStringPtr> interfaceNames;

  /*
   * Names of included enums.
   */
  CompactVector<PackedStringPtr> includedEnumNames;

  /*
   * Names of used traits, number of declared (i.e., non-trait, non-inherited)
   * methods, trait alias/precedence rules (if any).
   *
   * This is using the exact structures from the runtime PreClass.  In
   * WholeProgram mode, we won't see these because traits will already be
   * flattened.
   */
  CompactVector<PackedStringPtr> usedTraitNames;
  CompactVector<PreClass::ClassRequirement> requirements;

  /*
   * Properties defined on this class.
   */
  CompactVector<Prop> properties;

  /*
   * Constants defined on this class.
   */
  std::deque<Const> constants;

  /*
   * User attributes for this class declaration.
   */
  UserAttributeMap userAttributes;

  /*
   * The underlying base type, if this is an enum
   */
  TypeConstraint enumBaseTy;

  /*
   * Contains the names of type params defined for this class
   */
  CompactVector<PackedStringPtr> typeParamNames;

  /*
   * This is a reified class.
   */
  bool hasReifiedGenerics : 1;

  /*
   * This class has at least one const instance property.
   */
  bool hasConstProp : 1;

  /*
   * Dynamic construction of this class can yield at most a warning and is
   * sampled at a user defined rate.
   */
  bool sampleDynamicConstruct : 1;

  template <typename SerDe> void serde(SerDe&);
};

struct ClassBytecode {
  ClassBytecode() = default;
  explicit ClassBytecode(SString cls) : cls{cls} {}
  SString cls;
  // This stores both the class' bytecode and the bytecode for any
  // closures declared in the class. The bytecode for the methods is
  // provided first, and the remaining bytecode is for each closure's
  // __invoke method (in closure vec order).
  CompactVector<FuncBytecode> methodBCs;
  template <typename SerDe> void serde(SerDe&);
};

struct Constant {
  LSString name;
  TypedValue val;
  Attr attrs;

  template <typename SerDe> void serde(SerDe&);
};

struct Module {
  LSString name;
  SrcInfo srcInfo;
  Attr attrs;
  UserAttributeMap userAttributes;

  template <typename SerDe> void serde(SerDe&);
};

struct TypeAlias {
  SrcInfo srcInfo;
  LSString name;
  Attr attrs;
  TypeConstraint value;
  AliasKind kind;
  UserAttributeMap userAttrs;
  SArray typeStructure{nullptr};
  SArray resolvedTypeStructure{nullptr};
  /*
   * Whether resolvedTypeStructure was determined in the current
   * worker.
   */
  bool resolvedLocally{false};

  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * Information regarding a runtime/parse error in a unit
 */
struct FatalInfo {
  // If fatalLoc is missing, this represents a verifier failure
  Optional<Location::Range> fatalLoc;
  FatalOp fatalOp;
  std::string fatalMsg;

  template <typename SerDe> void serde(SerDe& sd);
};

/*
 * Representation of a php file (normal compilation unit).
 */
struct Unit {
  LSString filename{nullptr};
  std::unique_ptr<FatalInfo> fatalInfo{nullptr};
  CompactVector<SString> funcs;
  CompactVector<SString> classes;
  CompactVector<std::unique_ptr<TypeAlias>> typeAliases;
  CompactVector<std::unique_ptr<Constant>> constants;
  CompactVector<std::unique_ptr<Module>> modules;
  CompactVector<SrcLoc> srcLocs;
  UserAttributeMap metaData;
  UserAttributeMap fileAttributes;
  LSString moduleName{nullptr};
  LSString strictPackage{nullptr};
  LSString extName{nullptr};
  PackageInfo packageInfo;
  bool raiseStrictPackageDynamicClassLoadError{false};
  bool softDeployed{false};

  template <typename SerDe> void serde(SerDe& sd);
};

/*
 * A php Program is a set of compilation units.
 */
struct Program {
  std::vector<std::unique_ptr<Func>> funcs;
  std::vector<std::unique_ptr<Class>> classes;
  std::vector<std::unique_ptr<Unit>> units;
};

//////////////////////////////////////////////////////////////////////

std::string show(const Func&);
std::string show(const Func&, const Block&);
std::string show(const Func&, const Bytecode& bc);
std::string show(const Class&);
std::string show(const Unit&,
                 const std::vector<const Class*>&,
                 const std::vector<const Func*>&);
std::string show(const Unit&, const IIndex&);
std::string show(const Unit&, const Program&);
std::string show(const Program&, const IIndex&);
std::string local_string(const Func&, LocalId);

//////////////////////////////////////////////////////////////////////

bool check(const Func&);
bool check(const Class&, bool checkMeths = true);
bool check(const Unit&, const IIndex&);
bool check(const Program&);

//////////////////////////////////////////////////////////////////////

}

//////////////////////////////////////////////////////////////////////

struct FuncClsUnit {
  FuncClsUnit() : tagged{Tag::Func, nullptr} {}
  /* implicit */ FuncClsUnit(const php::Func* f) : tagged{Tag::Func, f} {}
  /* implicit */ FuncClsUnit(const php::Class* c) : tagged{Tag::Class, c} {}
  /* implicit */ FuncClsUnit(const php::Unit* u) : tagged{Tag::Unit, u} {}
  /* implicit */ FuncClsUnit(std::nullptr_t) : tagged{Tag::Func, nullptr} {}

  operator bool() const { return (bool)tagged.ptr(); }

  const php::Func* func() const {
    return tagged.tag() == Tag::Func
      ? (const php::Func*)tagged.ptr()
      : nullptr;
  }
  const php::Class* cls() const {
    return tagged.tag() == Tag::Class
      ? (const php::Class*)tagged.ptr()
      : nullptr;
  }
  const php::Unit* unit() const {
    return tagged.tag() == Tag::Unit
      ? (const php::Unit*)tagged.ptr()
      : nullptr;
  }

  php::Func* func() {
    return tagged.tag() == Tag::Func
      ? (php::Func*)tagged.ptr()
      : nullptr;
  }
  php::Class* cls() {
    return tagged.tag() == Tag::Class
      ? (php::Class*)tagged.ptr()
      : nullptr;
  }
  php::Unit* unit() {
    return tagged.tag() == Tag::Unit
      ? (php::Unit*)tagged.ptr()
      : nullptr;
  }

  size_t hash() const { return pointer_hash<const void>{}(tagged.ptr()); }

  bool operator==(FuncClsUnit o) const {
    // The same pointer will never have different tags, so this is
    // sufficient.
    return tagged.ptr() == o.tagged.ptr();
  }
  bool operator!=(FuncClsUnit o) const { return !(*this == o); }

  // Less than operator, but guaranteed to be stable across different
  // machines.
  bool stableLT(FuncClsUnit o) const {
    if (*this == o) return false;
    auto const t1 = tagged.tag();
    auto const t2 = o.tagged.tag();
    if (t1 != t2) return t1 < t2;
    switch (t1) {
      case Tag::Func: {
        auto const f1 = (const php::Func*)tagged.ptr();
        auto const f2 = (const php::Func*)o.tagged.ptr();
        if (!f1) return false;
        if (!f2) return true;
        return string_data_lt_func{}(f1->name, f2->name);
      }
      case Tag::Class: {
        auto const c1 = (const php::Class*)tagged.ptr();
        auto const c2 = (const php::Class*)o.tagged.ptr();
        if (!c1) return false;
        if (!c2) return true;
        return string_data_lt_type{}(c1->name, c2->name);
      }
      case Tag::Unit: {
        auto const u1 = (const php::Unit*)tagged.ptr();
        auto const u2 = (const php::Unit*)o.tagged.ptr();
        if (!u1) return false;
        if (!u2) return true;
        return string_data_lt{}(u1->filename, u2->filename);
      }
    }
  }

  int traceBump() const {
    if constexpr (!Trace::enabled) return 0;
    if (auto const c = cls()) {
      return trace_bump_for(c, nullptr);
    } else if (auto const f = func()) {
      return trace_bump_for(nullptr, f);
    } else if (auto const u = unit()) {
      return trace_bump_for(nullptr, nullptr, u);
    } else {
      return 0;
    }
  }

private:
  enum class Tag : uint8_t {
    Func,
    Class,
    Unit
  };
  CompactTaggedPtr<const void, Tag> tagged;
};

struct FuncClsUnitHasher {
  size_t operator()(FuncClsUnit f) const { return f.hash(); }
};

std::string show(FuncClsUnit);

}

//////////////////////////////////////////////////////////////////////

}
