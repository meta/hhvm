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
#include "hphp/hhbbc/index.h"
#include "hphp/hhbbc/index/internal.h"

#include "hphp/hhbbc/class-util.h"
#include "hphp/hhbbc/interp.h"
#include "hphp/hhbbc/parallel.h"
#include "hphp/hhbbc/unit-util.h"

#include "hphp/util/sparse-bitset.h"

namespace HPHP::HHBBC {

TRACE_SET_MOD(hhbbc_index)

//////////////////////////////////////////////////////////////////////

namespace {

const StaticString s_Traversable("HH\\Traversable");

//////////////////////////////////////////////////////////////////////

Trace::Bump bump_for_class(const Index::IndexData& index, SString c) {
  if constexpr (Trace::enabled) {
    return Trace::Bump{
      Trace::hhbbc_index,
      trace_bump_for(c, nullptr, folly::get_default(index.classToUnit, c))
    };
  } else {
    return Trace::Bump{Trace::hhbbc_index, 0};
  }
}

Trace::Bump bump_for_func(const Index::IndexData& index, SString f) {
  if constexpr (Trace::enabled) {
    return Trace::Bump{
      Trace::hhbbc_index,
      trace_bump_for(nullptr, f, folly::get_default(index.funcToUnit, f))
    };
  } else {
    return Trace::Bump{Trace::hhbbc_index, 0};
  }
}

Trace::Bump bump_for_unit(const Index::IndexData&, SString u) {
  if constexpr (Trace::enabled) {
    return Trace::Bump{Trace::hhbbc_index, trace_bump_for(nullptr, nullptr, u)};
  } else {
    return Trace::Bump{Trace::hhbbc_index, 0};
  }
}

Trace::Bump bump_for_constant(const Index::IndexData& index, SString cns) {
  if constexpr (Trace::enabled) {
    return Trace::Bump{
      Trace::hhbbc_index,
      [&] {
        if (auto const p = folly::get_ptr(index.constantToUnit, cns)) {
          return trace_bump_for(nullptr, nullptr, p->first);
        }
        return 0;
      }()
    };
  } else {
    return Trace::Bump{Trace::hhbbc_index, 0};
  }
}

}

//////////////////////////////////////////////////////////////////////

FuncClsUnit AnalysisWorklist::next() {
  if (list.empty()) return FuncClsUnit{};
  auto n = list.front();
  in.erase(n);
  list.pop_front();
  return n;
}

FuncClsUnit AnalysisWorklist::peek() const {
  if (list.empty()) return FuncClsUnit{};
  return list.front();
}

void AnalysisWorklist::schedule(FuncClsUnit fc) {
  assertx(IMPLIES(fc.cls(), !is_closure(*fc.cls())));
  if (!in.emplace(fc).second) return;
  ITRACE(2, "scheduling {} onto worklist\n", show(fc));
  list.emplace_back(fc);
}

void AnalysisWorklist::sort() {
  std::sort(
    begin(list), end(list),
    [] (FuncClsUnit f1, FuncClsUnit f2) { return f1.stableLT(f2); }
  );
}

//////////////////////////////////////////////////////////////////////

AnalysisDeps::Type AnalysisDeps::add(Class c, Type t) {
  return merge(classes[c.name], t | Type::Meta);
}

bool AnalysisDeps::add(ConstIndex cns, bool inTypeCns) {
  // Dependency on class constant implies a dependency on the class as
  // well.
  add(Class { cns.cls }, Type::Meta);
  return inTypeCns
    ? typeCnsClsConstants.emplace(cns).second
    : clsConstants.emplace(cns).second;
}

bool AnalysisDeps::add(Constant cns) {
  // Dependency on top-level constant implies a dependency on the
  // 86cinit initialized as well (which may not even exist).
  add(Func { HPHP::Constant::funcNameFromName(cns.name) }, Type::RetType);
  return constants.emplace(cns.name).second;
}

bool AnalysisDeps::add(AnyClassConstant any, bool inTypeCns) {
  // Dependency on class constant implies a dependency on the class as
  // well.
  add(Class { any.name }, Type::Meta);
  return inTypeCns
    ? typeCnsAnyClsConstants.emplace(any.name).second
    : anyClsConstants.emplace(any.name).second;
}

bool AnalysisDeps::add(Property p) {
  // Dependency on a property implies a dependency on the class as
  // well.
  add(Class { p.cls }, Type::Meta);
  return properties.emplace(std::move(p)).second;
}

bool AnalysisDeps::add(AnyProperty p) {
  // Dependency on a class' properties implies a dependency on the
  // class as well.
  add(Class { p.cls }, Type::Meta);
  return anyProperties.emplace(p.cls).second;
}

AnalysisDeps::Type AnalysisDeps::add(const php::Func& f, Type t) {
  return f.cls
    ? add(MethRef { f }, t)
    : add(Func { f.name }, t);
}

AnalysisDeps::Type AnalysisDeps::add(MethRef m, Type t) {
  add(Class { m.cls }, Type::Meta);
  return merge(methods[m], t | Type::Meta);
}

AnalysisDeps::Type AnalysisDeps::add(Func f, Type t) {
  return merge(funcs[f.name], t | Type::Meta);
}

AnalysisDeps::Type AnalysisDeps::merge(Type& o, Type n) {
  auto const added = n - o;
  o |= n;
  return added;
}

bool AnalysisDeps::empty() const {
  return
    funcs.empty() &&
    methods.empty() &&
    classes.empty() &&
    clsConstants.empty() &&
    constants.empty() &&
    anyClsConstants.empty() &&
    typeCnsClsConstants.empty() &&
    typeCnsAnyClsConstants.empty() &&
    properties.empty() &&
    anyProperties.empty();
}

AnalysisDeps& AnalysisDeps::operator|=(const AnalysisDeps& o) {
  clsConstants.insert(begin(o.clsConstants), end(o.clsConstants));
  constants.insert(begin(o.constants), end(o.constants));
  anyClsConstants.insert(begin(o.anyClsConstants), end(o.anyClsConstants));
  typeCnsClsConstants.insert(
    begin(o.typeCnsClsConstants),
    end(o.typeCnsClsConstants)
  );
  typeCnsAnyClsConstants.insert(
    begin(o.typeCnsAnyClsConstants),
    end(o.typeCnsAnyClsConstants)
  );
  properties.insert(
    begin(o.properties),
    end(o.properties)
  );
  anyProperties.insert(
    begin(o.anyProperties),
    end(o.anyProperties)
  );
  for (auto const [name, t] : o.funcs) funcs[name] |= t;
  for (auto const [name, t] : o.classes) classes[name] |= t;
  for (auto const [meth, t] : o.methods) methods[meth] |= t;
  return *this;
}

void AnalysisDeps::clean() {
  // Remove anything from class dependencies which is redundant due to
  // a more detailed dependency.
  auto const maybeRemove = [&] (SString cls) {
    auto const t = folly::get_ptr(classes, cls);
    if (t && ((*t & kValidForChanges) == Type::None)) {
      classes.erase(cls);
    }
  };
  for (auto const& cns : clsConstants)   maybeRemove(cns.cls);
  for (auto const cls : anyClsConstants) maybeRemove(cls);
  for (auto const& prop : properties)    maybeRemove(prop.cls);
  for (auto const cls : anyProperties)   maybeRemove(cls);
}

std::string show(AnalysisDeps::Type t) {
  using T = AnalysisDeps::Type;
  std::string out;
  auto const add = [&] (const char* s) {
    out += fmt::format("{}{}", out.empty() ? "" : ",", s);
  };
  if (t & T::Meta)          add("meta");
  if (t & T::RetType)       add("return type");
  if (t & T::ScalarRetType) add("scalar return type");
  if (t & T::RetParam)      add("returned param");
  if (t & T::UnusedParams)  add("unused params");
  if (t & T::Bytecode)      add("bytecode");
  if (t & T::UseVars)       add("use-vars");
  if (t & T::ClassInitMightRaise) add("class-init-might-raise");
  if (t & T::PropInitVals)  add("prop-init-vals");
  return out;
}

std::string show(const AnalysisDeps& d) {
  using namespace folly::gen;
  auto const toCpp = [] (SString n) { return n->toCppString(); };

  std::string out;
  if (!d.classes.empty()) {
    out += fmt::format("  classes: {}\n",
      from(d.classes)
        | map([&] (auto const& p) {
            return fmt::format("{} -> [{}]", toCpp(p.first), show(p.second));
          })
        | unsplit<std::string>(", "));
  }
  if (!d.funcs.empty()) {
    out += fmt::format("  funcs: {}\n",
      from(d.funcs)
        | map([&] (auto const& p) {
            return fmt::format("{} -> [{}]", toCpp(p.first), show(p.second));
          })
        | unsplit<std::string>(", "));
  }
  if (!d.methods.empty()) {
    out += fmt::format("  methods: {}\n",
      from(d.methods)
        | map([] (auto const& p) {
            return fmt::format("{} -> [{}]", show(p.first), show(p.second));
          })
        | unsplit<std::string>(", "));
  }
  if (!d.constants.empty()) {
    out += fmt::format("  constants: {}\n",
      from(d.constants) | map(toCpp) | unsplit<std::string>(", "));
  }
  if (!d.clsConstants.empty()) {
    out += fmt::format("  class-constants: {}\n",
      from(d.clsConstants)
        | map([] (ConstIndex idx) { return show(idx); })
        | unsplit<std::string>(", "));
  }
  if (!d.anyClsConstants.empty()) {
    out += fmt::format("  any class-constants: {}\n",
      from(d.anyClsConstants) | map(toCpp) | unsplit<std::string>(", "));
  }
  if (!d.typeCnsClsConstants.empty()) {
    out += fmt::format("  type-cns class-constants: {}\n",
      from(d.typeCnsClsConstants)
        | map([] (ConstIndex idx) { return show(idx); })
        | unsplit<std::string>(", "));
  }
  if (!d.typeCnsAnyClsConstants.empty()) {
    out += fmt::format("  type-cns any class-constants: {}\n",
      from(d.typeCnsAnyClsConstants) | map(toCpp) | unsplit<std::string>(", "));
  }
  if (!d.properties.empty()) {
    out += fmt::format("  properties: {}\n",
      from(d.properties)
        | map([] (auto const& p) {
            return fmt::format("{}::{}", p.cls->data(), p.prop->data());
          })
        | unsplit<std::string>(", "));
  }
  if (!d.anyProperties.empty()) {
    out += fmt::format("  any properties: {}\n",
      from(d.anyProperties) | map(toCpp) | unsplit<std::string>(", "));
  }
  if (out.empty()) out = "  (none)\n";
  return out;
}

//////////////////////////////////////////////////////////////////////

void AnalysisChangeSet::changed(ConstIndex idx) {
  clsConstants.emplace(idx);
}

void AnalysisChangeSet::changed(const php::Constant& c) {
  constants.emplace(c.name);
}

void AnalysisChangeSet::changed(const php::Class& c, Type t) {
  assertx(AnalysisDeps::isValidForChanges(t));
  classes[c.name] |= t;
}

void AnalysisChangeSet::changed(const php::Func& f, Type t) {
  assertx(AnalysisDeps::isValidForChanges(t));
  if (f.cls) {
    methods[MethRef { f }] |= t;
  } else {
    funcs[f.name] |= t;
  }
}

void AnalysisChangeSet::changed(const php::Class& c, const php::Prop& p) {
  properties.emplace(c.name, p.name);
}

void AnalysisChangeSet::fixed(ConstIndex idx) {
  fixedClsConstants.emplace(idx);
}

void AnalysisChangeSet::fixed(const php::Class& cls) {
  allClsConstantsFixed.emplace(cls.name);
}

void AnalysisChangeSet::fixed(const php::Unit& unit) {
  unitsFixed.emplace(unit.filename);
}

void AnalysisChangeSet::typeCnsName(const php::Class& cls,
                                    Class name) {
  if (cls.name->tsame(name.name)) return;
  clsTypeCnsNames[cls.name].emplace(name.name);
}

void AnalysisChangeSet::typeCnsName(const php::Unit& unit,
                                    Class name) {
  unitTypeCnsNames[unit.filename].emplace(name.name);
}

void AnalysisChangeSet::filter(const TSStringSet& keepClasses,
                               const FSStringSet& keepFuncs,
                               const SStringSet& keepUnits,
                               const SStringSet& keepConstants) {
  folly::erase_if(
    funcs, [&] (auto const& p) { return !keepFuncs.contains(p.first); }
  );
  folly::erase_if(
    classes, [&] (auto const& p) { return !keepClasses.contains(p.first); }
  );
  folly::erase_if(
    methods, [&] (auto const& p) { return !keepClasses.contains(p.first.cls); }
  );
  folly::erase_if(
    constants, [&] (SString s) { return !keepConstants.contains(s); }
  );
  folly::erase_if(
    clsConstants, [&] (ConstIndex idx) { return !keepClasses.contains(idx.cls); }
  );
  folly::erase_if(
    fixedClsConstants,
    [&] (ConstIndex idx) {
      return !keepClasses.contains(idx.cls) || allClsConstantsFixed.contains(idx.cls);
    }
  );
  folly::erase_if(
    allClsConstantsFixed, [&] (SString s) { return !keepClasses.contains(s); }
  );
  folly::erase_if(
    unitsFixed, [&] (SString s) { return !keepUnits.contains(s); }
  );
  folly::erase_if(
    properties, [&] (const Property& p) { return !keepClasses.contains(p.cls); }
  );
  folly::erase_if(
    clsTypeCnsNames, [&] (auto const& p) { return !keepClasses.contains(p.first); }
  );
  folly::erase_if(
    unitTypeCnsNames, [&] (auto const& p) { return !keepUnits.contains(p.first); }
  );
}

//////////////////////////////////////////////////////////////////////

std::vector<SString> AnalysisInput::reportBundleNames() const {
  assertx(meta.bundleNames.size() >= reportBundles.size());
  return std::vector<SString>{
    begin(meta.bundleNames),
    begin(meta.bundleNames) + reportBundles.size()
  };
}

AnalysisInput::Tuple AnalysisInput::toInput(extern_worker::Ref<Meta> m) const {
  return std::make_tuple(
    reportBundles,
    noReportBundles,
    std::move(m)
  );
}

//////////////////////////////////////////////////////////////////////

/*
 * Intermediate bucket representation used during scheduling.
 *
 * Categorizes bundles into three mutually exclusive types based on their
 * role in the analysis job:
 *
 * - reportBundles: Bundles containing entities whose analysis results should
 *   be reported back. These are the "primary" work items for this bucket.
 *
 * - noReportBundles: Bundles containing entities that should be analyzed but
 *   whose results should NOT be reported. These are on someone else's trace -
 *   we analyze them speculatively to short-circuit dependency chains, but
 *   they'll be properly reported when scheduled as reportBundles later.
 *
 * - pureDepBundles: Bundles containing entities that should NOT be analyzed
 *   at all. These are stable dependencies (ineligible this round) that are
 *   needed only to provide information for analyzing other entities.
 *
 * - badClasses/badFuncs/badConstants: Missing/undefined entities that are
 *   referenced as dependencies. These must be passed to the job even though
 *   they don't exist so the analysis can handle them appropriately.
 */
struct AnalysisScheduler::Bucket {
  std::vector<SString> reportBundles;
  std::vector<SString> noReportBundles;
  std::vector<SString> pureDepBundles;
  std::vector<SString> badClasses;
  std::vector<SString> badFuncs;
  std::vector<SString> badConstants;
};

//////////////////////////////////////////////////////////////////////

AnalysisScheduler::AnalysisScheduler(Index& index)
  : index{index}
  , totalWorkItems{0}
  , lock{std::make_unique<std::mutex>()} {}

AnalysisScheduler::~AnalysisScheduler() = default;

AnalysisScheduler::AnalysisScheduler(AnalysisScheduler&&) = default;

Trace::Bump AnalysisScheduler::bumpFor(const DepState& state) const {
  if constexpr (Trace::enabled) {
    switch (state.kind) {
      case DepState::Kind::Func:
        return bump_for_func(*index.m_data, state.name);
      case DepState::Kind::Class:
        return bump_for_class(*index.m_data, state.name);
      case DepState::Kind::Unit:
        return bump_for_unit(*index.m_data, state.name);
    }
  } else {
    return Trace::Bump{Trace::hhbbc_index, 0};
  }
}

Trace::Bump AnalysisScheduler::bumpFor(const TraceState& state) const {
  if constexpr (Trace::enabled) {
    assertx(!state.depStates.empty());

    int bump = 0;
    auto first = true;
    auto const add = [&] (int b) {
      if (first) {
        bump = b;
        first = false;
      } else {
        bump = std::min(bump, b);
      }
    };

    for (auto const d : state.depStates) {
      if (!d->eligible) continue;

      switch (d->kind) {
        case DepState::Kind::Func:
          add(
            trace_bump_for(
              nullptr,
              d->name,
              folly::get_default(index.m_data->funcToUnit, d->name)
            )
          );
          break;
        case DepState::Kind::Class:
          add(
            trace_bump_for(
              d->name,
              nullptr,
              folly::get_default(index.m_data->classToUnit, d->name)
            )
          );
          break;
        case DepState::Kind::Unit:
          add(trace_bump_for(nullptr, nullptr, d->name));
          break;
      }
    }

    return Trace::Bump{Trace::hhbbc_index, bump};
  } else {
    return Trace::Bump{Trace::hhbbc_index, 0};
  }
}

void AnalysisScheduler::addPredeps(SString name,
                                   const SStringSet& predeps,
                                   AnalysisDeps& deps) const {
  using A = AnalysisDeps;
  auto const& i = *index.m_data;
  for (auto const d : predeps) {
    if (i.classToUnit.contains(d)) {
      FTRACE(5, "AnalysisScheduler: adding class pre-dep {} for {}\n", d, name);
      deps.add(A::Class{ d }, A::Type::Meta);
      deps.add(A::AnyClassConstant{ d }, false);
    }
    if (i.funcToUnit.contains(d)) {
      FTRACE(5, "AnalysisScheduler: adding func pre-dep {} for {}\n", d, name);
      deps.add(A::Func{ d }, A::Type::Meta | A::Type::RetType);
    }
    if (i.typeAliasToUnit.contains(d)) {
      FTRACE(5, "AnalysisScheduler: adding type-alias pre-dep {} for {}\n", d, name);
      deps.add(A::Class{ d }, A::Type::Meta);
    }
    if (i.constantToUnit.contains(d)) {
      FTRACE(5, "AnalysisScheduler: adding unit pre-dep {} for {}\n", d, name);
      deps.add(A::Constant { d });
    }
  }
}

// Pre-reserve internal maps and vectors for the expected number of
// entities. Avoids repeated rehashing during bulk registration.
void AnalysisScheduler::reserveForRegistration(size_t classes,
                                               size_t funcs,
                                               size_t units) {
  auto const total = classes + funcs + units;
  classState.reserve(classes);
  funcState.reserve(funcs);
  unitState.reserve(units);
  // Bundles are fewer than entities but we don't know how many.
  // Use total as an upper bound.
  traceState.reserve(total);
  traceNames.reserve(total);
  classNames.reserve(classes);
  funcNames.reserve(funcs);
  unitNames.reserve(units);
}

// Register all classes, funcs, and units for full analysis. Split structural
// setup from parallel predependency computation for better performance.
void AnalysisScheduler::registerAllBulk(const TSStringSet& classes,
                                        const FSStringSet& funcs,
                                        const SStringSet& units) {
  auto const& i = *index.m_data;

  // Phase 1 (serial): Create all state entries, register closures,
  // create traces, and link DepStates to traces. No predep
  // computation — just structural setup.
  for (auto const cls : classes) {
    if (is_closure_name(cls)) continue;
    auto const [cState, emplaced] = classState.try_emplace(cls, cls);
    if (!emplaced) continue;
    ++totalWorkItems;
    classNames.emplace_back(cls);

    auto const bundle = i.classToBundle.at(cls);
    auto const [tState, tEmplaced] = traceState.try_emplace(bundle, bundle);
    if (tEmplaced) traceNames.emplace_back(bundle);
    tState->second.depStates.emplace_back(&cState->second.depState);

    for (auto const clo : folly::get_default(i.classToClosures, cls)) {
      always_assert(classState.try_emplace(clo, clo).second);
    }
  }

  for (auto const func : funcs) {
    auto const [fState, emplaced] = funcState.try_emplace(func, func);
    if (!emplaced) continue;
    ++totalWorkItems;
    funcNames.emplace_back(func);

    for (auto const clo : folly::get_default(i.funcToClosures, func)) {
      always_assert(classState.try_emplace(clo, clo).second);
    }

    if (auto const cns = Constant::nameFromFuncName(func)) {
      always_assert(cnsChanged.try_emplace(cns).second);
    }

    auto const bundle = i.funcToBundle.at(func);
    auto const [tState, tEmplaced] = traceState.try_emplace(bundle, bundle);
    if (tEmplaced) traceNames.emplace_back(bundle);
    tState->second.depStates.emplace_back(&fState->second.depState);
  }

  for (auto const unit : units) {
    auto const [uState, emplaced] = unitState.try_emplace(unit, unit);
    if (!emplaced) continue;
    if (index.units_with_type_aliases().contains(unit)) {
      ++totalWorkItems;
    }
    unitNames.emplace_back(unit);

    auto const bundle = i.unitToBundle.at(unit);
    auto const [tState, tEmplaced] = traceState.try_emplace(bundle, bundle);
    if (tEmplaced) traceNames.emplace_back(bundle);
    tState->second.depStates.emplace_back(&uState->second.depState);
  }

  namesSorted = false;

  // Phase 2 (parallel): Compute predeps for all entities. Each
  // entity's addPredeps only writes to its own AnalysisDeps.
  parallel::for_each(
    classNames,
    [&] (SString name) {
      auto& deps = classState.at(name).depState.deps;
      if (auto const p = folly::get_ptr(i.unitCInitPredeps,
                                        i.classToUnit.at(name))) {
        addPredeps(name, *p, deps);
      }
      for (auto const base : folly::get_default(i.classToCnsBases, name)) {
        auto const unit = i.classToUnit.at(base);
        if (auto const p = folly::get_ptr(i.unitCInitPredeps, unit)) {
          addPredeps(name, *p, deps);
        }
      }
      if (auto const p = folly::get_ptr(i.unitPredeps,
                                        i.classToUnit.at(name))) {
        addPredeps(name, *p, deps);
      }
    }
  );

  parallel::for_each(
    funcNames,
    [&] (SString name) {
      auto& deps = funcState.at(name).depState.deps;
      if (auto const p = folly::get_ptr(i.unitCInitPredeps,
                                        i.funcToUnit.at(name))) {
        addPredeps(name, *p, deps);
      }
      if (auto const p = folly::get_ptr(i.unitPredeps,
                                        i.funcToUnit.at(name))) {
        addPredeps(name, *p, deps);
      }
    }
  );

  parallel::for_each(
    unitNames,
    [&] (SString name) {
      auto& deps = unitState.at(name).depState.deps;
      if (auto const p = folly::get_ptr(i.unitCInitPredeps, name)) {
        addPredeps(name, *p, deps);
      }
      if (auto const p = folly::get_ptr(i.unitPredeps, name)) {
        addPredeps(name, *p, deps);
      }
    }
  );
}

void AnalysisScheduler::sortNames() {
  if (namesSorted) return;
  std::sort(begin(classNames), end(classNames), string_data_lt_type{});
  std::sort(begin(funcNames), end(funcNames), string_data_lt_func{});
  std::sort(begin(unitNames), end(unitNames), string_data_lt{});
  std::sort(begin(traceNames), end(traceNames), string_data_lt{});
  namesSorted = true;
}

// Called when an analysis job reports back its changes. This makes
// any dependencies affected by the change eligible to run in the next
// analysis round.
void AnalysisScheduler::recordChanges(const AnalysisOutput& output) {
  const SStringSet bundles{begin(output.bundleNames), end(output.bundleNames)};

  auto const& changed = output.meta.changed;

  // Sanity check that this bucket should actually be modifying the
  // entity.
  auto const valid = [&] (SString name, DepState::Kind kind) {
    switch (kind) {
      case DepState::Func: {
        if (output.meta.removedFuncs.contains(name)) return true;
        auto const b = folly::get_default(index.m_data->funcToBundle, name);
        return b && bundles.contains(b);
      }
      case DepState::Class: {
        if (!is_closure_name(name)) {
          auto const b = folly::get_default(index.m_data->classToBundle, name);
          return b && bundles.contains(b);
        }
        auto const ctx = folly::get_default(index.m_data->closureToClass, name);
        if (ctx) {
          auto const b = folly::get_default(index.m_data->classToBundle, ctx);
          return b && bundles.contains(b);
        }
        auto const f = folly::get_default(index.m_data->closureToFunc, name);
        always_assert(f);
        auto const b = folly::get_default(index.m_data->funcToBundle, f);
        return b && bundles.contains(b);
      }
      case DepState::Unit: {
        auto const b = folly::get_default(index.m_data->unitToBundle, name);
        return b && bundles.contains(b);
      }
    }
  };

  for (auto const [name, type] : changed.classes) {
    auto const UNUSED bump = bump_for_class(*index.m_data, name);
    FTRACE(4, "AnalysisScheduler: class {} changed ({})\n",
           name, show(type));
    auto state = folly::get_ptr(classState, name);
    always_assert_flog(
      state,
      "Trying to mark un-tracked func {} changed",
      name
    );
    always_assert_flog(
      valid(name, DepState::Class),
      "Trying to mark class {} as changed from wrong shard",
      name
    );
    assertx(AnalysisDeps::isValidForChanges(type));
    assertx(state->changed == Type::None);
    state->changed = type;
  }

  for (auto const [name, type] : changed.funcs) {
    auto const UNUSED bump = bump_for_func(*index.m_data, name);
    FTRACE(4, "AnalysisScheduler: func {} changed ({})\n", name, show(type));
    auto state = folly::get_ptr(funcState, name);
    always_assert_flog(
      state,
      "Trying to mark un-tracked func {} changed",
      name
    );
    always_assert_flog(
      valid(name, DepState::Func),
      "Trying to mark func {} as changed from wrong shard",
      name
    );
    assertx(AnalysisDeps::isValidForChanges(type));
    assertx(state->changed == Type::None);
    state->changed = type;
  }

  for (auto const [meth, type] : changed.methods) {
    auto const UNUSED bump = bump_for_class(*index.m_data, meth.cls);
    FTRACE(4, "AnalysisScheduler: method {} changed ({})\n",
           show(meth), show(type));
    auto state = folly::get_ptr(classState, meth.cls);
    always_assert_flog(
      state,
      "Trying to mark method for un-tracked class {} changed",
      meth.cls
    );
    always_assert_flog(
      valid(meth.cls, DepState::Class),
      "Trying to mark method for class {} as changed from wrong shard",
      meth.cls
    );
    assertx(AnalysisDeps::isValidForChanges(type));
    auto& t = state->methodChanges.ensure(meth.idx);
    assertx(t == Type::None);
    t = type;
  }

  for (auto const cns : changed.clsConstants) {
    auto const UNUSED bump = bump_for_class(*index.m_data, cns.cls);
    auto state = folly::get_ptr(classState, cns.cls);
    always_assert_flog(
      state,
      "Trying to mark constant for un-tracked class {} changed",
      cns.cls
    );
    always_assert_flog(
      valid(cns.cls, DepState::Class),
      "Trying to mark constant for class {} as changed from wrong shard",
      cns.cls
    );

    if (state->allCnsFixed) continue;
    if (cns.idx < state->cnsFixed.size() && state->cnsFixed[cns.idx]) continue;
    FTRACE(4, "AnalysisScheduler: class constant {} changed\n", show(cns));
    if (cns.idx >= state->cnsChanges.size()) {
      state->cnsChanges.resize(cns.idx+1);
    }
    assertx(!state->cnsChanges[cns.idx]);
    state->cnsChanges[cns.idx] = true;
  }

  for (auto const cns : changed.fixedClsConstants) {
    auto const UNUSED bump = bump_for_class(*index.m_data, cns.cls);
    auto state = folly::get_ptr(classState, cns.cls);
    always_assert_flog(
      state,
      "Trying to mark constant for un-tracked class {} as fixed",
      cns.cls
    );
    always_assert_flog(
      valid(cns.cls, DepState::Class),
      "Trying to mark constant for class {} as fixed from wrong shard",
      cns.cls
    );

    if (state->allCnsFixed) continue;
    if (cns.idx >= state->cnsFixed.size()) {
      state->cnsFixed.resize(cns.idx+1);
    }
    if (!state->cnsFixed[cns.idx]) {
      FTRACE(4, "AnalysisScheduler: class constant {} now fixed\n", show(cns));
      state->cnsFixed[cns.idx] = true;
    }
  }

  for (auto const cls : changed.allClsConstantsFixed) {
    auto const UNUSED bump = bump_for_class(*index.m_data, cls);
    auto state = folly::get_ptr(classState, cls);
    always_assert_flog(
      state,
      "Trying to mark all constants for un-tracked class {} as fixed",
      cls
    );
    always_assert_flog(
      valid(cls, DepState::Class),
      "Trying to mark all constants for class {} as fixed from wrong shard",
      cls
    );
    if (!state->allCnsFixed) {
      FTRACE(
        4, "AnalysisScheduler: all class constants for {} now fixed\n",
        cls
      );
      state->allCnsFixed = true;
      state->cnsFixed.clear();
    }
  }

  for (auto const name : changed.constants) {
    auto const UNUSED bump = bump_for_constant(*index.m_data, name);
    FTRACE(4, "AnalysisScheduler: constant {} changed\n", name);
    auto state = folly::get_ptr(cnsChanged, name);
    always_assert_flog(
      state,
      "Trying to mark un-tracked constant {} changed",
      name
    );
    auto const initName = Constant::funcNameFromName(name);
    always_assert_flog(
      valid(initName, DepState::Func),
      "Trying to mark constant {} as changed from wrong shard",
      name
    );
    assertx(!state->load(std::memory_order_acquire));
    state->store(true, std::memory_order_release);
  }

  for (auto const& p : changed.properties) {
    auto const UNUSED bump = bump_for_class(*index.m_data, p.cls);
    FTRACE(4, "AnalysisScheduler: property {}::{} changed\n", p.cls, p.prop);
    auto state = folly::get_ptr(classState, p.cls);
    always_assert_flog(
      state,
      "Trying to mark property {} for un-tracked class {} changed",
      p.prop, p.cls
    );
    always_assert_flog(
      valid(p.cls, DepState::Class),
      "Trying to mark property {} for class {} as changed from wrong shard",
      p.prop, p.cls
    );
    state->propertyChanges.emplace(p.prop);
  }

  for (auto const unit : changed.unitsFixed) {
    auto const UNUSED bump = bump_for_unit(*index.m_data, unit);
    auto state = folly::get_ptr(unitState, unit);
    always_assert_flog(
      state,
      "Trying to mark all type-aliases for un-tracked unit {} as fixed",
      unit
    );
    always_assert_flog(
      valid(unit, DepState::Unit),
      "Trying to mark all type-aliases for unit {} as fixed from wrong shard",
      unit
    );
    if (!state->fixed) {
      FTRACE(
        4, "AnalysisScheduler: all type-aliases for unit {} now fixed\n",
        unit
      );
      state->fixed = true;
    }
  }

  for (auto& [cls, names] : changed.clsTypeCnsNames) {
    auto state = folly::get_ptr(classState, cls);
    always_assert_flog(
      state,
      "Trying to record type constant names "
      "for un-tracked class {}",
      cls
    );
    always_assert_flog(
      valid(cls, DepState::Class),
      "Trying to record type constant names "
      "for class {} from wrong shard",
      cls
    );
    state->typeCnsNames = std::move(names);
  }

  for (auto& [unit, names] : changed.unitTypeCnsNames) {
    auto state = folly::get_ptr(unitState, unit);
    always_assert_flog(
      state,
      "Trying to record type constant names "
      "for un-tracked unit {}",
      unit
    );
    always_assert_flog(
      valid(unit, DepState::Unit),
      "Trying to record type constant names "
      "for unit {} from wrong shard",
      unit
    );
    state->typeCnsNames = std::move(names);
  }
}

// Update the dependencies stored in the scheduler to take into
// account the new set of dependencies reported by an analysis job.
void AnalysisScheduler::updateDepState(AnalysisOutput& output) {
  for (auto& [name, deps] : output.meta.classDeps) {
    auto const state = folly::get_ptr(classState, name);
    always_assert_flog(
      state,
      "Trying to set deps for un-tracked class {}",
      name
    );
    if (is_closure_name(name)) {
      assertx(deps.empty());
      assertx(state->depState.deps.empty());
    }
    state->depState.deps = std::move(deps);
  }

  for (auto& [name, deps] : output.meta.funcDeps) {
    auto const state = folly::get_ptr(funcState, name);
    always_assert_flog(
      state,
      "Trying to set deps for un-tracked func {}",
      name
    );
    state->depState.deps = std::move(deps);
  }

  for (auto& [name, deps] : output.meta.unitDeps) {
    auto const state = folly::get_ptr(unitState, name);
    always_assert_flog(
      state,
      "Trying to set deps for un-tracked unit {}",
      name
    );
    state->depState.deps = std::move(deps);
  }

  // Remove deps for any removed functions, to avoid them spuriously
  // being rescheduled again.
  for (auto const name : output.meta.removedFuncs) {
    auto const state = folly::get_ptr(funcState, name);
    always_assert_flog(
      state,
      "Trying to reset deps for un-tracked func {}",
      name
    );
    state->depState.deps = AnalysisDeps{};
  }

  for (auto& [cls, bases] : output.meta.cnsBases) {
    auto const state = folly::get_ptr(classState, cls);
    always_assert_flog(
      state,
      "Trying to update cns bases for untracked class {}",
      cls
    );
    auto old = folly::get_ptr(index.m_data->classToCnsBases, cls);
    if (!old) {
      assertx(bases.empty());
      continue;
    }
    if constexpr (debug) {
      // Class constant base classes should only shrink.
      for (auto const b : bases) always_assert(old->contains(b));
    }
    *old = std::move(bases);
  }
}

// Record the output of an analysis job. This means updating the
// various Refs to their new versions, recording new dependencies, and
// recording what has changed (to schedule the next round).
void AnalysisScheduler::record(AnalysisOutput output) {
  auto const numBundles = output.bundleNames.size();
  assertx(numBundles == output.bundles.size());

  // Update Ref mappings:
  for (size_t i = 0; i < numBundles; ++i) {
    auto const name = output.bundleNames[i];
    index.m_data->bundleRefs.at(name) =
      output.bundles[i].cast<std::unique_ptr<ClassBundle>>();
  }

  recordChanges(output);
  updateDepState(output);

  // If the analysis job optimized away any 86cinit functions, record
  // that here so they can be later removed from our tables.
  if (!output.meta.removedFuncs.empty()) {
    // This is relatively rare, so a lock is fine.
    std::lock_guard<std::mutex> _{*lock};
    funcsToRemove.insert(
      begin(output.meta.removedFuncs),
      end(output.meta.removedFuncs)
    );
  }
}

// Remove metadata for any 86cinit function that an analysis job
// optimized away. This must be done *after* calculating the next
// round of work.
void AnalysisScheduler::removeFuncs() {
  if (funcsToRemove.empty()) return;

  TSStringSet traceNamesToRemove;
  for (auto const name : funcsToRemove) {
    auto const UNUSED bump = bump_for_func(*index.m_data, name);
    FTRACE(4, "AnalysisScheduler: removing function {}\n", name);

    auto fstate = folly::get_ptr(funcState, name);
    always_assert(fstate);

    auto tstate = [&] {
      auto const b = folly::get_default(index.m_data->funcToBundle, name);
      always_assert(b);
      return folly::get_ptr(traceState, b);
    }();
    always_assert(tstate);

    tstate->depStates.erase(
      std::remove_if(
        begin(tstate->depStates), end(tstate->depStates),
        [&] (const DepState* d) { return d == &fstate->depState; }
      ),
      end(tstate->depStates)
    );
    if (tstate->depStates.empty()) {
      auto const tname = tstate->name;
      traceState.erase(tname);
      traceNamesToRemove.emplace(tname);
    }

    always_assert(index.m_data->funcToUnit.erase(name));
    always_assert(index.m_data->funcToBundle.erase(name));
    always_assert(funcState.erase(name));
    always_assert(!index.m_data->funcRefs.contains(name));
    index.m_data->funcToClosures.erase(name);
    if (auto const cns = Constant::nameFromFuncName(name)) {
      always_assert(index.m_data->allFuncs.erase(name));
      always_assert(cnsChanged.erase(cns));
      index.m_data->constantToUnit.at(cns).second = false;
    }
  }

  funcNames.erase(
    std::remove_if(
      begin(funcNames), end(funcNames),
      [&] (SString name) { return funcsToRemove.contains(name); }
    ),
    end(funcNames)
  );

  if (!traceNamesToRemove.empty()) {
    traceNames.erase(
      std::remove_if(
        begin(traceNames), end(traceNames),
        [&] (SString name) { return traceNamesToRemove.contains(name); }
      ),
      end(traceNames)
    );
  }

  funcsToRemove.clear();
}

// Retrieve the BucketPresence appropriate for the class with the given
// name.
AnalysisScheduler::BucketPresence
AnalysisScheduler::bucketsForClass(SString cls) const {
  if (is_closure_name(cls)) {
    if (auto const n = folly::get_default(index.m_data->closureToClass, cls)) {
      return bucketsForClass(n);
    }
    if (auto const n = folly::get_default(index.m_data->closureToFunc, cls)) {
      return bucketsForFunc(n);
    }
  }

  if (auto const u = folly::get_ptr(untracked.badClasses, cls)) {
    return BucketPresence{u, std::nullopt};
  }

  auto const b = folly::get_default(index.m_data->classToBundle, cls);
  if (!b) return BucketPresence{};
  auto const t = folly::get_ptr(traceState, b);
  if (!t) {
    return BucketPresence{
      folly::get_ptr(untracked.untrackedBundles, b),
      std::nullopt
    };
  }

  if (auto const p = folly::get_ptr(classState, cls)) {
    return BucketPresence{
      &t->present,
      p->depState.authBucket
    };
  }
  return BucketPresence{
    &t->present,
    std::nullopt
  };
}

// Retrieve the BucketPresence appropriate for the func with the given
// name.
AnalysisScheduler::BucketPresence
AnalysisScheduler::bucketsForFunc(SString func) const {
  if (auto const cns = Constant::nameFromFuncName(func)) {
    return bucketsForConstant(cns);
  }

  if (auto const u = folly::get_ptr(untracked.badFuncs, func)) {
    return BucketPresence{u, std::nullopt};
  }

  auto const b = folly::get_default(index.m_data->funcToBundle, func);
  if (!b) return BucketPresence{};
  auto const t = folly::get_ptr(traceState, b);
  if (!t) {
    return BucketPresence{
      folly::get_ptr(untracked.untrackedBundles, b),
      std::nullopt
    };
  }

  if (auto const p = folly::get_ptr(funcState, func)) {
    return BucketPresence{
      &t->present,
      p->depState.authBucket
    };
  }
  return BucketPresence{
    &t->present,
    std::nullopt
  };
}

// Retrieve the BucketPresence appropriate for the unit with the given
// path.
AnalysisScheduler::BucketPresence
AnalysisScheduler::bucketsForUnit(SString unit) const {
  auto const b = folly::get_default(index.m_data->unitToBundle, unit);
  if (!b) return BucketPresence{};
  auto const t = folly::get_ptr(traceState, b);
  if (!t) {
    return BucketPresence{
      folly::get_ptr(untracked.untrackedBundles, b),
      std::nullopt
    };
  }

  if (auto const p = folly::get_ptr(unitState, unit)) {
    return BucketPresence{
      &t->present,
      p->depState.authBucket
    };
  }
  return BucketPresence{
    &t->present,
    std::nullopt
  };
}

// Retrive the BucketPresence appropriate for the constant with the given
// name.
AnalysisScheduler::BucketPresence
AnalysisScheduler::bucketsForConstant(SString cns) const {
  if (auto const u = folly::get_ptr(untracked.badConstants, cns)) {
    return BucketPresence{u, std::nullopt};
  }
  auto const unit = folly::get_ptr(index.m_data->constantToUnit, cns);
  if (!unit) return BucketPresence{};
  return bucketsForUnit(unit->first);
}

// Retrieve the BucketPresence appropriate for the type-alias with the
// given name.
AnalysisScheduler::BucketPresence
AnalysisScheduler::bucketsForTypeAlias(SString typeAlias) const {
  auto const unit =
    folly::get_default(index.m_data->typeAliasToUnit, typeAlias);
  if (!unit) return BucketPresence{};
  return bucketsForUnit(unit);
}

// Retrieve the BucketPresence appropriate for the class or type-alias
// with the given name.
AnalysisScheduler::BucketPresence
AnalysisScheduler::bucketsForClassOrTypeAlias(SString name) const {
  if (auto const b = bucketsForClass(name); b.present)     return b;
  if (auto const b = bucketsForTypeAlias(name); b.present) return b;
  return BucketPresence{};
}

Either<const AnalysisScheduler::ClassState*,
       const AnalysisScheduler::UnitState*>
AnalysisScheduler::stateForClassOrTypeAlias(SString n) const {
  if (auto const s = folly::get_ptr(classState, n)) return s;
  if (auto const unit = folly::get_default(index.m_data->typeAliasToUnit, n)) {
    return folly::get_ptr(unitState, unit);
  }
  return nullptr;
}

AnalysisScheduler::Presence
AnalysisScheduler::presenceOf(const DepState& state,
                              const BucketPresence& o) const {
  if (!state.authBucket)          return Presence::Dep;
  if (state.authBucket == o.auth) return Presence::Full;
  return (o.present && o.present->contains(*state.authBucket))
    ? Presence::Dep
    : Presence::None;
}

AnalysisScheduler::Presence
AnalysisScheduler::presenceOfClass(const DepState& state,
                                   SString cls) const {
  return presenceOf(state, bucketsForClass(cls));
}

AnalysisScheduler::Presence
AnalysisScheduler::presenceOfClassOrTypeAlias(const DepState& state,
                                              SString cls) const {
  return presenceOf(state, bucketsForClassOrTypeAlias(cls));
}

AnalysisScheduler::Presence
AnalysisScheduler::presenceOfFunc(const DepState& state,
                                  SString func) const {
  return presenceOf(state, bucketsForFunc(func));
}

AnalysisScheduler::Presence
AnalysisScheduler::presenceOfConstant(const DepState& state,
                                      SString cns) const {
  return presenceOf(state, bucketsForConstant(cns));
}

// Calculate any classes or functions which should be scheduled to be
// analyzed in the next round.
void AnalysisScheduler::findToSchedule() {
  // Check if the given entity (class or function) needs to run again
  // due to one of its dependencies changing (or if it previously
  // registered a new dependency).
  auto const check = [&] (SString name, DepState& d) {
    // The algorithm for these are all similar: Compare the old
    // dependencies with the new dependencies. If the dependency is
    // new, or if it's not the same as the old, check the
    // BundleSet. If they're in the same job, ignore it (this entity
    // already incorporated the change inside the analysis
    // job). Otherwise schedule this class or func to run.

    for (auto const [cls, newT] : d.deps.classes) {
      if (newT == Type::None) continue;

      auto const schedule = [&, cls=cls, newT=newT] {
        switch (presenceOfClassOrTypeAlias(d, cls)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const state = folly::get_ptr(classState, cls);
            if (!state) return false;
            return (bool)(state->changed & newT);
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on class {},"
          " scheduling\n",
          name, cls
        );
        return true;
      }
    }

    for (auto const cls : d.deps.anyClsConstants) {
      auto const schedule = [&] {
        switch (presenceOfClassOrTypeAlias(d, cls)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const state = folly::get_ptr(classState, cls);
            return state && state->cnsChanges.any();
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on "
          "any class constant for {}, scheduling\n",
          name, cls
        );
        return true;
      }
    }

    for (auto const cls : d.deps.typeCnsAnyClsConstants) {
      if (presenceOfClassOrTypeAlias(d, cls) == Presence::None) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency (in type-cns) on "
          "any class constant for {}, scheduling\n",
          name, cls
        );
        return true;
      }
    }

    for (auto const cns : d.deps.typeCnsClsConstants) {
      if (presenceOfClassOrTypeAlias(d, cns.cls) == Presence::None) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency (in type-cns) on "
          "class constant {}, scheduling\n",
          name, show(cns)
        );
        return true;
      }
    }

    for (auto const [meth, newT] : d.deps.methods) {
      if (newT == Type::None) continue;

      auto const schedule = [&, meth=meth, newT=newT] {
        switch (presenceOfClass(d, meth.cls)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const state = folly::get_ptr(classState, meth.cls);
            if (!state) return false;
            auto const changed =
              state->methodChanges.get_default(meth.idx, Type::None);
            return (bool)(changed & newT);
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on method {},"
          " scheduling\n",
          name, show(meth)
        );
        return true;
      }
    }

    for (auto const [func, newT] : d.deps.funcs) {
      if (newT == Type::None) continue;

      auto const schedule = [&, func=func, newT=newT] {
        switch (presenceOfFunc(d, func)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const state = folly::get_ptr(funcState, func);
            if (!state) return false;
            return (bool)(state->changed & newT);
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on func {}, "
          "scheduling\n",
          name, func
        );
        return true;
      }
    }

    for (auto const cns : d.deps.clsConstants) {
      auto const schedule = [&] {
        switch (presenceOfClass(d, cns.cls)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const state = folly::get_ptr(classState, cns.cls);
            if (!state) return false;
            return
              cns.idx < state->cnsChanges.size() && state->cnsChanges[cns.idx];
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on "
          "class constant {}, scheduling\n",
          name, show(cns)
        );
        return true;
      }
    }

    for (auto const cns : d.deps.constants) {
      auto const schedule = [&] {
        switch (presenceOfConstant(d, cns)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const changed = folly::get_ptr(cnsChanged, cns);
            return changed && changed->load(std::memory_order_acquire);
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on "
          "constant {}, scheduling\n",
          name, cns
        );
        return true;
      }
    }

    for (auto const& prop : d.deps.properties) {
      auto const schedule = [&] {
        switch (presenceOfClass(d, prop.cls)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const state = folly::get_ptr(classState, prop.cls);
            if (!state) return false;
            return state->propertyChanges.contains(prop.prop);
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on "
          "property {}::{}, scheduling\n",
          name, prop.cls, prop.prop
        );
        return true;
      }
    }

    for (auto const cls: d.deps.anyProperties) {
      auto const schedule = [&] {
        switch (presenceOfClass(d, cls)) {
          case Presence::None:
            return true;
          case Presence::Dep: {
            auto const state = folly::get_ptr(classState, cls);
            if (!state) return false;
            return !state->propertyChanges.empty();
          }
          case Presence::Full:
            return false;
        }
      }();

      if (schedule) {
        FTRACE(
          4, "AnalysisScheduler: {} new/changed dependency on "
          "any property from {}, scheduling\n",
          name, cls
        );
        return true;
      }
    }

    return false;
  };

  parallel::for_each(
    classNames,
    [&] (SString name) {
      assertx(!is_closure_name(name));
      auto& state = classState.at(name).depState;
      auto const UNUSED bump = bump_for_class(*index.m_data, name);
      FTRACE(5, "Class {} dep-state:\n{}", name, show(state.deps));
      state.toSchedule = check(name, state);
      if (state.toSchedule) ++totalWorkItems;
    }
  );
  parallel::for_each(
    funcNames,
    [&] (SString name) {
      auto& state = funcState.at(name).depState;
      auto const UNUSED bump = bump_for_func(*index.m_data, name);
      FTRACE(5, "Func {} dep-state:\n{}", name, show(state.deps));
      state.toSchedule = check(name, state);
      if (state.toSchedule) ++totalWorkItems;
    }
  );
  parallel::for_each(
    unitNames,
    [&] (SString name) {
      auto& state = unitState.at(name).depState;
      auto const UNUSED bump = bump_for_unit(*index.m_data, name);
      FTRACE(5, "Unit {} dep-state:\n{}", name, show(state.deps));
      state.toSchedule = check(name, state);
      if (state.toSchedule) {
        if (index.units_with_type_aliases().contains(name)) {
          ++totalWorkItems;
        }
      }
    }
  );
}

// Reset any recorded changes from analysis jobs, in preparation for
// another round.
void AnalysisScheduler::resetChanges() {
  auto const resetClass = [&] (SString name) {
    auto& state = classState.at(name);
    std::fill(
      begin(state.methodChanges),
      end(state.methodChanges),
      Type::None
    );
    state.cnsChanges.reset();
    state.propertyChanges.clear();
    state.changed = Type::None;
  };

  parallel::for_each(
    classNames,
    [&] (SString name) {
      resetClass(name);
      auto const& closures =
        folly::get_default(index.m_data->classToClosures, name);
      for (auto const c : closures) resetClass(c);
    }
  );
  parallel::for_each(
    funcNames,
    [&] (SString name) {
      funcState.at(name).changed = Type::None;
      auto const& closures =
        folly::get_default(index.m_data->funcToClosures, name);
      for (auto const c : closures) resetClass(c);
      if (auto const cns = Constant::nameFromFuncName(name)) {
        cnsChanged.at(cns).store(false, std::memory_order_release);
      }
    }
  );
}

// Called when all analysis jobs are finished. "Finalize" the changes
// and determine what should run in the next analysis round.
void AnalysisScheduler::recordingDone() {
  sortNames();
  findToSchedule();
  removeFuncs();
  resetChanges();
}

void AnalysisScheduler::enableAll() {
  sortNames();

  parallel::for_each(
    classNames,
    [&] (SString name) {
      assertx(!is_closure_name(name));
      auto& state = classState.at(name).depState;
      auto const UNUSED bump = bump_for_class(*index.m_data, name);
      FTRACE(5, "Class {} dep-state:\n{}", name, show(state.deps));
      state.toSchedule = true;
      ++totalWorkItems;
    }
  );
  parallel::for_each(
    funcNames,
    [&] (SString name) {
      auto& state = funcState.at(name).depState;
      auto const UNUSED bump = bump_for_func(*index.m_data, name);
      FTRACE(5, "Func {} dep-state:\n{}", name, show(state.deps));
      state.toSchedule = true;
      ++totalWorkItems;
    }
  );
  parallel::for_each(
    unitNames,
    [&] (SString name) {
      auto& state = unitState.at(name).depState;
      auto const UNUSED bump = bump_for_unit(*index.m_data, name);
      FTRACE(5, "Unit {} dep-state:\n{}", name, show(state.deps));
      state.toSchedule = true;
      if (index.units_with_type_aliases().contains(name)) {
        ++totalWorkItems;
      }
    }
  );

}

template <typename V>
void AnalysisScheduler::visitClassAsDep(SString n,
                                        bool fromClosure,
                                        bool full,
                                        const V& visit) const {
  auto const& i = *index.m_data;

  if (auto const u = folly::get_default(i.typeAliasToUnit, n)) {
    visitUnitAsDep(u, visit);
    return;
  }

  if (is_closure_name(n)) {
    if (auto const ctx = folly::get_default(i.closureToClass, n)) {
      if (!fromClosure) visitClassAsDep(ctx, false, full, visit);
      return;
    } else if (auto const f = folly::get_default(i.closureToFunc, n)) {
      if (!fromClosure) visitFuncAsDep(f, full, visit);
    } else if (full) {
      visit.onBadCls(n);
      return;
    }
  }

  if (auto const u = folly::get_default(i.classToUnit, n)) {
    visit.onCls(n);
    visitUnitAsDep(u, visit);
  } else if (full) {
    visit.onBadCls(n);
  }
}

template <typename V>
void AnalysisScheduler::visitFuncAsDep(SString n,
                                       bool full,
                                       const V& visit) const {
  auto const& i = *index.m_data;
  auto const u = folly::get_default(i.funcToUnit, n);
  if (!u) {
    if (full) visit.onBadFunc(n);
    return;
  }
  visit.onFunc(n);
  visitUnitAsDep(u, visit);
  auto const& closures = folly::get_default(i.funcToClosures, n);
  for (auto const clo : closures) {
    visitClassAsDep(clo, true, full, visit);
  }
}

template <typename V>
void AnalysisScheduler::visitUnitAsDep(SString n, const V& visit) const {
  assertx(index.m_data->unitToBundle.contains(n));
  visit.onUnit(n);
}

template <typename V>
void AnalysisScheduler::visitDeps(const DepState& state,
                                  bool full,
                                  const V& visit) const {
  if (full) {
    switch (state.kind) {
      case DepState::Kind::Func:
        visitFuncAsDep(state.name, true, visit);
        break;
      case DepState::Kind::Class:
        visitClassAsDep(state.name, false, true, visit);
        break;
      case DepState::Kind::Unit:
        visitUnitAsDep(state.name, visit);
        break;
    }
  }

  auto const& i = *index.m_data;
  auto const& d = state.deps;

  if (state.kind == DepState::Class) {
    if (auto const bases = folly::get_ptr(i.classToCnsBases, state.name)) {
      for (auto const b : *bases) visitClassAsDep(b, false, full, visit);
    }
    for (auto const& m : folly::get_default(i.extraMethods, state.name)) {
      visitClassAsDep(m.cls, false, full, visit);
    }
  }

  stateForClassOrTypeAlias(state.name).match(
    [&] (const ClassState* s) {
      if (!s) return;
      for (auto const t : s->typeCnsNames) visitClassAsDep(t, false, full, visit);
    },
    [&] (const UnitState* s) {
      if (!s) return;
      for (auto const t : s->typeCnsNames) visitClassAsDep(t, false, full, visit);
    }
  );

  if (d.empty()) return;
  assertx(IMPLIES(state.kind == DepState::Class, !is_closure_name(state.name)));

  for (auto const [c, type] : d.classes) {
    if (type == Type::None) continue;
    if (!full && !(type & AnalysisDeps::kValidForChanges)) continue;

    stateForClassOrTypeAlias(c).match(
      [&] (const ClassState*) { visitClassAsDep(c, false, full, visit); },
      [&] (const UnitState* s) {
        assertx(s);
        if (full || !s->fixed) visitUnitAsDep(s->depState.name, visit);
      },
      [&] { visitClassAsDep(c, false, full, visit); }
    );
  }

  for (auto const [meth, type] : d.methods) {
    if (type == Type::None) continue;
    if (!full && !(type & AnalysisDeps::kValidForChanges)) continue;
    visitClassAsDep(meth.cls, false, full, visit);
  }
  for (auto const [func, type] : d.funcs) {
    if (type == Type::None) continue;
    if (!full && !(type & AnalysisDeps::kValidForChanges)) continue;
    if (Constant::nameFromFuncName(func) &&
        !index.m_data->funcToUnit.contains(func)) {
      continue;
    }
    visitFuncAsDep(func, full, visit);
  }

  for (auto const cns : d.clsConstants) {
    stateForClassOrTypeAlias(cns.cls).match(
      [&] (const ClassState* s) {
        assertx(s);
        if (full || (!s->allCnsFixed &&
                     (cns.idx >= s->cnsFixed.size() ||
                      !s->cnsFixed[cns.idx]))) {
          visitClassAsDep(cns.cls, false, full, visit);
        }
        if (!full) return;
        if (auto const bases = folly::get_ptr(i.classToCnsBases, cns.cls)) {
          for (auto const b : *bases) visitClassAsDep(b, false, full, visit);
        }
      },
      [&] (const UnitState* s) {
        assertx(s);
        if (full || !s->fixed) visitUnitAsDep(s->depState.name, visit);
      },
      [&] () {
        if (!full) return;
        visitClassAsDep(cns.cls, false, true, visit);
        if (auto const bases = folly::get_ptr(i.classToCnsBases, cns.cls)) {
          for (auto const b : *bases) visitClassAsDep(b, false, full, visit);
        }
      }
    );
  }
  for (auto const cls : d.anyClsConstants) {
    stateForClassOrTypeAlias(cls).match(
      [&] (const ClassState* s) {
        assertx(s);
        if (full || !s->allCnsFixed) visitClassAsDep(cls, false, full, visit);
        if (!full) return;
        if (auto const bases = folly::get_ptr(i.classToCnsBases, cls)) {
          for (auto const b : *bases) visitClassAsDep(b, false, full, visit);
        }
      },
      [&] (const UnitState* s) {
        if (full || !s->fixed) visitUnitAsDep(s->depState.name, visit);
      },
      [&] () {
        if (!full) return;
        visitClassAsDep(cls, false, true, visit);
        if (auto const bases = folly::get_ptr(i.classToCnsBases, cls)) {
          for (auto const b : *bases) visitClassAsDep(b, false, full, visit);
        }
      }
    );
  }

  for (auto const cns : d.typeCnsClsConstants) {
    visitClassAsDep(cns.cls, false, full, visit);
    if (!full) continue;
    if (auto const bases = folly::get_ptr(i.classToCnsBases, cns.cls)) {
      for (auto const b : *bases) visitClassAsDep(b, false, full, visit);
    }
  }
  for (auto const cls : d.typeCnsAnyClsConstants) {
    visitClassAsDep(cls, false, full, visit);
    if (!full) continue;
    if (auto const bases = folly::get_ptr(i.classToCnsBases, cls)) {
      for (auto const b : *bases) visitClassAsDep(b, false, full, visit);
    }
  }

  for (auto const cns : d.constants) {
    if (auto const unit = folly::get_ptr(i.constantToUnit, cns)) {
      if (full) visitUnitAsDep(unit->first, visit);
      if (!unit->second || is_native_unit(unit->first)) {
        continue;
      }
      auto const initName = Constant::funcNameFromName(cns);
      if (initName && index.m_data->funcToUnit.contains(initName)) {
        visitFuncAsDep(initName, full, visit);
      }
    } else if (full) {
      visit.onBadConstant(cns);
    }
  }

  for (auto const& prop : d.properties) {
    visitClassAsDep(prop.cls, false, full, visit);
  }
  for (auto const cls : d.anyProperties) {
    visitClassAsDep(cls, false, full, visit);
  }
}

// First pass: initialize all data in TraceStates.
/*
 * PHASE 1: Initialize TraceStates for this scheduling round.
 *
 * Resets all per-round state in each TraceState, preparing for a fresh
 * scheduling pass. This includes:
 * - Clearing successor lists, dependency lists, traces
 * - Resetting eligibility flags
 * - Clearing bucket presence information
 * - Resetting authoritative bucket assignments for DepStates
 *
 * This must be done before each round since the previous round's scheduling
 * information is no longer relevant.
 */
void AnalysisScheduler::initTraceStates() {
  untracked = Untracked{};

  parallel::gen(
    traceNames.size(),
    [&] (size_t idx) {
      auto const n = traceNames[idx];
      auto& state = traceState.at(n);
      assertx(n->tsame(state.name));
      always_assert(state.succs.empty());
      always_assert(state.deps.empty());
      always_assert(state.trace.empty());
      always_assert(state.toProcess.empty());
      always_assert(state.badClasses.empty());
      always_assert(state.badFuncs.empty());
      always_assert(state.badConstants.empty());
      state.eligible = false;
      state.idx = idx;
      state.present.clear();
      for (auto d : state.depStates) d->authBucket.reset();
      return nullptr;
    }
  );
}

/*
 * PHASE 2: Build successor graph and determine eligibility.
 *
 * For each DepState, determines if it's eligible (might produce different
 * results this round). A DepState is eligible if:
 * - It has toSchedule=true (changed last round), OR
 * - Any of its transitive dependencies (up to maxTraceDepth) are eligible
 *
 * Also builds the successor relationship between TraceStates: if TraceState A
 * contains a DepState that depends on entities in TraceState B, then B is a
 * successor of A.
 *
 * The successor graph is the foundation for building traces in the next phase.
 * Successors represent bundles that should potentially be included in this
 * TraceState's trace to short-circuit dependency chains.
 *
 * After building successors, we filter them to only include eligible TraceStates,
 * since ineligible TraceStates won't benefit from being on the trace (they'll
 * produce the same results regardless).
 */
void AnalysisScheduler::findSuccs(size_t maxTraceDepth) {
  // Check if a DepState is eligible by seeing if it or any of its transitive
  // dependencies (up to maxTraceDepth) have toSchedule=true (changed last round).
  // This determines whether the entity might produce different results this round.
  auto const isEligible = [&] (const DepState& start) {
    struct Visit {
      explicit Visit(const AnalysisScheduler& t): thiz{t} {}

      void onCls(SString n) const {
        auto const s = folly::get_ptr(thiz.classState, n);
        if (!s) return;
        if (!seen.emplace(&s->depState).second) return;
        worklist.emplace_back(&s->depState, depth+1);
      }
      void onFunc(SString n) const {
        auto const s = folly::get_ptr(thiz.funcState, n);
        if (!s) return;
        if (!seen.emplace(&s->depState).second) return;
        worklist.emplace_back(&s->depState, depth+1);
      }
      void onUnit(SString n) const {
        auto const s = folly::get_ptr(thiz.unitState, n);
        if (!s) return;
        if (!seen.emplace(&s->depState).second) return;
        worklist.emplace_back(&s->depState, depth+1);
      }
      void onBadCls(SString) const { always_assert(false); }
      void onBadFunc(SString) const { always_assert(false); }
      void onBadConstant(SString) const { always_assert(false); }

      mutable std::deque<std::pair<const DepState*, size_t>> worklist;
      mutable hphp_fast_set<const DepState*> seen;
      size_t depth = 0;

      const AnalysisScheduler& thiz;
    };

    Visit visit{*this};
    visit.seen.emplace(&start);
    visit.worklist.emplace_back(&start, 0);
    while (!visit.worklist.empty()) {
      auto const [d, depth] = visit.worklist.front();
      visit.worklist.pop_front();
      if (d->toSchedule) return true;
      if (depth < maxTraceDepth) {
        visit.depth = depth;
        visitDeps(*d, false, visit);
      }
    }
    return false;
  };

  struct Visit {
    Visit(AnalysisScheduler& t, TraceState& s): thiz{t}, state{s} {}

    void onCls(SString n) const {
      FTRACE(4, "  {} ({}): class {} ({})\n",
             depState->name, state.name,
             n, thiz.index.m_data->classToBundle.at(n));
      bundle(thiz.index.m_data->classToBundle.at(n));
    }
    void onFunc(SString n) const {
      FTRACE(4, "  {} ({}): func {} ({})\n",
             depState->name, state.name,
             n, thiz.index.m_data->funcToBundle.at(n));
      bundle(thiz.index.m_data->funcToBundle.at(n));
    }
    void onUnit(SString n) const {
      FTRACE(4, "  {} ({}): unit {} ({})\n",
             depState->name, state.name,
             n, thiz.index.m_data->unitToBundle.at(n));
      bundle(thiz.index.m_data->unitToBundle.at(n));
    }
    void onBadCls(SString) const { always_assert(false); }
    void onBadFunc(SString) const { always_assert(false); }
    void onBadConstant(SString) const { always_assert(false); }

    void bundle(SString b) const {
      auto const s = folly::get_ptr(thiz.traceState, b);
      if (!s || s == &state) return;
      state.succs.emplace_back(s);
    }

    AnalysisScheduler& thiz;
    TraceState& state;
    const DepState* depState{nullptr};
  };

  parallel::for_each(
    traceNames,
    [&] (SString name) {
      auto& state = traceState.at(name);
      Visit visit{*this, state};

      for (auto const d : state.depStates) {
        auto const UNUSED bump = bumpFor(*d);
        d->eligible = isEligible(*d);
        FTRACE(4, "{} ({}) is {}eligible\n",
               d->name, state.name,
               d->eligible ? "" : "not ");
        if (!d->eligible) continue;
        FTRACE(4, "Getting successors of {} ({}):\n",
               d->name, state.name);
        visit.depState = d;
        visitDeps(*d, false, visit);
      }

      state.eligible = std::any_of(
        state.depStates.begin(), state.depStates.end(),
        [] (const DepState* d) { return d->eligible; }
      );
      if (!state.eligible) {
        assertx(state.succs.empty());
        return;
      }

      std::sort(
        begin(state.succs), end(state.succs),
        [] (const TraceState* a, const TraceState* b) {
          return a->idx < b->idx;
        }
      );
      state.succs.erase(
        std::unique(
          begin(state.succs),
          end(state.succs)
        ),
        end(state.succs)
      );
    }
  );

  parallel::for_each(
    traceNames,
    [&] (SString name) {
      auto& state = traceState.at(name);
      if (!state.eligible) return;
      state.succs.erase(
        std::remove_if(
          begin(state.succs),
          end(state.succs),
          [&] (const TraceState* t) { return !t->eligible; }
        ),
        end(state.succs)
      );
      state.succs.shrink_to_fit();

      if (!state.succs.empty()) {
        auto const UNUSED bump = bumpFor(state);
        using namespace folly::gen;
        FTRACE(
          5, "{} succs:\n  {}\n",
          name,
          from(state.succs)
            | map([] (const TraceState* t) { return t->name->toCppString(); })
            | unsplit<std::string>("\n  ")
        );
      }
    }
  );
}

/*
 * PHASE 3: Compute full dependency sets for each TraceState.
 *
 * Expands each TraceState with its complete dependency set, which includes:
 * - All bundles containing entities this TraceState depends on
 * - All "bad" entities (missing/undefined classes, funcs, constants)
 *
 * This is a superset of what will eventually be in the trace. The trace
 * (built in the next phase) will include only eligible dependencies up to
 * size/depth limits, but this deps set includes ALL dependencies (both
 * eligible and ineligible).
 *
 * The deps set is used to:
 * 1. Provide the complete dependency information for each TraceState
 * 2. Help makeInputs() determine which bundles to include as pureDepBundles
 *    (ineligible dependencies that won't be analyzed but need to be present)
 */
void AnalysisScheduler::findAllDeps() {
  struct Visit {
    Visit(const AnalysisScheduler& t, const TraceState& s): thiz{t}, state{s} {}

    void onCls(SString n) const {
      if (deps.emplace(thiz.index.m_data->classToBundle.at(n)).second) {
        FTRACE(4, "  {} ({}): class {} ({})\n",
               depState->name, state.name,
               n, thiz.index.m_data->classToBundle.at(n));
      }
    }
    void onFunc(SString n) const {
      if (deps.emplace(thiz.index.m_data->funcToBundle.at(n)).second) {
        FTRACE(4, "  {} ({}): func {} ({})\n",
               depState->name, state.name,
               n, thiz.index.m_data->funcToBundle.at(n));
      }
    }
    void onUnit(SString n) const {
      if (deps.emplace(thiz.index.m_data->unitToBundle.at(n)).second) {
        FTRACE(4, "  {} ({}): unit {} ({})\n",
               depState->name, state.name,
               n, thiz.index.m_data->unitToBundle.at(n));
      }
    }
    void onBadCls(SString n) const {
      if (badClasses.emplace(n).second) {
        FTRACE(4, "  {} ({}): bad-class {}\n", depState->name, state.name, n);
      }
    }
    void onBadFunc(SString n) const {
      if (badFuncs.emplace(n).second) {
        FTRACE(4, "  {} ({}): bad-func {}\n", depState->name, state.name, n);
      }
    }
    void onBadConstant(SString n) const {
      if (badConstants.emplace(n).second) {
        FTRACE(4, "  {} ({}): bad-constant {}\n", depState->name, state.name, n);
      }
    }

    mutable SStringSet deps;
    mutable TSStringSet badClasses;
    mutable FSStringSet badFuncs;
    mutable SStringSet badConstants;

    const AnalysisScheduler& thiz;
    const TraceState& state;
    const DepState* depState{nullptr};
  };

  parallel::for_each(
    traceNames,
    [&] (SString name) {
      auto& state = traceState.at(name);
      if (!state.eligible) return;

      Visit visit{*this, state};

      for (auto const d : state.depStates) {
        if (!d->eligible) continue;
        auto const UNUSED bump = bumpFor(*d);
        FTRACE(4, "Getting deps for {} ({}):\n", d->name, state.name);
        visit.depState = d;
        visitDeps(*d, true, visit);
      }

      if constexpr (debug) {
        always_assert(visit.deps.contains(name));
        for (auto const t : state.succs) {
          always_assert(visit.deps.contains(t->name));
        }
      }

      assertx(state.deps.empty());
      assertx(state.badClasses.empty());
      assertx(state.badFuncs.empty());
      assertx(state.badConstants.empty());

      state.deps.insert(
        end(state.deps),
        begin(visit.deps),
        end(visit.deps)
      );
      state.badClasses.insert(
        end(state.badClasses),
        begin(visit.badClasses),
        end(visit.badClasses)
      );
      state.badFuncs.insert(
        end(state.badFuncs),
        begin(visit.badFuncs),
        end(visit.badFuncs)
      );
      state.badConstants.insert(
        end(state.badConstants),
        begin(visit.badConstants),
        end(visit.badConstants)
      );

      std::sort(
        begin(state.deps),
        end(state.deps),
        string_data_lt{}
      );
      std::sort(
        begin(state.badClasses),
        end(state.badClasses),
        string_data_lt_type{}
      );
      std::sort(
        begin(state.badFuncs),
        end(state.badFuncs),
        string_data_lt_func{}
      );
      std::sort(
        begin(state.badConstants),
        end(state.badConstants),
        string_data_lt{}
      );

      state.deps.shrink_to_fit();
      state.badClasses.shrink_to_fit();
      state.badFuncs.shrink_to_fit();
      state.badConstants.shrink_to_fit();

      auto const UNUSED bump = bumpFor(state);

      using namespace folly::gen;

      if (!state.deps.empty()) {
        FTRACE(
          5, "{} deps:\n  {}\n",
          name,
          from(state.deps)
            | map([] (SString n) { return n->toCppString(); })
            | unsplit<std::string>("\n  ")
        );
      }
      if (!state.badClasses.empty()) {
        FTRACE(
          5, "{} bad-classes:\n  {}\n",
          name,
          from(state.badClasses)
            | map([] (SString n) { return n->toCppString(); })
            | unsplit<std::string>("\n  ")
        );
      }
      if (!state.badFuncs.empty()) {
        FTRACE(
          5, "{} bad-funcs:\n  {}\n",
          name,
          from(state.badFuncs)
            | map([] (SString n) { return n->toCppString(); })
            | unsplit<std::string>("\n  ")
        );
      }
      if (!state.badConstants.empty()) {
        FTRACE(
          5, "{} bad-constants:\n  {}\n",
          name,
          from(state.badConstants)
            | map([] (SString n) { return n->toCppString(); })
            | unsplit<std::string>("\n  ")
        );
      }
    }
  );
}

/*
 * PHASE 4: Build traces for each TraceState.
 *
 * A trace is the set of transitive (eligible) dependencies that should be
 * analyzed together with this TraceState to short-circuit dependency chains.
 *
 * Starting from each TraceState, we perform a breadth-first traversal of the
 * successor graph (built in findSuccs), accumulating:
 *
 * - trace: The set of all bundle names to include (up to maxTraceWeight bytes)
 * - toProcess: The set of TraceStates with eligible work to analyze
 *
 * We follow successors up to maxTraceDepth hops and stop adding to the trace
 * once we exceed maxTraceWeight bytes. This prevents traces from spanning the
 * entire codebase while still capturing enough dependencies to significantly
 * reduce analysis rounds.
 *
 * Example: If A depends on B depends on C depends on D (all eligible), and all
 * fit within the size limits, then:
 * - A's trace = [A, B, C, D] (the full dependency chain)
 * - A's toProcess = [A, B, C, D] (all have eligible work)
 * - When A is analyzed, B, C, D are analyzed speculatively
 * - Information propagates through the entire chain in one round
 *
 * In contrast, D's trace would be just [D] (no dependencies), and B's trace
 * would be [B, C, D].
 *
 * After building traces, we perform a second pass to re-check eligibility:
 * A TraceState is only eligible if it or something in its trace has toSchedule=true.
 * This handles the case where all dependencies became ineligible during trace
 * construction.
 *
 * Finally, we clear the succs and deps lists (no longer needed) and remove any
 * ineligible TraceStates from toProcess lists.
 */
void AnalysisScheduler::makeTraces(size_t maxTraceWeight,
                                   size_t maxTraceDepth) {
  parallel::for_each(
    traceNames,
    [&] (SString n) {
      auto& state = traceState.at(n);
      if (!state.eligible) return;

      auto const UNUSED bump = bumpFor(state);

      using Work = std::pair<const TraceState*, size_t>;
      std::deque<Work> worklist;
      TraceState::CSet seen;

      worklist.emplace_back(&state, 0);
      seen.emplace(&state);

      SStringSet trace;
      TraceState::CSet toProcess;
      size_t weight = 0;

      // BFS traversal of successor graph to build the trace.
      // For each TraceState visited:
      // - Add its deps (bundle names) to the trace if they fit within maxTraceWeight
      // - Add the TraceState itself to toProcess (it has eligible work)
      // - Queue its successors (up to maxTraceDepth) for potential inclusion
      //
      // We skip a TraceState if adding its deps would exceed maxTraceWeight,
      // but still consider its successors (they might have better overlap).
      while (!worklist.empty()) {
        auto const [w, depth] = worklist.front();
        assertx(w->eligible);
        worklist.pop_front();

        size_t additional = 0;
        for (auto const d : w->deps) {
          if (trace.contains(d)) continue;
          auto const& r = index.m_data->bundleRefs.at(d);
          additional += r.id().m_size;
        }
        if (weight > 0 && weight + additional > maxTraceWeight) continue;
        weight += additional;
        trace.insert(begin(w->deps), end(w->deps));
        toProcess.emplace(w);

        if (depth >= maxTraceDepth) continue;
        for (auto const s : w->succs) {
          if (!seen.emplace(s).second) continue;
          worklist.emplace_back(s, depth+1);
        }
      }

      if constexpr (debug) {
        always_assert(toProcess.contains(&state));
        for (auto const s : state.toProcess) {
          always_assert(trace.contains(s->name));
          for (auto const w : s->succs) {
            always_assert(trace.contains(w->name));
          }
        }
      }

      assertx(state.trace.empty());
      assertx(state.toProcess.empty());
      state.trace.insert(
        end(state.trace),
        begin(trace),
        end(trace)
      );
      state.toProcess.insert(
        end(state.toProcess),
        begin(toProcess),
        end(toProcess)
      );
      std::sort(begin(state.trace), end(state.trace), string_data_lt{});
      std::sort(
        begin(state.toProcess), end(state.toProcess),
        [] (const TraceState* t1, const TraceState* t2) {
          return t1->idx < t2->idx;
        }
      );
      state.trace.shrink_to_fit();
      state.toProcess.shrink_to_fit();

      using namespace folly::gen;

      if (!state.trace.empty()) {
        FTRACE(
          5, "{} trace:\n  {}\n",
          state.name,
          from(state.trace)
            | map([] (SString n) { return n->toCppString(); })
            | unsplit<std::string>("\n  ")
        );
      }
      if (!state.toProcess.empty()) {
        FTRACE(
          5, "{} to-process:\n  {}\n",
          state.name,
          from(state.toProcess)
            | map([] (const TraceState* t) { return t->name->toCppString(); })
            | unsplit<std::string>("\n  ")
        );
      }
    }
  );

  std::atomic<bool> changed{false};

  parallel::for_each(
    traceNames,
    [&] (SString name) {
      auto& state = traceState.at(name);
      if (!state.eligible) return;

      state.eligible = [&] {
        std::stack<const TraceState*> worklist;
        TraceState::CSet seen;
        seen.emplace(&state);
        worklist.push(&state);
        while (!worklist.empty()) {
          auto const w = worklist.top();
          worklist.pop();
          auto const toSchedule = std::any_of(
            begin(w->depStates), end(w->depStates),
            [] (const DepState* d) { return d->toSchedule; }
          );
          if (toSchedule) return true;
          for (auto const t : w->succs) {
            if (!seen.emplace(t).second) continue;
            worklist.push(t);
          }
        }
        return false;
      }();

      if (!state.eligible) changed.store(true);
    }
  );

  parallel::for_each(
    traceNames,
    [&] (SString name) {
      auto& state = traceState.at(name);
      state.succs.clear();
      state.deps.clear();
      state.succs.shrink_to_fit();
      state.deps.shrink_to_fit();
      if (!state.eligible) {
        state.badClasses.clear();
        state.badFuncs.clear();
        state.badConstants.clear();
        state.badClasses.shrink_to_fit();
        state.badFuncs.shrink_to_fit();
        state.badConstants.shrink_to_fit();
      }
    }
  );

  if (!changed.load()) return;

  parallel::for_each(
    traceNames,
    [&] (SString name) {
      auto& state = traceState.at(name);
      if (!state.eligible) return;
      auto const UNUSED bump = bumpFor(state);
      std::erase_if(
        state.toProcess,
        [&] (const TraceState* t) { return !t->eligible; }
      );
    }
  );
}

/*
 * PHASE 5: Pack TraceStates into size-bounded buckets.
 *
 * This phase takes the traces built in makeTraces() and packs them into buckets
 * that can be processed in parallel, subject to a maximum bucket size constraint.
 *
 * ALGORITHM:
 * ----------
 * We use a greedy bin-packing algorithm with overlap optimization:
 *
 * 1. Build ElemInfo for each unique bundle:
 *    - Frequency: how many traces contain this bundle
 *    - Weight: size in bytes
 *    - Sort by frequency (descending) to prioritize common bundles
 *
 * 2. Convert each TraceState's trace into a bitset for fast intersection:
 *    - present: bitset of all bundles in the trace
 *    - toProcess: bitset of bundles with eligible work
 *
 * 3. Greedy bucket filling:
 *    a. Pick the largest remaining trace as the "seed" for a new bucket
 *    b. Iteratively find traces that maximize overlap with current bucket:
 *       - Calculate additional weight each trace would add (trace weight - overlap)
 *       - Add traces in order of minimum additional weight
 *       - Stop when bucket exceeds maxBucketWeight and no more beneficial additions
 *    c. Repeat until all traces are assigned to buckets
 *
 * OVERLAP OPTIMIZATION:
 * ---------------------
 * The key insight is that multiple traces can share bundles in the same bucket.
 * If trace A needs bundles [1,2,3] and trace B needs [2,3,4], putting both in
 * the same bucket requires bundles [1,2,3,4] (size 4), not (size 6).
 *
 * This dramatically reduces total work while still ensuring each trace has all
 * its dependencies available in the same bucket.
 *
 * EXAMPLE:
 * --------
 * Traces:
 *   T1: [A, B, C] (100 KB)
 *   T2: [B, C, D] (100 KB)
 *   T3: [E, F] (80 KB)
 * Max bucket size: 150 KB
 *
 * Greedy packing:
 *   Bucket 1: T1 + T2 → bundles [A,B,C,D] (130 KB, overlap saved 70 KB)
 *   Bucket 2: T3 → bundles [E,F] (80 KB)
 *
 * Without overlap awareness, would need 3 buckets or split traces.
 */
std::vector<AnalysisScheduler::Bucket>
AnalysisScheduler::makeBuckets(size_t maxBucketWeight) {
  struct Bin {
    size_t idx{std::numeric_limits<size_t>::max()};
    uint64_t weight{0};
    SparseBitset<> present;
    SparseBitset<> toProcess;
    TraceState::CSet heads;
  };

  struct TraceInfo {
    TraceState* state{nullptr};
    SparseBitset<> present;
    SparseBitset<> toProcess;
    uint64_t weight{0};
    uint64_t heaviestElem{0};
    const Bin* bin{nullptr};
  };

  struct ElemInfo {
    SString name;
    size_t idx{0};
    uint64_t freq{0};
    uint64_t weight{0};
  };

  std::vector<std::unique_ptr<TraceInfo>> traceInfos;
  SStringToOneT<TraceInfo*> nameToTraceInfo;
  traceInfos.reserve(traceNames.size());
  nameToTraceInfo.reserve(traceNames.size());

  std::vector<std::unique_ptr<ElemInfo>> elemInfos;
  SStringToOneT<ElemInfo*> nameToElemInfo;

  for (auto const n : traceNames) {
    auto& state = traceState.at(n);
    if (!state.eligible) continue;
    auto tinfo = std::make_unique<TraceInfo>();
    tinfo->state = &state;

    for (auto const t : state.trace) {
      auto einfo = folly::get_default(nameToElemInfo, t);
      if (!einfo) {
        auto info = std::make_unique<ElemInfo>();
        info->name = t;
        info->idx = elemInfos.size();
        auto const& r = index.m_data->bundleRefs.at(t);
        info->weight = r.id().m_size;
        einfo = info.get();
        nameToElemInfo.emplace(t, einfo);
        elemInfos.emplace_back(std::move(info));
      }
      tinfo->weight += einfo->weight;
      ++einfo->freq;
    }
    nameToTraceInfo.emplace(n, tinfo.get());
    traceInfos.emplace_back(std::move(tinfo));
  }

  std::sort(
    begin(elemInfos), end(elemInfos),
    [&] (auto const& e1, auto const& e2) {
      if (e1->freq < e2->freq) return false;
      if (e1->freq > e2->freq) return true;
      if (e1->weight < e2->weight) return false;
      if (e1->weight > e2->weight) return true;
      return e1->idx < e2->idx;
    }
  );

  for (size_t i = 0, size = elemInfos.size(); i < size; ++i) {
    elemInfos[i]->idx = i;
  }

  parallel::for_each(
    traceInfos,
    [&] (auto& info) {
      for (auto const t : info->state->trace) {
        info->present.add(nameToElemInfo.at(t)->idx);
      }
      for (auto const t : info->state->toProcess) {
        info->toProcess.add(nameToElemInfo.at(t->name)->idx);
      }
      assertx(info->toProcess.isSubsetOf(info->present));

      info->state->trace.clear();
      info->state->toProcess.clear();

      info->state->trace.shrink_to_fit();
      info->state->toProcess.shrink_to_fit();
    }
  );

  std::vector<std::unique_ptr<Bin>> bins;

  std::vector<TraceInfo*> worklist;
  worklist.reserve(traceInfos.size());
  for (auto& i : traceInfos) worklist.emplace_back(i.get());

  parallel::thread_pool threadPool;

  auto usedSlowPath = false;

  // Bin-packing: assign traces to size-bounded bins, sharing
  // overlapping elements to minimize total bin weight. Two
  // strategies depending on trace count:
  //
  // Fast path (> kFastPathThreshold traces): O(N log N). Sort
  // traces by their heaviest element to cluster traces that likely
  // share dependencies. Then greedily assign each trace to the
  // best-fit bin among the last K open bins (marginal cost =
  // trace weight minus shared elements). Falls back to a new bin
  // if no overlap is found.
  //
  // Slow path (≤ kFastPathThreshold traces): O(N² × k). Pick the
  // heaviest unassigned trace as a bin seed, then repeatedly scan
  // all remaining traces to find the one with the lowest marginal
  // cost to add, until the bin is full. Produces better packing
  // but doesn't scale.
  static constexpr size_t kFastPathThreshold = 50000;
  static constexpr size_t kOpenBins = 32;
  if (worklist.size() > kFastPathThreshold) {
    // Compute each trace's heaviest element for locality sorting.
    // Traces sharing the same dominant element tend to overlap.
    parallel::for_each(
      traceInfos,
      [&] (auto& info) {
        uint64_t heaviestWeight = 0;
        info->present.forEach([&] (uint64_t e) {
          if (elemInfos[e]->weight > heaviestWeight) {
            heaviestWeight = elemInfos[e]->weight;
            info->heaviestElem = e;
          }
        });
      }
    );

    // Sort by heaviest element (clusters similar traces), then by
    // weight descending within each cluster.
    std::sort(
      begin(worklist), end(worklist),
      [&] (const TraceInfo* i1, const TraceInfo* i2) {
        if (i1->heaviestElem < i2->heaviestElem) return true;
        if (i1->heaviestElem > i2->heaviestElem) return false;
        if (i1->weight > i2->weight) return true;
        if (i1->weight < i2->weight) return false;
        return false;
      }
    );

    for (auto info : worklist) {
      // Try the last K open bins for best fit using marginal cost
      // (intersection-based, much cheaper than full recomputation).
      Bin* bestBin = nullptr;
      uint64_t bestMarginal = std::numeric_limits<uint64_t>::max();

      auto const start = bins.size() > kOpenBins
        ? bins.size() - kOpenBins : 0;
      for (auto i = start; i < bins.size(); ++i) {
        auto bin = bins[i].get();
        if (bin->weight >= maxBucketWeight) continue;
        auto r = info->weight;
        info->present.forEachIsect(
          bin->present,
          [&] (uint64_t e) { r -= elemInfos[e]->weight; }
        );
        if (r >= info->weight) continue; // no overlap
        if (r > 0 && bin->weight + r > maxBucketWeight) continue;
        if (r < bestMarginal) {
          bestMarginal = r;
          bestBin = bin;
        }
      }

      if (bestBin) {
        info->bin = bestBin;
        bestBin->present |= info->present;
        bestBin->toProcess |= info->toProcess;
        bestBin->weight += bestMarginal;
        bestBin->heads.emplace(info->state);
      } else {
        auto bin = std::make_unique<Bin>();
        bin->idx = bins.size();
        info->bin = bin.get();
        bin->present = info->present;
        bin->toProcess = info->toProcess;
        bin->weight = info->weight;
        bin->heads.emplace(info->state);
        bins.emplace_back(std::move(bin));
      }
    }

    worklist.clear();
  }

  // Slow path: greedy bin-packing with full overlap scanning.
  usedSlowPath = !worklist.empty();
  while (!worklist.empty()) {
    auto bin = std::make_unique<Bin>();
    bin->idx = bins.size();

    auto const it = std::max_element(
      begin(worklist),
      end(worklist),
      [&] (const TraceInfo* i1, const TraceInfo* i2) {
        if (i1->weight < i2->weight) return true;
        if (i1->weight > i2->weight) return false;
        auto const s1 = i1->present.size();
        auto const s2 = i2->present.size();
        if (s1 < s2) return true;
        if (s1 > s2) return false;
        return i1->state->idx > i2->state->idx;
      }
    );
    assertx(it != end(worklist));
    auto start = *it;
    assertx(!start->bin);
    start->bin = bin.get();
    bin->present = start->present;
    bin->toProcess = start->toProcess;
    bin->weight = start->weight;
    bin->heads.emplace(start->state);

    while (true) {
      auto weights = parallel::map(
        worklist,
        [&] (TraceInfo* info) -> std::pair<TraceInfo*, uint64_t> {
          if (info->bin) return std::make_pair(nullptr, 0);
          auto r = info->weight;
          info->present.forEachIsect(
            bin->present,
            [&] (uint64_t e) {
              assertx(e < elemInfos.size());
              assertx(r >= elemInfos[e]->weight);
              r -= elemInfos[e]->weight;
            }
          );
          if (r >= info->weight) return std::make_pair(nullptr, 0);
          return std::make_pair(info, r);
        },
        &threadPool
      );

      std::sort(
        begin(weights), end(weights),
        [&] (auto const& p1, auto const& p2) {
          if (!p1.first) return false;
          if (!p2.first) return true;
          if (p1.second < p2.second) return true;
          if (p1.second > p2.second) return false;
          if (p1.first->weight < p2.first->weight) return false;
          if (p1.first->weight > p2.first->weight) return true;
          return p1.first->state->idx < p2.first->state->idx;
        }
      );

      auto added = false;
      auto hitLimit = false;

      for (auto const& [info, r] : weights) {
        if (!info) break;
        assertx(r < info->weight);
        if (r > 0 && bin->weight >= maxBucketWeight) {
          hitLimit = true;
          break;
        }
        assertx(!info->bin);
        info->bin = bin.get();
        assertx(info->toProcess.isSubsetOf(info->present));

        bin->present |= info->present;
        bin->toProcess |= info->toProcess;
        bin->weight += r;
        bin->heads.emplace(info->state);
        added |= (r > 0);
      }

      bin->weight = 0;
      bin->present.forEach(
        [&] (uint64_t e) {
          assertx(e < elemInfos.size());
          bin->weight += elemInfos[e]->weight;
        }
      );

      if (!hitLimit || !added) break;
    }

    std::erase_if(
      worklist,
      [&] (const TraceInfo* b) { return (bool)b->bin; }
    );
    bins.emplace_back(std::move(bin));
  }

  std::sort(
    begin(bins), end(bins),
    [&] (auto const& b1, auto const& b2) {
      if (b1->weight < b2->weight) return true;
      if (b1->weight > b2->weight) return false;
      return b1->idx < b2->idx;
    }
  );

  // Skip the merge pass if we used the fast path — it's O(bins²)
  // and the bins are already right-sized.
  if (usedSlowPath) {
    assertx(!bins.empty());
    for (size_t i = 0, size = bins.size(); i < size; ++i) {
      auto& bin = *bins[i];
      assertx(bin.weight > 0);
      if (bin.weight >= maxBucketWeight) break;

      for (size_t j = bins.size(); (j-1) > i; --j) {
        auto& other = *bins[j-1];
        assertx(&other != &bin);
        assertx(other.weight > 0);
        if (other.weight >= maxBucketWeight) continue;

        auto r = bin.weight;
        bin.present.forEachIsect(
          other.present,
          [&] (uint64_t e) {
            assertx(e < elemInfos.size());
            assertx(r >= elemInfos[e]->weight);
            r -= elemInfos[e]->weight;
          }
        );
        if (other.weight + r > maxBucketWeight) continue;

        bin.weight = 0;
        other.present |= bin.present;
        other.toProcess |= bin.toProcess;
        other.weight += r;
        other.heads.insert(begin(bin.heads), end(bin.heads));
        break;
      }
    }
  }

  // Remove any empty bins and sort by weight (largest first)
  std::erase_if(bins, [] (auto const& bin) { return !bin->weight; });
  std::sort(
    begin(bins), end(bins),
    [] (auto const& b1, auto const& b2) {
      if (b1->weight < b2->weight) return false;
      if (b1->weight > b2->weight) return true;
      return b1->idx < b2->idx;
    }
  );

  // Convert Bins to Buckets, categorizing bundles into the three types:
  // - reportBundles: "head" TraceStates (entities that need results reported)
  // - noReportBundles: TraceStates in toProcess but not heads (analyzed speculatively)
  // - pureDepBundles: TraceStates in present but not toProcess (not analyzed, info only)
  auto const buckets = parallel::map(
    bins,
    [&] (auto const& bin) {
      assertx(bin->weight > 0);
      Bucket bucket;

      TSStringSet badClasses;
      FSStringSet badFuncs;
      SStringSet badConstants;

      assertx(bin->toProcess.isSubsetOf(bin->present));

      bin->present.forEach(
        [&] (uint64_t e) {
          assertx(e < elemInfos.size());
          if (bin->toProcess.contains(e)) return;
          bucket.pureDepBundles.emplace_back(elemInfos[e]->name);
        }
      );
      bin->toProcess.forEach(
        [&] (uint64_t e) {
          assertx(e < elemInfos.size());
          assertx(bin->present.contains(e));
          auto const name = elemInfos[e]->name;
          auto const& info = *nameToTraceInfo.at(name);
          auto const& state = *info.state;
          assertx(state.eligible);

          badClasses.insert(begin(state.badClasses), end(state.badClasses));
          badFuncs.insert(begin(state.badFuncs), end(state.badFuncs));
          badConstants.insert(begin(state.badConstants), end(state.badConstants));

          if (bin->heads.contains(&state)) return;
          bucket.noReportBundles.emplace_back(name);
          assertx(info.toProcess.isSubsetOf(info.present));
        }
      );
      for (auto const h : bin->heads) {
        assertx(h->eligible);
        if constexpr (debug) {
          auto const info = nameToElemInfo.at(h->name);
          always_assert(info->idx < elemInfos.size());
          always_assert(bin->present.contains(info->idx));
          always_assert(bin->toProcess.contains(info->idx));
        }
        bucket.reportBundles.emplace_back(h->name);
      }

      bucket.badClasses.insert(
        end(bucket.badClasses), begin(badClasses), end(badClasses)
      );
      bucket.badFuncs.insert(
        end(bucket.badFuncs), begin(badFuncs), end(badFuncs)
      );
      bucket.badConstants.insert(
        end(bucket.badConstants), begin(badConstants), end(badConstants)
      );

      std::sort(
        begin(bucket.reportBundles),
        end(bucket.reportBundles),
        string_data_lt{}
      );
      std::sort(
        begin(bucket.noReportBundles),
        end(bucket.noReportBundles),
        string_data_lt{}
      );
      std::sort(
        begin(bucket.pureDepBundles),
        end(bucket.pureDepBundles),
        string_data_lt{}
      );
      std::sort(
        begin(bucket.badClasses),
        end(bucket.badClasses),
        string_data_lt_type{}
      );
      std::sort(
        begin(bucket.badFuncs),
        end(bucket.badFuncs),
        string_data_lt_func{}
      );
      std::sort(
        begin(bucket.badConstants),
        end(bucket.badConstants),
        string_data_lt{}
      );

      bucket.reportBundles.shrink_to_fit();
      bucket.noReportBundles.shrink_to_fit();
      bucket.pureDepBundles.shrink_to_fit();
      bucket.badClasses.shrink_to_fit();
      bucket.badFuncs.shrink_to_fit();
      bucket.badConstants.shrink_to_fit();
      return bucket;
    }
  );

  parallel::for_each(
    traceNames,
    [&] (SString name) {
      auto& state = traceState.at(name);
      if (!state.eligible) return;
      state.badClasses.clear();
      state.badFuncs.clear();
      state.badConstants.clear();
      state.badClasses.shrink_to_fit();
      state.badFuncs.shrink_to_fit();
      state.badConstants.shrink_to_fit();
    }
  );

  return buckets;
}

/*
 * Helper for makeInputs(): Determine which specific DepStates need to be
 * processed in this bucket.
 *
 * Not every entity in a bundle needs to be analyzed - we only process entities
 * that are:
 * 1. In a reportBundle (primary work items), OR
 * 2. In a noReportBundle AND are transitive dependencies of (1)
 *
 * This function starts from reportBundle DepStates and follows their dependency
 * chains (within the bundles present in this bucket) to find all DepStates that
 * need processing.
 *
 * Returns: Set of DepStates to actively analyze in this bucket
 */
AnalysisScheduler::DepState::CSet
AnalysisScheduler::findToProcess(const Bucket& bucket) const {
  struct Visit {
    explicit Visit(const AnalysisScheduler& t) : thiz{t} {}

    void onCls(SString n) const {
      auto const state = folly::get_ptr(thiz.classState, n);
      if (!state) return;
      enqueue(state->depState, thiz.index.m_data->classToBundle.at(n));
    }
    void onFunc(SString n) const {
      auto const state = folly::get_ptr(thiz.funcState, n);
      if (!state) return;
      enqueue(state->depState, thiz.index.m_data->funcToBundle.at(n));
    }
    void onUnit(SString n) const {
      auto const state = folly::get_ptr(thiz.unitState, n);
      if (!state) return;
      enqueue(state->depState, thiz.index.m_data->unitToBundle.at(n));
    }
    void onBadCls(SString) const { always_assert(false); }
    void onBadFunc(SString) const { always_assert(false); }
    void onBadConstant(SString) const { always_assert(false); }

    void enqueue(const DepState& state, SString bundle) const {
      if (!state.eligible || !relevant.contains(bundle)) return;
      if (!seen.emplace(&state).second) return;
      worklist.push(&state);
    }

    const AnalysisScheduler& thiz;
    mutable DepState::CSet seen;
    mutable std::stack<const DepState*> worklist;
    mutable SStringSet relevant;
  };
  Visit visit{*this};

  for (auto const b : bucket.reportBundles) {
    auto const state = folly::get_ptr(traceState, b);
    if (!state) continue;
    for (auto const d : state->depStates) {
      if (!d->eligible) continue;
      always_assert(visit.seen.emplace(d).second);
      visit.worklist.push(d);
    }
    visit.relevant.emplace(b);
  }
  visit.relevant.insert(
    begin(bucket.noReportBundles),
    end(bucket.noReportBundles)
  );
  visit.relevant.insert(
    begin(bucket.pureDepBundles),
    end(bucket.pureDepBundles)
  );

  while (!visit.worklist.empty()) {
    auto const d = visit.worklist.top();
    visit.worklist.pop();
    visitDeps(*d, false, visit);
  }

  return visit.seen;
}

/*
 * Helper for makeInputs(): Determine which bundles from the bucket are actually
 * needed for the specific DepStates being processed.
 *
 * A bucket may contain many bundles (from trace expansion), but not all are
 * necessarily dependencies of the work items being processed. This function
 * identifies the subset of bundles that are actually required.
 *
 * Starting from the toProcess DepStates (determined by findToProcess()), we
 * follow their dependency chains to find which bundles they actually reference.
 * Only these bundles need to be loaded for the analysis job.
 *
 * Returns: Set of bundle names that are dependencies of toProcess items
 */
SStringSet
AnalysisScheduler::findRelevantBundles(const DepState::CSet& toProcess,
                                       const Bucket& bucket) const {
  struct Visit {
    explicit Visit(const AnalysisScheduler& t) : thiz{t} {}

    void onCls(SString n) const {
      relevant.emplace(thiz.index.m_data->classToBundle.at(n));
    }
    void onFunc(SString n) const {
      relevant.emplace(thiz.index.m_data->funcToBundle.at(n));
    }
    void onUnit(SString n) const {
      relevant.emplace(thiz.index.m_data->unitToBundle.at(n));
    }
    void onBadCls(SString) const {}
    void onBadFunc(SString) const {}
    void onBadConstant(SString) const {}

    const AnalysisScheduler& thiz;
    mutable SStringSet relevant;
  };
  Visit visit{*this};

  for (auto const d : toProcess) visitDeps(*d, true, visit);
  return visit.relevant;
}

/*
 * PHASE 6: Transform Buckets into AnalysisInputs.
 *
 * Takes the buckets produced by makeBuckets() and converts them into
 * AnalysisInput objects that can be dispatched as jobs.
 *
 * KEY OPERATIONS:
 * ===============
 *
 * 1. Refine bundle categorization:
 *    - Uses findToProcess() to determine exactly which DepStates need analysis
 *    - Uses findRelevantBundles() to find which bundles are actually needed
 *    - Recategorizes bundles based on actual usage (a bundle might be in the
 *      bucket but not actually needed by any work items)
 *
 * 2. Add mandatory dependencies:
 *    - Special built-in functions (e.g., array builtins)
 *    - Core classes (Awaitable, Traversable)
 *    - Classes/units required by processed entities
 *
 * 3. Build metadata for the job:
 *    - List of classes, funcs, units to process
 *    - Dependency information for each entity
 *    - "Bad" (missing) entities
 *    - Interface slot mapping
 *
 * 4. Assign authoritative buckets:
 *    - Each DepState with toSchedule=true gets assigned to exactly one
 *      bucket as its "authoritative" bucket (where results will be reported)
 *    - Other buckets may analyze it speculatively but won't report results
 *
 * BUNDLE RECATEGORIZATION:
 * ========================
 * A bundle's role can be refined from what makeBuckets() determined:
 *
 * - reportBundle → stays reportBundle (contains authoritative work)
 * - noReportBundle → might become pureDepBundle if none of its entities
 *   are in the toProcess set for this bucket
 * - pureDepBundle → stays pureDepBundle (unchanged)
 *
 * This ensures each job only analyzes what's necessary, minimizing redundant work.
 */
std::vector<AnalysisInput>
AnalysisScheduler::makeInputs(const std::vector<Bucket>& buckets,
                              Mode mode) {
  auto const& i = *index.m_data;

  auto const addMandatoryBundle = [&] (AnalysisInput& input,
                                       SString from,
                                       auto const& map,
                                       SStringSet& added) {
    auto const b = folly::get_default(map, from);
    always_assert(b);
    if (!added.emplace(b).second) return;
    input.noReportBundles.emplace_back(
      i.bundleRefs.at(b).template cast<AnalysisIndexBundle>()
    );
    input.meta.bundleNames.emplace_back(b);
  };

  auto const addMandatoryClass = [&] (AnalysisInput& input,
                                      SString cls,
                                      SStringSet& added) {
    assertx(IMPLIES(is_closure_name(cls), i.closureToFunc.contains(cls)));
    assertx(!i.typeAliasToUnit.contains(cls));
    auto const u = folly::get_default(i.classToUnit, cls);
    always_assert(u);
    addMandatoryBundle(input, u, i.unitToBundle, added);
    addMandatoryBundle(input, cls, i.classToBundle, added);
  };

  auto const addMandatoryFunc = [&] (AnalysisInput& input,
                                     SString func,
                                     SStringSet& added) {
    auto const u = folly::get_default(i.funcToUnit, func);
    always_assert(u);
    addMandatoryBundle(input, u, i.unitToBundle, added);
    addMandatoryBundle(input, func, i.funcToBundle, added);
    auto const& closures = folly::get_default(i.funcToClosures, func);
    for (auto const clo : closures) addMandatoryClass(input, clo, added);
  };

  auto const addMandatory = [&] (AnalysisInput& input, SStringSet& added) {
    for (auto const f : special_builtins()) addMandatoryFunc(input, f, added);
    addMandatoryClass(input, s_Awaitable.get(), added);
    addMandatoryClass(input, s_Traversable.get(), added);
  };

  auto const addMandatoryUnit = [&] (AnalysisInput& input,
                                     SString unit,
                                     SStringSet& added) {
    addMandatoryBundle(input, unit, i.unitToBundle, added);
  };

  return parallel::gen(
    buckets.size(),
    [&] (size_t idx) {
      auto const& bucket = buckets[idx];

      AnalysisInput input;
      input.meta.bucketIdx = idx;

      auto const toProcess = findToProcess(bucket);
      auto const relevant = findRelevantBundles(toProcess, bucket);

      SStringSet added;

      auto const add = [&] (SString b, auto& bundles, bool auth) {
        bundles.emplace_back(i.bundleRefs.at(b).cast<AnalysisIndexBundle>());
        input.meta.bundleNames.emplace_back(b);
        always_assert(added.emplace(b).second);

        auto const state = folly::get_ptr(traceState, b);
        if (!state) return;

        assertx(!state->depStates.empty());
        for (auto const d : state->depStates) {
          if (!d->eligible || !toProcess.contains(d)) continue;

          if (auth) {
            assertx(!d->authBucket);
            d->authBucket = idx;
          }

          if (d->toSchedule) {
            switch (d->kind) {
              case DepState::Func:
                input.meta.startFunc.emplace(d->name);
                break;
              case DepState::Class:
                input.meta.startCls.emplace(d->name);
                break;
              case DepState::Unit:
                input.meta.startUnit.emplace(d->name);
                break;
            }
          } else {
            switch (d->kind) {
              case DepState::Func:
                input.meta.funcDeps.emplace(d->name, d->deps);
                break;
              case DepState::Class:
                input.meta.classDeps.emplace(d->name, d->deps);
                break;
              case DepState::Unit:
                input.meta.unitDeps.emplace(d->name, d->deps);
                break;
            }
          }
        }
      };

      for (auto const b : bucket.reportBundles) {
        assertx(relevant.contains(b));
        add(b, input.reportBundles, true);
      }
      for (auto const b : bucket.noReportBundles) {
        if (!relevant.contains(b)) continue;
        add(b, input.noReportBundles, false);
      }
      for (auto const b : bucket.pureDepBundles) {
        if (!relevant.contains(b)) continue;
        input.noReportBundles.emplace_back(
          i.bundleRefs.at(b).cast<AnalysisIndexBundle>()
        );
        input.meta.bundleNames.emplace_back(b);
        always_assert(added.emplace(b).second);
      }

      addMandatory(input, added);

      input.meta.badClasses.insert(
        begin(bucket.badClasses),
        end(bucket.badClasses)
      );
      input.meta.badFuncs.insert(
        begin(bucket.badFuncs),
        end(bucket.badFuncs)
      );
      input.meta.badConstants.insert(
        begin(bucket.badConstants),
        end(bucket.badConstants)
      );

      assertx(!input.reportBundles.empty());
      assertx(!input.meta.bundleNames.empty());
      input.m_key = input.meta.bundleNames.front();

      if (mode != Mode::Final) return input;

      for (auto const b : bucket.reportBundles) {
        auto const state = folly::get_ptr(traceState, b);
        if (!state) continue;
        for (auto const d : state->depStates) {
          switch (d->kind) {
            case DepState::Class: {
              if (is_closure_name(d->name)) break;
              auto const slot = folly::get_default(
                index.m_data->ifaceSlotMap,
                d->name,
                kInvalidSlot
              );
              if (slot == kInvalidSlot) break;
              input.meta.ifaceSlotMap.emplace(d->name, slot);
              break;
            }
            case DepState::Unit: {
              auto const orig =
                folly::get_ptr(index.m_data->unitToOriginalUnits, d->name);
              if (!orig) break;
              std::vector<SString> sorted{begin(*orig), end(*orig)};
              std::sort(begin(sorted), end(sorted), string_data_lt{});
              for (auto const o : sorted) addMandatoryUnit(input, o, added);
              break;
            }
            case DepState::Func:
              break;
          }
        }
      }
      return input;
    }
  );
}

// Sixth pass: Calculate BucketSets for each TraceSet. This will
// determine how different items can utilize information from another.
void AnalysisScheduler::calcBucketSets(std::vector<AnalysisInput>& inputs) {
  struct Shards {
    struct Shard {
      SStringToOneT<BucketSet> presentBundles;
      TSStringToOneT<BucketSet> badClasses;
      FSStringToOneT<BucketSet> badFuncs;
      SStringToOneT<BucketSet> badConstants;

      std::mutex lock;
    };

    struct Lock {
      explicit Lock(Shard& s): s{&s} { s.lock.lock(); }
      Lock(const Lock&) = delete;
      Lock(Lock&&) = default;
      Lock& operator=(const Lock&) = delete;
      Lock& operator=(Lock&&) = default;
      ~Lock() { s->lock.unlock(); }
      Shard* s;
    };

    Lock lock(SString n) {
      auto& shard = shards[n->hashStatic() % shards.size()];
      return Lock{shard};
    }

    const Shard& get(SString n) const {
      return shards[n->hashStatic() % shards.size()];
    }

    std::array<Shard, 4096> shards;
  };
  Shards shards;

  parallel::gen(
    inputs.size(),
    [&] (size_t bucketIdx) {
      auto& input = inputs[bucketIdx];
      for (auto const n : input.meta.bundleNames) {
        auto const l = shards.lock(n);
        l.s->presentBundles[n].emplace(bucketIdx);
      }

      for (auto const c : input.meta.badClasses) {
        auto const l = shards.lock(c);
        l.s->badClasses[c].emplace(bucketIdx);
      }
      for (auto const f : input.meta.badFuncs) {
        auto const l = shards.lock(f);
        l.s->badFuncs[f].emplace(bucketIdx);
      }
      for (auto const c : input.meta.badConstants) {
        auto const l = shards.lock(c);
        l.s->badConstants[c].emplace(bucketIdx);
      }

      return nullptr;
    }
  );

  parallel::for_each(
    traceNames,
    [&] (SString n) {
      auto& state = traceState.at(n);
      assertx(state.present.empty());
      auto const p = folly::get_ptr(shards.get(n).presentBundles, n);
      if (!p) return;
      state.present = std::move(*p);
    }
  );

  for (auto const& shard : shards.shards) {
    for (auto& [n, b] : shard.presentBundles) {
      if (traceState.contains(n)) continue;
      untracked.untrackedBundles.emplace(n, std::move(b));
    }

    for (auto& [n, b] : shard.badFuncs) {
      untracked.badFuncs.emplace(n, std::move(b));
    }
    for (auto& [n, b] : shard.badClasses) {
      untracked.badClasses.emplace(n, std::move(b));
    }
    for (auto& [n, b] : shard.badConstants) {
      untracked.badConstants.emplace(n, std::move(b));
    }
  }
}

// Seventh pass: Strictly debug. Check various invariants.
void AnalysisScheduler::checkInputInvariants(
  const std::vector<AnalysisInput>& inputs
) {
  if (!debug) return;

  SStringToOneT<size_t> allReportBundles;

  for (auto const& i : inputs) {
    always_assert_flog(
      !i.reportBundles.empty(),
      "Bucket {} has empty report set!",
      i.meta.bucketIdx
    );

    always_assert_flog(
      i.meta.bucketIdx < inputs.size(),
      "Bucket {} has an invalid index! ({})",
      i.meta.bucketIdx, inputs.size()
    );

    always_assert_flog(
      i.meta.bundleNames.size() ==
      i.reportBundles.size() + i.noReportBundles.size(),
      "Bucket {} has mismatched bundle names!",
      i.meta.bucketIdx
    );

    SStringSet reportBundles;
    SStringSet noReportBundles;
    for (size_t idx = 0, size = i.reportBundles.size(); idx < size; ++idx) {
      auto const name = i.meta.bundleNames[idx];
      always_assert_flog(
        reportBundles.emplace(name).second,
        "Bundle {} appears twice in report set for bucket {}!",
        name, i.meta.bucketIdx
      );
    }
    for (size_t idx = 0, size = i.noReportBundles.size(); idx < size; ++idx) {
      auto const name = i.meta.bundleNames[i.reportBundles.size() + idx];
      always_assert_flog(
        noReportBundles.emplace(name).second,
        "Bundle {} appears twice in no-report set for bucket {}!",
        name, i.meta.bucketIdx
      );
    }

    for (auto const n : reportBundles) {
      always_assert_flog(
        !noReportBundles.contains(n),
        "Bundle {} appears in both sets for bucket {}!",
        n, i.meta.bucketIdx
      );

      auto const [it, e] = allReportBundles.try_emplace(n, i.meta.bucketIdx);
      always_assert_flog(
        e,
        "Bundle {} is in report set for both bucket {} and {}!",
        n, it->second, i.meta.bucketIdx
      );
    }

    SStringSet startOrDepBundles;

    auto const checkStart = [&] (const char* type,
                                 auto const& set,
                                 auto const& toBundle,
                                 auto const& deps,
                                 auto const& toState) {
      for (auto const n : set) {
        auto const bundle = folly::get_default(toBundle, n);
        always_assert_flog(
          bundle,
          "{} {} is on start-set for bucket {}, but has no bundle!",
          type, n, i.meta.bucketIdx
        );

        always_assert_flog(
          reportBundles.contains(bundle) || noReportBundles.contains(bundle),
          "{} {} is on start-set for bucket {}, "
          "but bundle {} is not on input!",
          type, n, i.meta.bucketIdx, bundle
        );
        startOrDepBundles.emplace(bundle);

        always_assert_flog(
          !deps.contains(n),
          "{} {} is on both start-set and dep-set for bucket {}!",
          type, n, i.meta.bucketIdx
        );

        auto const state = folly::get_ptr(toState, n);
        always_assert_flog(
          state,
          "{} {} is on start-set for bucket {}, but has no state!",
          type, n, i.meta.bucketIdx
        );
        always_assert_flog(
          state->depState.eligible && state->depState.toSchedule,
          "{} {} is on start-set for bucket {}, but is not scheduled!",
          type, n, i.meta.bucketIdx
        );

        auto const tstate = folly::get_ptr(traceState, bundle);
        always_assert_flog(
          tstate,
          "{} {} is on start-set for bucket {}, "
          "but bundle {} has no state!",
          type, n, i.meta.bucketIdx, bundle
        );
        always_assert_flog(
          tstate->eligible,
          "{} {} is on start-set for bucket {}, "
          "but bundle {} is not eligible!",
          type, n, i.meta.bucketIdx, bundle
        );
        always_assert_flog(
          std::find(
            begin(tstate->depStates), end(tstate->depStates),
            &state->depState
          ) != end(tstate->depStates),
          "{} {} is on start-set for bucket {}, "
          "but bundle {} doesn't have correct dep-state!",
          type, n, i.meta.bucketIdx, bundle
        );
      }
    };
    checkStart(
      "Class", i.meta.startCls, index.m_data->classToBundle,
      i.meta.classDeps, classState
    );
    checkStart(
      "Func", i.meta.startFunc, index.m_data->funcToBundle,
      i.meta.funcDeps, funcState
    );
    checkStart(
      "Unit", i.meta.startUnit, index.m_data->unitToBundle,
      i.meta.unitDeps, unitState
    );

    auto const checkDep = [&] (const char* type,
                               auto const& set,
                               auto const& toBundle,
                               auto const& starts,
                               auto const& toState) {
      for (auto const& [n, _] : set) {
        auto const bundle = folly::get_default(toBundle, n);
        always_assert_flog(
          bundle,
          "{} {} is on dep-set for bucket {}, but has no bundle!",
          type, n, i.meta.bucketIdx
        );

        always_assert_flog(
          reportBundles.contains(bundle) || noReportBundles.contains(bundle),
          "{} {} is on dep-set for bucket {}, "
          "but bundle {} is not on input!",
          type, n, i.meta.bucketIdx, bundle
        );
        startOrDepBundles.emplace(bundle);

        always_assert_flog(
          !starts.contains(n),
          "{} {} is on both start-set and dep-set for bucket {}!",
          type, n, i.meta.bucketIdx
        );

        auto const state = folly::get_ptr(toState, n);
        always_assert_flog(
          state,
          "{} {} is on dep-set for bucket {}, but has no state!",
          type, n, i.meta.bucketIdx
        );
        always_assert_flog(
          state->depState.eligible && !state->depState.toSchedule,
          "{} {} is on dep-set for bucket {}, but is scheduled!",
          type, n, i.meta.bucketIdx
        );

        auto const tstate = folly::get_ptr(traceState, bundle);
        always_assert_flog(
          tstate,
          "{} {} is on dep-set for bucket {}, "
          "but bundle {} has no state!",
          type, n, i.meta.bucketIdx, bundle
        );
        always_assert_flog(
          tstate->eligible,
          "{} {} is on dep-set for bucket {}, "
          "but bundle {} is not eligible!",
          type, n, i.meta.bucketIdx, bundle
        );
        always_assert_flog(
          std::find(
            begin(tstate->depStates), end(tstate->depStates),
            &state->depState
          ) != end(tstate->depStates),
          "{} {} is on dep-set for bucket {}, "
          "but bundle {} doesn't have correct dep-state!",
          type, n, i.meta.bucketIdx, bundle
        );
      }
    };
    checkDep(
      "Class", i.meta.classDeps, index.m_data->classToBundle,
      i.meta.startCls, classState
    );
    checkDep(
      "Func", i.meta.funcDeps, index.m_data->funcToBundle,
      i.meta.startFunc, funcState
    );
    checkDep(
      "Unit", i.meta.unitDeps, index.m_data->unitToBundle,
      i.meta.startUnit, unitState
    );

    auto const checkBad = [&] (const char* type,
                               auto const& set,
                               auto const& toBundle,
                               auto const& start,
                               auto const& deps,
                               auto const& toState) {
      for (auto const n : set) {
        always_assert_flog(
          !toBundle.contains(n),
          "{} {} is marked as bad on bucket {}, yet exists!",
          type, n, i.meta.bucketIdx
        );
        always_assert_flog(
          !start.contains(n) && !deps.contains(n),
          "{} {} is marked as bad on bucket {}, yet is on start/dep set!",
          type, n, i.meta.bucketIdx
        );
        always_assert_flog(
          !toState.contains(n),
          "{} {} is marked as bad on bucket {}, yet has state!",
          type, n, i.meta.bucketIdx
        );
      }
    };
    checkBad(
      "Class", i.meta.badClasses, index.m_data->classToBundle,
      i.meta.startCls, i.meta.classDeps, classState
    );
    checkBad(
      "Func", i.meta.badFuncs, index.m_data->funcToBundle,
      i.meta.startFunc, i.meta.funcDeps, funcState
    );

    for (auto const n : i.meta.badConstants) {
      always_assert_flog(
        !index.m_data->constantToUnit.contains(n),
        "Constant {} is marked as bad on bucket {}, yet exists!",
        n, i.meta.bucketIdx
      );
    }

    for (auto const bundle : reportBundles) {
      always_assert_flog(
        startOrDepBundles.contains(bundle),
        "Bundle {} on bucket {} is on report-list, "
        "but nothing is assigned to be processed!",
        bundle, i.meta.bucketIdx
      );
    }
  }
}

// Group the work that needs to run into buckets of the given size.
/*
 * Main scheduling entry point.
 *
 * Orchestrates all phases of the scheduling algorithm to transform changed
 * entities and their dependencies into optimally-packed work buckets.
 *
 * INPUTS:
 * - mode: Analysis mode (e.g., Constants, Final)
 * - maxTraceWeight: Maximum total bytes for a trace (limits speculative work)
 * - maxTraceDepth: Maximum hops to follow in dependency chains
 * - maxBucketWeight: Maximum total bytes for a bucket (parallelism granularity)
 *
 * OUTPUTS:
 * - Vector of AnalysisInput objects, one per bucket, ready to dispatch as jobs
 *
 * ALGORITHM PHASES (see individual methods for details):
 * 1. initTraceStates()   - Reset per-round state
 * 2. findSuccs()         - Build successor graph, determine eligibility
 * 3. findAllDeps()       - Compute full dependency sets
 * 4. makeTraces()        - Build traces to short-circuit dependency chains
 * 5. makeBuckets()       - Pack traces into size-bounded buckets
 * 6. makeInputs()        - Transform buckets into AnalysisInput jobs
 * 7. calcBucketSets()    - Finalize bucket metadata
 * 8. checkInputInvariants() - Validate the resulting inputs
 *
 * After scheduling, totalWorkItems is reset and the round counter increments.
 */
std::vector<AnalysisInput>
AnalysisScheduler::schedule(Mode mode,
                            size_t maxTraceWeight,
                            size_t maxTraceDepth,
                            size_t maxBucketWeight) {
  FTRACE(2, "AnalysisScheduler: scheduling {} items into buckets "
         "with max size {}, using traces with max weight {} and max depth {}\n",
         workItems(), format_bytes(maxBucketWeight),
         format_bytes(maxTraceWeight), maxTraceDepth);

  sortNames();

  initTraceStates();
  findSuccs(maxTraceDepth);
  findAllDeps();
  makeTraces(maxTraceWeight, maxTraceDepth);
  auto buckets = makeBuckets(maxBucketWeight);
  auto inputs = makeInputs(buckets, mode);
  calcBucketSets(inputs);
  checkInputInvariants(inputs);

  totalWorkItems.store(0);
  FTRACE(2, "AnalysisScheduler: scheduled {} buckets\n", inputs.size());
  ++round;
  return inputs;
}

//////////////////////////////////////////////////////////////////////

}
