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
#include "hphp/hhbbc/index/analysis-index.h"
#include "hphp/hhbbc/index/internal.h"

#include "hphp/hhbbc/analyze.h"
#include "hphp/hhbbc/func-util.h"
#include "hphp/hhbbc/interp-state.h"
#include "hphp/hhbbc/optimize.h"
#include "hphp/hhbbc/unit-util.h"

namespace HPHP::HHBBC {

TRACE_SET_MOD(hhbbc_index)

//////////////////////////////////////////////////////////////////////

using namespace extern_worker;

//////////////////////////////////////////////////////////////////////

namespace {

//////////////////////////////////////////////////////////////////////

// Obtain the current (most recently pushed) context. This corresponds
// to the context currently being analyzed.
const Context& current_context(const AnalysisIndex::IndexData& index) {
  always_assert_flog(
    !index.contexts.empty(),
    "Accessing current context without any contexts active"
  );
  return index.contexts.back();
}

// Obtain the context to use for the purposes of dependency
// tracking. This is the first context pushed. This differs from
// current_context() because of inline interp. If we're inline
// interp-ing a function, we still want to attribute the dependencies
// to the context which started the inline interp.
const Context& context_for_deps(const AnalysisIndex::IndexData& index) {
  always_assert_flog(
    !index.contexts.empty(),
    "Accessing dependency context without any contexts active"
  );
  return index.contexts.front();
}

const Context& first_func_context(const AnalysisIndex::IndexData& index) {
  for (auto const& ctx : index.contexts) {
    if (!ctx.func) continue;
    assertx(context_for_deps(index).cls == ctx.cls);
    return ctx;
  }
  always_assert_flog(
    false,
    "Unable to find any active context with a function"
  );
}

//////////////////////////////////////////////////////////////////////

FuncClsUnit fc_from_context(const Context& ctx,
                            const AnalysisIndex::IndexData& index) {
  if (ctx.cls) {
    // If this is a closure, the context is the closure's declaring
    // class or function.
    if (ctx.cls->closureContextCls) {
      auto const c =
        folly::get_default(index.classes, ctx.cls->closureContextCls);
      always_assert(c);
      return c;
    }
    if (ctx.cls->closureDeclFunc) {
      auto const f = folly::get_default(index.funcs, ctx.cls->closureDeclFunc);
      always_assert(f);
      return f;
    }
    return ctx.cls;
  }
  if (ctx.func) return ctx.func;
  assertx(ctx.unit);
  return &index.index.lookup_unit(ctx.unit);
}

//////////////////////////////////////////////////////////////////////

}

//////////////////////////////////////////////////////////////////////

// Record the dependencies of all classes and functions being
// processed with an AnalysisIndex. These dependencies will ultimately
// be reported back to the master AnalysisScheduler, but will also
// drive the worklist on the local analysis job.
struct DepTracker {
  explicit DepTracker(const AnalysisIndex::IndexData& index)
    : index{index} {}

  using Type = AnalysisDeps::Type;
  using Func = AnalysisDeps::Func;
  using Class = AnalysisDeps::Class;
  using Constant = AnalysisDeps::Constant;
  using AnyClassConstant = AnalysisDeps::AnyClassConstant;
  using Property = AnalysisDeps::Property;
  using AnyProperty = AnalysisDeps::AnyProperty;

  // Register dependencies on various entities to the current
  // dependency context.

  void add(Class c, Type t = Type::Meta) {
    assertx(t != Type::None);

    auto const fc = context();
    if (index.frozen) {
      if (auto const c2 = fc.cls()) {
        if (c2->name->tsame(c.name)) return;
      }

      if (auto const DEBUG_ONLY added = deps[fc].add(c, t)) {
        FTRACE(
          2, "{} now depends on class {}{}\n",
          HHBBC::show(fc),
          displayAdded(added),
          c.name
        );
      }
    } else if (auto const cls = folly::get_default(index.classes, c.name)) {
      // Record dependency for worklist if anything can change within
      // the job.
      t &= AnalysisDeps::kValidForChanges;
      if (t != Type::None) classes[cls][fc] |= t;
    }
  }

  void add(const php::Func& f, Type t = Type::Meta) {
    assertx(t != Type::None);
    auto const fc = context();
    assertx(!fc.unit());
    if (index.frozen) {
      if (auto const c = fc.cls()) {
        if (f.cls && c->name->tsame(f.cls->name)) return;
      } else if (auto const f2 = fc.func()) {
        if (!f.cls && f2->name->fsame(f.name)) return;
      }

      if (auto const DEBUG_ONLY added = deps[fc].add(f, t)) {
        FTRACE(
          2, "{} now depends on {}{} {}\n",
          HHBBC::show(fc), displayAdded(added),
          f.cls ? "method" : "func",
          func_fullname(f)
        );
      }
    } else {
      // Record dependency for worklist if anything can change within
      // the job.
      t &= AnalysisDeps::kValidForChanges;
      if (t != Type::None) funcs[&f][fc] |= t;
    }
  }

  void add(MethRef m, Type t = Type::Meta) {
    assertx(t != Type::None);
    auto const fc = context();
    assertx(!fc.unit());
    if (index.frozen) {
      if (auto const c = fc.cls()) {
        if (c->name->tsame(m.cls)) return;
      }
      if (auto const DEBUG_ONLY added = deps[fc].add(m, t)) {
        FTRACE(2, "{} now depends on {}method {}\n",
               HHBBC::show(fc), displayAdded(added), display(m));
      }
    } else {
      // Record dependency for worklist if anything can change within
      // the job.
      t &= AnalysisDeps::kValidForChanges;
      if (t == Type::None) return;
      if (auto const p = from(m)) {
        FTRACE(2, "{} now depends on {} ({})\n",
               HHBBC::show(fc), func_fullname(*p), show(t));
        funcs[p][fc] |= t;
      }
    }
  }

  void add(Func f, Type t = Type::Meta) {
    assertx(t != Type::None);
    auto const fc = context();
    assertx(!fc.unit());
    if (index.frozen) {
      if (auto const f2 = fc.func()) {
        if (f2->name->fsame(f.name)) return;
      }
      if (auto const DEBUG_ONLY added = deps[fc].add(f, t)) {
        FTRACE(2, "{} now depends on {}func {}\n",
               HHBBC::show(fc), displayAdded(added), f.name);
      }
    } else {
      // Record dependency for worklist if anything can change within
      // the job.
      t &= AnalysisDeps::kValidForChanges;
      if (t == Type::None) return;
      if (auto const p = folly::get_default(index.funcs, f.name)) {
        funcs[p][fc] |= t;
      }
    }
  }

  void add(Property prop) {
    auto const fc = context();
    if (index.frozen) {
      if (auto const c = fc.cls()) {
        if (c->name->tsame(prop.cls)) return;
      }
      if (deps[fc].add(prop)) {
        FTRACE(2, "{} now depends on property {}::{}\n",
               HHBBC::show(fc), prop.cls, prop.prop);
      }
    } else if (auto const cls = folly::get_default(index.classes, prop.cls)) {
      for (auto const& p : cls->properties) {
        if (p.name == prop.prop) {
          properties[&p].emplace(fc);
          break;
        }
      }
    }
  }

  void add(AnyProperty prop) {
    auto const fc = context();
    if (index.frozen) {
      if (auto const c = fc.cls()) {
        if (c->name->tsame(prop.cls)) return;
      }
      if (deps[fc].add(prop)) {
        FTRACE(2, "{} now depends on any property from {}\n",
               HHBBC::show(fc), prop.cls);
      }
    } else if (auto const cls = folly::get_default(index.classes, prop.cls)) {
      anyProperties[cls].emplace(fc);
    }
  }

  void add(ConstIndex cns) {
    auto const fc = context();
    if (index.frozen) {
      if (auto const c = fc.cls()) {
        if (c->name->tsame(cns.cls)) return;
      }
      if (deps[fc].add(cns, index.inTypeCns)) {
        FTRACE(2, "{} now depends on class constant {}{}\n",
               HHBBC::show(fc), display(cns),
               index.inTypeCns ? " (in type-cns)" : "");
      }
    } else if (auto const p = from(cns)) {
      clsConstants[p].emplace(fc);
    }
  }

  void add(AnyClassConstant cns) {
    auto const fc = context();
    if (index.frozen) {
      if (auto const c = fc.cls()) {
        if (c->name->tsame(cns.name)) return;
      }
      if (deps[fc].add(cns, index.inTypeCns)) {
        FTRACE(2, "{} now depends on any class constant from {}{}\n",
               HHBBC::show(fc), cns.name,
               index.inTypeCns ? " (in type-cns)" : "");
      }
    } else if (auto const cls = folly::get_default(index.classes, cns.name)) {
      anyClsConstants[cls].emplace(fc);
    }
  }

  void add(Constant cns) {
    auto const fc = context();
    assertx(!fc.unit());
    if (index.frozen) {
      if (deps[fc].add(cns)) {
        FTRACE(2, "{} now depends on constant {}\n", HHBBC::show(fc), cns.name);
      }
    } else if (auto const p = folly::get_ptr(index.constants, cns.name)) {
      constants[p->first].emplace(fc);
    }
  }

  // Mark that the given entity has changed in some way. This not only
  // results in the change being reported back to the
  // AnalysisScheduler, but will reschedule any work locally which has
  // a dependency.

  void update(const php::Class& c, Type t) {
    if (t == Type::None) return;
    assertx(AnalysisDeps::isValidForChanges(t));
    assertx(!index.frozen);
    FTRACE(
      2, "class {} {} changed, scheduling\n",
      c.name, show(t)
    );
    changes.changed(c, t);
    schedule(folly::get_ptr(classes, &c), t);
  }

  void update(const php::Func& f, Type t) {
    if (t == Type::None) return;
    assertx(AnalysisDeps::isValidForChanges(t));
    assertx(!index.frozen);
    FTRACE(
      2, "{} {} {} changed, scheduling\n",
      f.cls ? "method" : "func",
      func_fullname(f),
      show(t)
    );
    changes.changed(f, t);
    schedule(folly::get_ptr(funcs, &f), t);
  }

  void update(const php::Const& cns, ConstIndex idx) {
    assertx(!index.frozen);
    FTRACE(2, "constant {}::{} changed, scheduling\n", idx.cls, cns.name);
    changes.changed(idx);
    schedule(folly::get_ptr(clsConstants, &cns));
    if (auto const p = folly::get_default(index.classes, idx.cls)) {
      schedule(folly::get_ptr(anyClsConstants, p));
    }
  }

  void update(const php::Class& cls, const php::Prop& prop) {
    assertx(!index.frozen);
    FTRACE(2, "property {}::{} changed, scheduling\n", cls.name, prop.name);
    changes.changed(cls, prop);
    schedule(folly::get_ptr(properties, &prop));
    schedule(folly::get_ptr(anyProperties, &cls));
  }

  void update(const php::Constant& cns) {
    assertx(!index.frozen);
    FTRACE(2, "constant {} changed, scheduling\n", cns.name);
    changes.changed(cns);
    schedule(folly::get_ptr(constants, &cns));
  }

  // Add pre-known dependencies directly.
  void preadd(FuncClsUnit fc, Func f, Type t) {
    assertx(!index.frozen);
    assertx(!fc.unit());
    if (t == Type::None) return;
    auto const p = folly::get_default(index.funcs, f.name);
    if (!p) return;
    FTRACE(2, "{} pre-depends on {}func {}\n",
           HHBBC::show(fc), displayAdded(t), f.name);
    funcs[p][fc] |= t;
  }

  void preadd(FuncClsUnit fc, MethRef m, Type t) {
    assertx(!index.frozen);
    assertx(!fc.unit());
    if (t == Type::None) return;
    auto const p = from(m);
    if (!p) return;
    FTRACE(2, "{} pre-depends on {}method {}\n",
           HHBBC::show(fc), displayAdded(t), display(m));
    funcs[p][fc] |= t;
  }

  void preadd(FuncClsUnit fc, ConstIndex cns) {
    assertx(!index.frozen);
    auto const p = from(cns);
    if (!p) return;
    FTRACE(2, "{} pre-depends on class constant from {}\n",
           HHBBC::show(fc), display(cns));
    clsConstants[p].emplace(fc);
  }

  void preadd(FuncClsUnit fc, AnyClassConstant cns) {
    assertx(!index.frozen);
    auto const p = folly::get_default(index.classes, cns.name);
    if (!p) return;
    FTRACE(2, "{} pre-depends on any class constant from {}\n",
           HHBBC::show(fc), cns.name);
    anyClsConstants[p].emplace(fc);
  }

  void preadd(FuncClsUnit fc, Constant cns) {
    assertx(!index.frozen);
    assertx(!fc.unit());
    auto const p = folly::get_ptr(index.constants, cns.name);
    if (!p) return;
    FTRACE(2, "{} pre-depends on constant {}\n", HHBBC::show(fc), cns.name);
    constants[p->first].emplace(fc);
  }

  void reset(FuncClsUnit fc) { deps.erase(fc); }

  AnalysisDeps take(FuncClsUnit fc) {
    auto it = deps.find(fc);
    if (it == end(deps)) return AnalysisDeps{};
    it->second.clean();
    return std::move(it->second);
  }

  const AnalysisDeps* get(FuncClsUnit fc) const {
    return folly::get_ptr(deps, fc);
  }

  AnalysisChangeSet& getChanges() { return changes; }
  const AnalysisChangeSet& getChanges() const { return changes; }

private:
  using Mode = AnalysisMode;

  // Return appropriate entity to attribute the dependency to. If
  // we're analyzing a function within a class, use the class. If it's
  // a top-level function, use that.
  FuncClsUnit context() const {
    return fc_from_context(context_for_deps(index), index);
  }

  const php::Func* from(MethRef m) const {
    if (auto const cls = folly::get_default(index.classes, m.cls)) {
      assertx(m.idx < cls->methods.size());
      return cls->methods[m.idx].get();
    }
    return nullptr;
  }

  const php::Const* from(ConstIndex cns) const {
    if (auto const cls = folly::get_default(index.classes, cns.cls)) {
      assertx(cns.idx < cls->constants.size());
      return &cls->constants[cns.idx];
    }
    return nullptr;
  }

  std::string display(MethRef m) const {
    if (auto const p = from(m)) return func_fullname(*p);
    return show(m);
  }

  std::string display(ConstIndex cns) const {
    if (auto const p = from(cns)) {
      return fmt::format("{}::{} ({})", p->cls->data(), p->name->data(), cns.idx);
    }
    return show(cns, AnalysisIndexAdaptor { index.index });
  }

  static std::string displayAdded(Type t) {
    auto out = show(t - Type::Meta);
    if (!out.empty()) out += fmt::format(" of ");
    return out;
  }

  using FuncClsUnitSet =
    hphp_fast_set<FuncClsUnit, FuncClsUnitHasher>;
  using FuncClsUnitToType =
    hphp_fast_map<FuncClsUnit, Type, FuncClsUnitHasher>;

  void schedule(const FuncClsUnitSet* fcs) {
    if (!fcs || fcs->empty() || index.mode == Mode::Final) return;
    TinyVector<FuncClsUnit, 4> v;
    v.insert(begin(*fcs), end(*fcs));
    addToWorklist(v);
  }

  void schedule(const FuncClsUnitToType* fcs, Type t) {
    assertx(!(t & Type::Meta));
    if (!fcs || fcs->empty() || index.mode == Mode::Final) return;
    TinyVector<FuncClsUnit, 4> v;
    for (auto const [fc, t2] : *fcs) {
      if (t & t2) v.emplace_back(fc);
    }
    addToWorklist(v);
  }

  void addToWorklist(TinyVector<FuncClsUnit, 4>& fcs) {
    assertx(index.mode != Mode::Final);
    if (fcs.empty()) return;
    std::sort(
      fcs.begin(), fcs.end(),
      [] (FuncClsUnit fc1, FuncClsUnit fc2) { return fc1.stableLT(fc2); }
    );
    Trace::Indent _;
    for (auto const fc : fcs) index.worklist.schedule(fc);
  }

  const AnalysisIndex::IndexData& index;
  AnalysisChangeSet changes;
  hphp_fast_map<FuncClsUnit, AnalysisDeps, FuncClsUnitHasher> deps;

  hphp_fast_map<const php::Class*, FuncClsUnitToType> classes;
  hphp_fast_map<const php::Func*, FuncClsUnitToType> funcs;
  hphp_fast_map<const php::Const*, FuncClsUnitSet> clsConstants;
  hphp_fast_map<const php::Constant*, FuncClsUnitSet> constants;
  hphp_fast_map<const php::Class*, FuncClsUnitSet> anyClsConstants;
  hphp_fast_map<const php::Prop*, FuncClsUnitSet> properties;
  hphp_fast_map<const php::Class*, FuncClsUnitSet> anyProperties;
};

AnalysisIndex::IndexData::IndexData(AnalysisIndex& index,
                                     AnalysisWorklist& worklist,
                                     Mode mode)
  : index{index}
  , worklist{worklist}
  , deps{std::make_unique<DepTracker>(*this)}
  , mode{mode} {}

//////////////////////////////////////////////////////////////////////

namespace {

//////////////////////////////////////////////////////////////////////

FuncInfo2& func_info(AnalysisIndex::IndexData& data, const php::Func& f) {
  assertx(f.idx < data.finfosByIdx.size());
  auto const fi = data.finfosByIdx[f.idx];
  assertx(fi->func == &f);
  return *fi;
}

const php::Func* func_from_meth_ref(const AnalysisIndex::IndexData& index,
                                    const MethRef& meth) {
  index.deps->add(AnalysisDeps::Class { meth.cls });
  auto const cls = folly::get_default(index.classes, meth.cls);
  if (!cls) {
    always_assert_flog(
      !index.badClasses.contains(meth.cls),
      "MethRef references non-existent class {}\n",
      meth.cls
    );
    return nullptr;
  }
  assertx(meth.idx < cls->methods.size());
  return cls->methods[meth.idx].get();
}

//////////////////////////////////////////////////////////////////////

bool should_retain(const FuncInfo2& finfo,
                   bool better,
                   AnalysisIndex::IndexData& index) {
  if (!index.frozen) return false;
  auto const fc = fc_from_context(context_for_deps(index), index);
  if (!index.toReport.contains(fc)) return false;
  auto const fc2 = fc_from_context(
    Context{ finfo.func->unit, finfo.func, finfo.func->cls },
    index
  );
  return fc != fc2 && (better || !index.toReport.contains(fc2));
}

bool should_retain(const ClassInfo2& cinfo,
                   bool better,
                   AnalysisIndex::IndexData& index) {
  if (!index.frozen) return false;
  auto const fc = fc_from_context(context_for_deps(index), index);
  if (!index.toReport.contains(fc)) return false;
  auto const fc2 = fc_from_context(
    Context{ cinfo.cls->unit, nullptr, cinfo.cls },
    index
  );
  return fc != fc2 && (better || !index.toReport.contains(fc2));
}

//////////////////////////////////////////////////////////////////////

RetainedInfo* retained_for_context(AnalysisIndex::IndexData& index) {
  auto const fc = fc_from_context(context_for_deps(index), index);
  if (auto const c = fc.cls()) {
    if (!c->cinfo) return nullptr;
    return &c->cinfo->retained;
  } else if (auto const f = fc.func()) {
    auto& fi = func_info(index, *f);
    return &fi.retained;
  } else {
    return nullptr;
  }
}

//////////////////////////////////////////////////////////////////////

template<typename Filter>
PropState make_unknown_propstate(const AnalysisIndex::IndexData& index,
                                 const php::Class& cls,
                                 Filter filter) {
  auto ret = PropState{};
  for (auto& prop : cls.properties) {
    if (filter(prop)) {
      auto& elem = ret[prop.name];
      elem.ty = adjust_type_for_prop(
        AnalysisIndexAdaptor { index.index },
        cls,
        &prop.typeConstraints,
        TCell
      );
      if (prop.attrs & AttrSystemInitialValue) {
        if (type(prop.val) == KindOfUninit) {
          index.deps->add(
            AnalysisDeps::Class { cls.name },
            AnalysisDeps::Type::PropInitVals
          );
        }
        auto initial = loosen_all(from_cell(prop.val));
        if (!initial.subtypeOf(BUninit)) elem.ty |= initial;
      }
      elem.tc = &prop.typeConstraints;
      elem.attrs = prop.attrs;
      elem.everModified = true;
    }
  }

  return ret;
}

//////////////////////////////////////////////////////////////////////

}

//////////////////////////////////////////////////////////////////////

bool ClassGraph::storeAuxs(AnalysisIndex::IndexData& i, bool children) const {
  assertx(i.frozen);

  auto const add = [&] (AuxClassGraphs& auxs) {
    if (children) {
      if (!auxs.newWithChildren.emplace(*this).second) return false;
      auxs.newNoChildren.erase(*this);
      return true;
    } else {
      if (auxs.newWithChildren.contains(*this)) return false;
      return auxs.newNoChildren.emplace(*this).second;
    }
  };

  // Get the current context and store this ClassGraph on it's aux
  // list.
  auto const fc = fc_from_context(context_for_deps(i), i);
  if (auto const c = fc.cls()) {
    if (!c->cinfo) return false;
    if (c->cinfo == cinfo2()) return true;
    if (add(c->cinfo->auxClassGraphs)) {
      FTRACE(
        2, "{} now stores {} as an auxiliary ClassGraph{}\n",
        c->name, name(),
        children ? " (with children)" : ""
      );
    }
    return true;
  } else if (auto const f = fc.func()) {
    auto& fi = func_info(i, *f);
    if (!fi.auxClassGraphs) {
      fi.auxClassGraphs = std::make_unique<AuxClassGraphs>();
    }
    if (add(*fi.auxClassGraphs)) {
      FTRACE(
        2, "{} now stores {} as an auxiliary ClassGraph{}\n",
        f->name, name(),
        children ? " (with children)" : ""
      );
    }
    return true;
  }

  return false;
}

bool ClassGraph::onAuxs(AnalysisIndex::IndexData& i,
                        bool children,
                        bool regOnly) const {
  assertx(IMPLIES(!children, !regOnly));

  // Check if this ClassGraph is on the current context's aux set *or*
  // if it is implied by another ClassGraph on the aux set (for
  // example, if this ClassGraph is a parent of a ClassGraph already
  // present).
  auto const check = [&] (const AuxClassGraphs& auxs, Node* target) {
    assertx(!target || !target->isMissing());

    if (target == this_) return true;
    // Check for direct membership first
    if (auxs.withChildren.contains(*this)) return true;
    if (!children && auxs.noChildren.contains(*this)) return true;
    if (this_->isMissing()) return false;

    // Check if any parents of this Node are on the set.
    auto const a = forEachParent(
      *this_,
      [&] (Node& p) {
        if (target != &p && !auxs.withChildren.contains(ClassGraph { &p })) {
          return Action::Continue;
        }
        return p.hasCompleteChildren()
          ? Action::Stop
          : Action::Skip;
      }
    );
    if (a == Action::Stop) return true;

    if (children) {
      if (!this_->hasCompleteChildren()) return false;

      NodeMap<bool> parents;
      parents[this_] = false;

      Optional<bool> all;
      Optional<bool> allReg;
      forEachChild(
        *this_,
        [&] (Node& c) {
          if (&c == this_) return Action::Continue;
          auto const any = foldParentsImpl(
            c,
            [&] (Node& p) {
              if (target == &p) return true;
              if (!auxs.withChildren.contains(ClassGraph{ &p })) return false;
              assertx(p.hasCompleteChildren() || p.isConservative());
              return p.hasCompleteChildren();
            },
            [&] { return false; },
            parents,
            true
          );
          all = all.value_or(true) && any;
          if (c.isRegular()) allReg = allReg.value_or(true) && any;
          if (allReg && !*allReg) return Action::Stop;
          if (!regOnly && !*all) return Action::Stop;
          return (!regOnly || c.isRegular())
            ? Action::Skip
            : Action::Continue;
        }
      );
      if (all.value_or(false)) return true;
      return regOnly && allReg.value_or(false);
    }

    {
      TLNodeIdxSet visited;
      for (auto const n : auxs.noChildren) {
        if (n.this_->isMissing()) continue;
        if (findParent(*n.this_, *this_, *visited)) return true;
      }
      for (auto const n : auxs.withChildren) {
        if (n.this_->isMissing()) continue;
        if (findParent(*n.this_, *this_, *visited)) return true;
      }
      if (target && findParent(*target, *this_, *visited)) return true;
    }

    static thread_local NodeMap<NodeSet> cousinCache;
    auto const cache = [&] {
      if (auto const c = folly::get_ptr(cousinCache, this_)) return c;

      TLNodeIdxSet parents;
      NodeSet cousins;
      forEachChild(
        *this_,
        [&] (Node& c) {
          forEachParentImpl(
            c,
            [&] (Node& p) {
              cousins.emplace(&p);
              return Action::Continue;
            },
            &*parents,
            true
          );
          return Action::Continue;
        }
      );

      auto const [it, emplaced] =
        cousinCache.try_emplace(this_, std::move(cousins));
      always_assert(emplaced);
      return &it->second;
    }();

    if (cache->contains(target)) return true;
    for (auto const n : auxs.withChildren) {
      if (!cache->contains(n.this_)) continue;
      assertx(n.this_->hasCompleteChildren() || n.this_->isConservative());
      return n.this_->hasCompleteChildren();
    }

    return false;
  };

  auto const fc = fc_from_context(context_for_deps(i), i);
  AuxClassGraphs::CacheKey key{*this, children, regOnly};

  if (auto const c = fc.cls()) {
    if (!c->cinfo) return false;
    if (c->cinfo == cinfo2()) return true;
    if (auto const b = folly::get_ptr(c->cinfo->auxClassGraphs.cache, key)) {
      return *b;
    }
    auto const r = check(c->cinfo->auxClassGraphs, c->cinfo->classGraph.this_);
    c->cinfo->auxClassGraphs.cache.emplace(key, r);
    return r;
  }
  if (auto const f = fc.func()) {
    auto const& fi = func_info(i, *f);
    if (!fi.auxClassGraphs) return false;
    if (auto const b = folly::get_ptr(fi.auxClassGraphs->cache, key)) {
      return *b;
    }
    auto const r = check(*fi.auxClassGraphs, nullptr);
    fi.auxClassGraphs->cache.emplace(key, r);
    return r;
  }
  return false;
}

// Ensure ClassGraph is not missing
void ClassGraph::ensure() const {
  assertx(this_);
  auto const i = table().index;
  if (!i) return;

  if (onAuxs(*i, false, false)) {
    if (i->frozen) always_assert(storeAuxs(*i, false));
    return;
  }
  if (this_->isMissing()) i->deps->add(AnalysisDeps::Class { name() });
  if (!i->frozen) return;
  if (!storeAuxs(*i, false)) i->deps->add(AnalysisDeps::Class { name() });
}

// Ensure ClassGraph is not missing and has complete child
// information.
void ClassGraph::ensureWithChildren(bool regOnly) const {
  assertx(this_);
  auto const i = table().index;
  if (!i) return;

  if (onAuxs(*i, true, regOnly)) {
    if (i->frozen) always_assert(storeAuxs(*i, true));
    return;
  }
  if (this_->isMissing() ||
      (!this_->hasCompleteChildren() && !this_->isConservative())) {
    i->deps->add(AnalysisDeps::Class { name() });
  }
  if (!i->frozen) return;
  if (!storeAuxs(*i, true)) i->deps->add(AnalysisDeps::Class { name() });
}

// Ensure ClassGraph is not missing and has an associated ClassInfo2
// (strongest condition).
void ClassGraph::ensureCInfo() const {
  auto const i = table().index;
  if (!i) return;
  i->deps->add(AnalysisDeps::Class { name() });
}

//////////////////////////////////////////////////////////////////////

namespace {

//////////////////////////////////////////////////////////////////////

Index::ReturnType context_sensitive_return_type(AnalysisIndex::IndexData& data,
                                                MethodsInfo* methods,
                                                const CallContext& callCtx,
                                                Index::ReturnType returnType) {
  constexpr size_t maxNestingLevel = 2;

  using R = Index::ReturnType;

  auto const& func = *callCtx.callee;

  auto const& finfo = func_info(data, func);
  auto const& caller = first_func_context(data);

  auto const adjustedCtx = adjust_closure_context(
    AnalysisIndexAdaptor { data.index },
    callCtx
  );
  returnType.t = return_with_context(std::move(returnType.t), adjustedCtx);

  auto const checkParam = [&] (size_t i) {
    auto check = [&] (const TypeConstraint& tc) {
      if (tc.hasConstraint() && !tc.isTypeVar() && !tc.isTypeConstant()) {
        return callCtx.args[i].strictlyMoreRefined(
          lookup_constraint(
            AnalysisIndexAdaptor { data.index },
            Context { func.unit, &func, func.cls },
            tc
          ).upper
        );
      }
      return callCtx.args[i].strictSubtypeOf(TInitCell);
    };

    auto const& tcs = func.params[i].typeConstraints.range();
    return std::all_of(tcs.begin(), tcs.end(), check);
  };

  // TODO(#3788877): more heuristics here would be useful.
  auto const tryContextSensitive = [&] {
    if (func.noContextSensitiveAnalysis ||
        func.params.empty() ||
        data.contextualInterpNestingLevel + 1 >= maxNestingLevel ||
        returnType.t.is(BBottom)) {
      return false;
    }

    data.deps->add(func, AnalysisDeps::RetParam);
    auto ret = finfo.inferred.retParam;
    if (auto const rinfo = retained_for_context(data)) {
      auto better = false;
      if (auto const info = rinfo->get(finfo)) {
        if (info->retParam != NoLocalId) {
          if (ret == NoLocalId) {
            ret = info->retParam;
            better = true;
          } else {
            always_assert_flog(
              ret == info->retParam,
              "Inferred return param {} and retained return param {} "
              "for {} are contradictory",
              ret,
              info->retParam,
              func_fullname(func)
            );
            assertx(ret == info->retParam);
          }
        }
      }

      if (should_retain(finfo, better, data)) {
        ITRACE_MOD(
          Trace::hhbbc, 4,
          "Retaining inferred return param information ({}) about {}\n",
          (ret == NoLocalId) ? "-" : fmt::format("{}", ret),
          func_fullname(func)
        );
        auto& info = rinfo->retain(finfo);
        info.retParam = ret;
      }

      if (ret != NoLocalId && ret < callCtx.args.size() && checkParam(ret)) {
        return true;
      }
    }

    if (func.isAsync &&
        hasAsyncEagerClosureArg(
          AnalysisIndexAdaptor { data.index },
          caller,
          methods,
          callCtx
        )) {
      return true;
    }

    if (!options.ContextSensitiveInterp) return false;

    auto const numParams = func.params.size();
    if (callCtx.args.size() < numParams) return true;
    for (size_t i = 0; i < numParams; ++i) {
      if (checkParam(i)) return true;
    }
    return false;
  }();

  if (!tryContextSensitive) {
    ITRACE_MOD(Trace::hhbbc, 4, "not trying context sensitive\n");
    return returnType;
  }

  data.deps->add(func, AnalysisDeps::Bytecode);
  if (!func.rawBlocks) {
    ITRACE_MOD(
      Trace::hhbbc, 4,
      "Skipping inline interp of {} because bytecode not present\n",
      func_fullname(func)
    );
    return returnType;
  }

  auto contextType = [&] {
    ++data.contextualInterpNestingLevel;
    SCOPE_EXIT { --data.contextualInterpNestingLevel; };

    auto const wf = php::WideFunc::cns(&func);
    auto fa = analyze_func_inline(
      AnalysisIndexAdaptor { data.index },
      AnalysisContext {
        func.unit,
        wf,
        func.cls,
        &context_for_deps(data)
      },
      adjustedCtx,
      callCtx.args,
      callCtx.argNames
    );
    return R{
      return_with_context(std::move(fa.inferredReturn), std::move(adjustedCtx)),
      fa.effectFree,
      fa.canSuspend
    };
  }();

  ITRACE_MOD(
    Trace::hhbbc, 4,
    "Context sensitive type: {}, context insensitive type: {}\n",
    show(contextType.t), show(returnType.t)
  );

  auto const error_context = [&] {
    using namespace folly::gen;
    return fmt::format(
      "{} calling {} (context: {}, args: {})",
      show(caller),
      func_fullname(func),
      show(callCtx.context),
      from(callCtx.args)
        | map([] (const Type& t) { return show(t); })
        | unsplit<std::string>(",")
    );
  };

  // The context sensitive type could be a subtype of the insensitive
  // type if the analysis took advantage of the known arguments. On
  // the other-hand, it could be a supertype of the insensitive type
  // if we didn't have the same dependencies present as when the
  // insensitive type was produced. So, we cannot make any assumptions
  // about the two's relationship (except that they must have a
  // non-empty intersection).
  always_assert_flog(
    contextType.t.is(BBottom) || contextType.t.couldBe(returnType.t),
    "Context sensitive return type for {} is {} "
    "which is not compatible with context insensitive "
    "return type {}\n",
    error_context(),
    show(contextType.t),
    show(returnType.t)
  );

  contextType.t &= returnType.t;
  contextType.effectFree |= returnType.effectFree;
  contextType.canSuspend &= returnType.canSuspend;
  return contextType;
}

//////////////////////////////////////////////////////////////////////

Type initial_type_for_public_sprop(const AnalysisIndex::IndexData& index,
                                   const php::Class& cls,
                                   const php::Prop& prop) {
  /*
   * If the initializer type is TUninit, it means an 86sinit provides
   * the actual initialization type or it is AttrLateInit. So we don't
   * want to include the Uninit (which isn't really a user-visible
   * type for the property) or by the time we union things in we'll
   * have inferred nothing much.
   */
  auto const ty = from_cell(prop.val);
  if (ty.subtypeOf(BUninit)) {
    index.deps->add(
      AnalysisDeps::Class { cls.name },
      AnalysisDeps::Type::PropInitVals
    );
    return TBottom;
  }
  if (prop.attrs & AttrSystemInitialValue) return ty;
  return adjust_type_for_prop(
    AnalysisIndexAdaptor { index.index },
    cls,
    &prop.typeConstraints,
    ty
  );
}

// Return true if the given class can possibly throw when its
// initialized. Initialization can happen when an object of that class
// is instantiated, or when static properties are accessed. Registers
// dependencies on parent classes to ensure they're re-analyzed if
// initialization behavior changes.
bool class_init_might_raise(AnalysisIndex::IndexData& index,
                            const DCls& dcls) {
  // Check this class and all of its parents for possible inequivalent
  // redeclarations or bad initial values.
  auto const walk = [&] (const ClassInfo2& cinfo) {
    auto might = false;

    cinfo.classGraph.walkParents(
      [&] (ClassGraph parent) {
        parent.ensureCInfo();
        auto const pinfo = parent.cinfo2();
        if (!pinfo) {
          might = true;
          // Keep going so we can record as many dependencies as we
          // can.
          return true;
        }
        // Be conservative for now if we have unflattened traits.
        if (!pinfo->traitProps.empty()) {
          might = true;
          return false;
        }
        if (pinfo->hasBadRedeclareProp) {
          might = true;
          return false;
        }
        // This is the only thing which can actually change from
        // analysis
        if (pinfo->hasBadInitialPropValues) {
          // Only register the dependency if it is true. If it is
          // false, then it must stay false, so there's no need for a
          // specific dependency on it.
          index.deps->add(
            AnalysisDeps::Class { pinfo->name },
            AnalysisDeps::Type::ClassInitMightRaise
          );
          might = true;
          return false;
        }
        return true;
      }
    );

    return might;
  };

  auto const onRCls = [&] (res::Class rcls) {
    rcls.graph().ensureCInfo();
    auto const cinfo = rcls.graph().cinfo2();
    if (!cinfo) return true;
    return walk(*cinfo);
  };

  if (dcls.isExact() || dcls.isSub()) {
    return onRCls(dcls.cls());
  } else if (dcls.isIsect()) {
    auto const& isect = dcls.isect();
    assertx(isect.size() > 1);
    auto might = true;
    for (auto const r : isect) might &= onRCls(r);
    return might;
  } else {
    // Even though this has an intersection list, it must be the exact
    // class, so it's sufficient to process that.
    assertx(dcls.isIsectAndExact());
    return onRCls(dcls.isectAndExact().first);
  }
}

//////////////////////////////////////////////////////////////////////

}

//////////////////////////////////////////////////////////////////////

bool AnalysisIndex::tracking_public_sprops() const {
  // Not implemented yet
  return false;
}

Type AnalysisIndex::unserialize_type(Type t) const {
  if (!might_have_dcls(t)) {
    return unserialize_classes(AnalysisIndexAdaptor { *this }, std::move(t));
  }

  IndexData::UnserializeKey key{
    fc_from_context(context_for_deps(*m_data), *m_data), t
  };
  if (auto const c = folly::get_ptr(m_data->unserializeCache, key)) {
    return *c;
  }
  t = unserialize_classes(AnalysisIndexAdaptor { *this }, std::move(t));
  m_data->unserializeCache.emplace(key, t);
  return t;
}

Type AnalysisIndex::serialize_type(Type t) const {
  return serialize_classes(std::move(t));
}

//////////////////////////////////////////////////////////////////////

Index::ReturnType
AnalysisIndex::return_type_for_func(const php::Func& func) const {
  using R = Index::ReturnType;

  auto const& finfo = func_info(*m_data, func);
  auto const inferred = unserialize_type(finfo.inferred.returnTy);
  auto effectFree = finfo.inferred.effectFree;
  auto canSuspend = finfo.inferred.canSuspend;
  auto ret = inferred;

  if (auto const rinfo = retained_for_context(*m_data)) {
    auto better = false;
    if (auto const info = rinfo->get(finfo)) {
      ret &= unserialize_type(info->returnTy);
      better = ret.strictSubtypeOf(inferred);
      if (!effectFree && info->effectFree) {
        effectFree = true;
        better = true;
      }
      if (canSuspend && !info->canSuspend) {
        canSuspend = false;
        better = true;
      }
    }

    if (should_retain(finfo, better, *m_data)) {
      ITRACE_MOD(
        Trace::hhbbc, 4,
        "Retaining inferred return type information ({}{}) about {}\n",
        show(ret),
        effectFree ? " effect-free" : "",
        func_fullname(func)
      );
      auto& info = rinfo->retain(finfo);
      info.returnTy = serialize_type(ret);
      info.effectFree = effectFree;
      info.canSuspend = canSuspend;
    }
  }

  return R{ std::move(ret), effectFree, canSuspend };
}

ClsConstInfo
AnalysisIndex::info_for_class_constant(const php::Class& cls,
                                       const php::Const& cns) const {
  auto const inferred = folly::get_default(
    cls.cinfo->inferred.clsConstantInfo,
    cns.name,
    ClsConstInfo{ TInitCell, 0 }
  );
  auto const inferredTy = unserialize_type(inferred.type);
  auto ret = inferredTy;

  if (auto const retained = retained_for_context(*m_data)) {
    auto better = false;
    if (auto const info = retained->get(*cls.cinfo)) {
      if (auto const r = folly::get_ptr(info->clsConstantInfo, cns.name)) {
        ret &= unserialize_type(r->type);
        better = ret.strictSubtypeOf(inferredTy);
      }
    }

    if (should_retain(*cls.cinfo, better, *m_data)) {
      ITRACE_MOD(
        Trace::hhbbc, 4,
        "Retaining inferred class constant type ({}) about {}::{}\n",
        show(ret),
        cls.name,
        cns.name
      );
      auto& info = retained->retain(*cls.cinfo);
      info.clsConstantInfo.insert_or_assign(
        cns.name,
        ClsConstInfo { serialize_type(ret), inferred.refinements }
      );
    }
  }

  return ClsConstInfo { std::move(ret), inferred.refinements };
}

//////////////////////////////////////////////////////////////////////

namespace {

//////////////////////////////////////////////////////////////////////

// If we optimized a top-level constant's value to a scalar, we no
// longer need the associated 86cinit function. This fixes up the
// metadata to remove it.
FSStringSet strip_unneeded_constant_inits(AnalysisIndex::IndexData& index) {
  FSStringSet stripped;

  for (auto const [n, f] : index.funcs) {
    if (!index.toReport.contains(f)) continue;
    auto const cnsName = Constant::nameFromFuncName(n);
    if (!cnsName) continue;
    auto const cns = folly::get_ptr(index.constants, cnsName);
    if (!cns) continue;
    if (type(cns->first->val) == KindOfUninit) continue;
    auto const p = folly::get_ptr(index.funcToClosures, f);
    always_assert(!p || p->empty());
    stripped.emplace(n);
  }
  if (stripped.empty()) return stripped;

  for (auto const name : stripped) {
    index.deps->getChanges().remove(*index.funcs.at(name));
    index.funcs.erase(name);
    index.finfos.erase(name);
  }

  folly::erase_if(
    index.toReport,
    [&] (FuncClsUnit fc) {
      auto const f = fc.func();
      return f && stripped.contains(f->name);
    }
  );

  for (auto& [_, unit] : index.units) {
    unit->funcs.erase(
      std::remove_if(
        begin(unit->funcs), end(unit->funcs),
        [&, unit=unit] (SString f) {
          if (!stripped.contains(f)) return false;
          assertx(
            index.reportBundleNames.contains(index.unitToBundle.at(unit->filename))
          );
          return true;
        }
      ),
      end(unit->funcs)
    );
  }

  for (auto& b : index.reportBundles) {
    b->funcs.erase(
      std::remove_if(
        begin(b->funcs), end(b->funcs),
        [&] (const std::unique_ptr<php::Func>& f) {
          return stripped.contains(f->name);
        }
      ),
      end(b->funcs)
    );
    b->funcInfos.erase(
      std::remove_if(
        begin(b->funcInfos), end(b->funcInfos),
        [&] (const std::unique_ptr<FuncInfo2>& f) {
          return stripped.contains(f->name);
        }
      ),
      end(b->funcInfos)
    );
    b->funcBytecode.erase(
      std::remove_if(
        begin(b->funcBytecode), end(b->funcBytecode),
        [&] (const std::unique_ptr<php::FuncBytecode>& bc) {
          return stripped.contains(bc->name);
        }
      ),
      end(b->funcBytecode)
    );
  }

  return stripped;
}

// Record the new set of classes which this class has inherited
// constants from. This set can change (always shrink) due to
// optimizations rewriting constants.
TSStringSet record_cns_bases(const php::Class& cls,
                             const AnalysisIndex::IndexData& index) {
  TSStringSet out;
  if (!cls.cinfo) return out;
  for (auto const& [_, idx] : cls.cinfo->clsConstants) {
    if (!cls.name->tsame(idx.idx.cls)) out.emplace(idx.idx.cls);
    if (auto const cnsCls = folly::get_default(index.classes, idx.idx.cls)) {
      assertx(idx.idx.idx < cnsCls->constants.size());
      auto const& cns = cnsCls->constants[idx.idx.idx];
      if (!cls.name->tsame(cns.cls)) out.emplace(cns.cls);
    }
  }
  return out;
}

// Mark all "fixed" class constants. A class constant is fixed if it's
// value can't change going forward. This transforms any dependency on
// that constant from a transitive one (that gets put on the trace) to
// a strict dependency (which only goes on the dep list).
void mark_fixed_class_constants(const php::Class& cls,
                                AnalysisIndex::IndexData& index) {
  auto& changes = index.deps->getChanges();

  auto all = true;
  for (size_t i = 0, size = cls.constants.size(); i < size; ++i) {
    auto const& cns = cls.constants[i];
    auto const fixed = [&] {
      if (!cns.val) return true;
      if (cns.kind == ConstModifierFlags::Kind::Type) {
        // A type-constant is fixed if it's been resolved.
        return cns.resolvedTypeStructure && cns.contextInsensitive;
      } else if (cns.kind == ConstModifierFlags::Kind::Value) {
        // A normal constant is fixed if it's a scalar.
        return type(*cns.val) != KindOfUninit;
      } else {
        // Anything else never changes.
        return true;
      }
    }();
    if (fixed) {
      changes.fixed(ConstIndex { cls.name, (unsigned int)i });
    } else {
      all = false;
    }
  }
  if (all) changes.fixed(cls);

  // While we're at it, record all the names present in this class'
  // type-constants. This will be used in forming dependencies.
  for (auto const& [_, idx] :
         index.index.lookup_flattened_class_type_constants(cls)) {
    auto const cinfo = folly::get_default(index.cinfos, idx.cls);
    if (!cinfo) continue;
    assertx(idx.idx < cinfo->cls->constants.size());
    auto const& cns = cinfo->cls->constants[idx.idx];
    if (cns.kind != ConstModifierFlags::Kind::Type) continue;
    if (!cns.val.has_value()) continue;
    auto const ts = [&] () -> SArray {
      if (cns.resolvedTypeStructure &&
          (cns.contextInsensitive || cls.name->tsame(cns.cls))) {
        return cns.resolvedTypeStructure;
      }
      assertx(tvIsDict(*cns.val));
      return val(*cns.val).parr;
    }();
    auto const name = type_structure_name(ts);
    if (!name) continue;
    changes.typeCnsName(cls, AnalysisChangeSet::Class { name });
  }
}

// Mark whether this unit is "fixed". An unit is fixed if all the
// type-aliases in it are resolved.
void mark_fixed_unit(const php::Unit& unit,
                     AnalysisChangeSet& changes) {
  auto all = true;
  for (auto const& ta : unit.typeAliases) {
    if (!ta->resolvedTypeStructure) all = false;
    auto const ts = [&] {
      if (ta->resolvedTypeStructure) return ta->resolvedTypeStructure;
      return ta->typeStructure;
    }();
    auto const name = type_structure_name(ts);
    if (!name) continue;
    changes.typeCnsName(unit, AnalysisChangeSet::Class { name });
  }
  if (all) changes.fixed(unit);
}

//////////////////////////////////////////////////////////////////////

}

//////////////////////////////////////////////////////////////////////

AnalysisIndex::AnalysisIndex(
  AnalysisWorklist& worklist,
  V<AnalysisIndexBundle> reportBundles,
  V<AnalysisIndexBundle> noReportBundles,
  AnalysisInput::Meta meta,
  Mode mode
) : m_data{std::make_unique<IndexData>(*this, worklist, mode)}
{
  m_data->bucketIdx = meta.bucketIdx;

  m_data->badClasses = std::move(meta.badClasses);
  m_data->badFuncs = std::move(meta.badFuncs);
  m_data->badConstants = std::move(meta.badConstants);

  auto const assignFInfoIdx = [&] (php::Func& func, FuncInfo2& finfo) {
    always_assert(func.idx == std::numeric_limits<uint32_t>::max());
    always_assert(!finfo.func);
    finfo.func = &func;
    func.idx = m_data->finfosByIdx.size();
    m_data->finfosByIdx.emplace_back(&finfo);
  };

  auto const onCInfo = [&] (ClassInfo2* cinfo) {
    auto cls = folly::get_default(m_data->classes, cinfo->name);
    always_assert(cls);
    always_assert(!cls->cinfo);
    always_assert(!cinfo->cls);
    cls->cinfo = cinfo;
    cinfo->cls = cls;

    // Serialized property info won't have the TC pointer set, so do
    // it here.
    for (auto const& prop : cls->properties) {
      if (!(prop.attrs & AttrPrivate)) continue;
      auto& map = (prop.attrs & AttrStatic)
        ? cinfo->inferred.privateStatics
        : cinfo->inferred.privateProps;
      auto elem = folly::get_ptr(map, prop.name);
      if (!elem) continue;
      assertx(!elem->tc);
      elem->tc = &prop.typeConstraints;
    }

    auto const numMethods = cls->methods.size();
    always_assert(cinfo->funcInfos.size() == numMethods);
    for (size_t i = 0; i < numMethods; ++i) {
      assignFInfoIdx(*cls->methods[i], *cinfo->funcInfos[i]);
    }
    always_assert(m_data->cinfos.emplace(cinfo->name, cinfo).second);
  };

  auto const onBundle = [&] (ClassBundle& bundle, SString bundleName) {
    for (auto& func : bundle.funcs) {
      always_assert(m_data->funcs.emplace(func->name, func.get()).second);
      always_assert(
        m_data->funcToBundle.emplace(func->name, bundleName).second
      );
    }

    for (auto& cls : bundle.classes) {
      if (is_closure(*cls)) {
        assertx(!cls->closureContextCls);
        assertx(cls->closureDeclFunc);
        auto const f = folly::get_default(m_data->funcs, cls->closureDeclFunc);
        always_assert(f);
        m_data->funcToClosures[f].emplace(cls.get());
      }

      for (auto& clo : cls->closures) {
        always_assert(
          m_data->classes.emplace(clo->name, clo.get()).second
        );
        always_assert(
          m_data->classToBundle.emplace(clo->name, bundleName).second
        );
      }

      always_assert(m_data->classes.emplace(cls->name, cls.get()).second);
      always_assert(
        m_data->classToBundle.emplace(cls->name, bundleName).second
      );
    }

    for (auto& cinfo : bundle.classInfos) {
      for (auto& clo : cinfo->closures) onCInfo(clo.get());
      onCInfo(cinfo.get());
    }
    for (auto& finfo : bundle.funcInfos) {
      auto func = folly::get_default(m_data->funcs, finfo->name);
      always_assert(func);
      assignFInfoIdx(*func, *finfo);
      always_assert(m_data->finfos.emplace(func->name, finfo.get()).second);
    }
    for (auto& minfo : bundle.methInfos) {
      auto cls = folly::get_default(m_data->classes, minfo->cls);
      always_assert(cls);
      always_assert(!cls->cinfo);

      auto const numMethods = cls->methods.size();
      always_assert(minfo->finfos.size() == numMethods);
      for (size_t i = 0; i < numMethods; ++i) {
        assignFInfoIdx(*cls->methods[i], *minfo->finfos[i]);
      }
      auto const numClosures = cls->closures.size();
      always_assert(minfo->closureInvokes.size() == numClosures);
      for (size_t i = 0; i < numClosures; ++i) {
        auto& clo = cls->closures[i];
        auto& finfo = minfo->closureInvokes[i];
        assertx(clo->methods.size() == 1);
        assignFInfoIdx(*clo->methods[0], *finfo);
      }
      always_assert(m_data->minfos.emplace(minfo->cls, minfo.get()).second);
    }

    for (auto& bc : bundle.classBytecode) {
      auto cls = folly::get_default(m_data->classes, bc->cls);
      always_assert(cls);

      size_t idx = 0;
      for (auto& meth : cls->methods) {
        assertx(idx < bc->methodBCs.size());
        auto& methBC = bc->methodBCs[idx++];
        always_assert(methBC.name == meth->name);
        meth->rawBlocks = std::move(methBC.bc);
      }
      for (auto& clo : cls->closures) {
        assertx(idx < bc->methodBCs.size());
        auto& methBC = bc->methodBCs[idx++];
        assertx(clo->methods.size() == 1);
        always_assert(methBC.name == clo->methods[0]->name);
        clo->methods[0]->rawBlocks = std::move(methBC.bc);
      }
      assertx(idx == bc->methodBCs.size());
    }
    for (auto& bc : bundle.funcBytecode) {
      auto func = folly::get_default(m_data->funcs, bc->name);
      always_assert(func);
      func->rawBlocks = std::move(bc->bc);
    }

    for (auto& unit : bundle.units) {
      auto const isNative = is_native_unit(*unit);
      for (auto& cns : unit->constants) {
        always_assert(
          m_data->constants.try_emplace(cns->name, cns.get(), unit.get()).second
        );
        assertx(!m_data->badConstants.contains(cns->name));
        if (isNative && type(cns->val) == KindOfUninit) {
          m_data->dynamicConstants.emplace(cns->name);
        }
      }
      for (auto& typeAlias : unit->typeAliases) {
        always_assert(
          m_data->typeAliases.try_emplace(
            typeAlias->name,
            typeAlias.get(),
            unit.get()
          ).second
        );
        assertx(!m_data->badClasses.contains(typeAlias->name));
      }
      always_assert(m_data->units.emplace(unit->filename, unit.get()).second);
      always_assert(
        m_data->unitToBundle.emplace(unit->filename, bundleName).second
      );
    }
  };

  always_assert(
    meta.bundleNames.size() == reportBundles.size() + noReportBundles.size()
  );
  size_t nameIdx = 0;
  for (auto& wrapper : reportBundles) {
    auto const name = meta.bundleNames[nameIdx++];
    onBundle(*wrapper.ptr, name);
    m_data->reportBundles.emplace_back(wrapper.ptr.release());
    m_data->reportBundleNames.emplace(name);
  }
  for (auto& wrapper : noReportBundles) {
    auto const name = meta.bundleNames[nameIdx++];
    onBundle(*wrapper.ptr, name);
    m_data->noReportBundles.emplace_back(wrapper.ptr.release());
  }

  for (auto const& [n, cls] : m_data->classes) {
    if (!cls->cinfo) continue;
    always_assert(cls == cls->cinfo->cls);
  }

  for (auto const& [_, cinfo]: m_data->cinfos) {
    always_assert(cinfo->cls);
    always_assert(cinfo == cinfo->cls->cinfo);
    if (debug &&
        (meta.startCls.contains(cinfo->name) ||
         meta.classDeps.contains(cinfo->name))) {
      for (auto const aux : cinfo->auxClassGraphs.withChildren) {
        always_assert(aux.hasCompleteChildren() || aux.isConservative());
      }
    }
  }

  for (size_t i = 0, size = m_data->finfosByIdx.size(); i < size; ++i) {
    auto finfo = m_data->finfosByIdx[i];
    always_assert(finfo->func);
    always_assert(finfo->func->idx == i);
    if (debug && finfo->auxClassGraphs &&
        (meta.startFunc.contains(finfo->name) ||
         meta.funcDeps.contains(finfo->name))) {
      for (auto const aux : finfo->auxClassGraphs->withChildren) {
        always_assert(aux.hasCompleteChildren() || aux.isConservative());
      }
    }
  }

  assertx(IMPLIES(mode != Mode::Final, meta.ifaceSlotMap.empty()));
  m_data->ifaceSlotMap = std::move(meta.ifaceSlotMap);

  ClassGraph::setAnalysisIndex(*m_data);
  remember_to_report(meta);
  initialize_worklist(meta);
}

AnalysisIndex::~AnalysisIndex() {
  ClassGraph::clearAnalysisIndex();
}

// Initialize the worklist with the items we know we must
// process. Also add dependency information for the items which *may*
// run.
void AnalysisIndex::initialize_worklist(const AnalysisInput::Meta& meta) {
  if (m_data->mode == Mode::Final) {
    for (auto const& b : m_data->reportBundles) {
      for (auto const& f : b->funcs)   m_data->worklist.schedule(f.get());
      for (auto const& c : b->classes) {
        if (is_closure(*c)) continue;
        m_data->worklist.schedule(c.get());
      }
      for (auto const& u : b->units)   m_data->worklist.schedule(u.get());
    }
    m_data->worklist.sort();
    return;
  }

  auto const add = [&] (FuncClsUnit src,
                        const AnalysisDeps& deps,
                        bool isUnit = false) {
    if (!isUnit) {
      for (auto const [name, t] : deps.funcs) {
        m_data->deps->preadd(src, DepTracker::Func { name }, t);
      }
      for (auto const [meth, t] : deps.methods) {
        m_data->deps->preadd(src, meth, t);
      }
    }
    for (auto const cns : deps.clsConstants) {
      m_data->deps->preadd(src, cns);
    }
    for (auto const cls : deps.anyClsConstants) {
      m_data->deps->preadd(src, DepTracker::AnyClassConstant { cls });
    }
    if (!isUnit) {
      for (auto const cns : deps.constants) {
        m_data->deps->preadd(src, DepTracker::Constant { cns });
      }
    }
  };

  auto firstBump = true;
  auto const addBump = [&] (FuncClsUnit fc) {
    auto const b = fc.traceBump();
    if (firstBump) {
      m_data->traceBump = b;
      firstBump = false;
    } else {
      m_data->traceBump = std::min(m_data->traceBump, b);
    }
    return Trace::Bump{Trace::hhbbc_index, b};
  };

  for (auto const n : meta.startCls) {
    auto const c = folly::get_default(m_data->classes, n);
    always_assert(c);
    auto const UNUSED bump = addBump(c);
    FTRACE(4, "Class {} will be unconditionally processed{}\n",
           n, m_data->toReport.contains(c) ? "" : " as a dep");
    assertx(!is_closure(*c));
    m_data->worklist.schedule(c);
  }

  for (auto const& [n, d] : meta.classDeps) {
    auto const c = folly::get_default(m_data->classes, n);
    always_assert(c);
    auto const UNUSED bump = addBump(c);
    FTRACE(4, "Class {} will be conditionally processed{}\n",
           n, m_data->toReport.contains(c) ? "" : " as a dep");
    assertx(!is_closure(*c));
    add(c, d);
  }

  for (auto const n : meta.startFunc) {
    auto const f = folly::get_default(m_data->funcs, n);
    always_assert(f);
    auto const UNUSED bump = addBump(f);
    FTRACE(4, "Func {} will be unconditionally processed{}\n",
           n, m_data->toReport.contains(f) ? "" : " as a dep");
    m_data->worklist.schedule(f);
  }

  for (auto const& [n, d] : meta.funcDeps) {
    auto const f = folly::get_default(m_data->funcs, n);
    always_assert(f);
    auto const UNUSED bump = addBump(f);
    FTRACE(4, "Func {} will be conditionally processed{}\n",
           n, m_data->toReport.contains(f) ? "" : " as a dep");
    add(f, d);
  }

  for (auto const n : meta.startUnit) {
    auto const u = folly::get_default(m_data->units, n);
    always_assert(u);
    auto const UNUSED bump = addBump(u);
    FTRACE(4, "Unit {} will be unconditionally processed{}\n",
           n, m_data->toReport.contains(u) ? "" : " as a dep");
    m_data->worklist.schedule(u);
  }

  for (auto const& [n, d] : meta.unitDeps) {
    auto const u = folly::get_default(m_data->units, n);
    always_assert(u);
    auto const UNUSED bump = addBump(u);
    FTRACE(4, "Unit {} will be conditionally processed{}\n",
           n, m_data->toReport.contains(u) ? "" : " as a dep");
    add(u, d, true);
  }

  // The worklist is not in deterministic order, so sort it.
  m_data->worklist.sort();
}

void AnalysisIndex::remember_to_report(const AnalysisInput::Meta& meta) {
  if (m_data->mode == Mode::Final) return;

  for (auto const& b : m_data->reportBundles) {
    for (auto const& c : b->classes) {
      if (!meta.startCls.contains(c->name) && !meta.classDeps.contains(c->name)) {
        continue;
      }
      m_data->toReport.emplace(c.get());
    }
    for (auto const& f : b->funcs) {
      if (!meta.startFunc.contains(f->name) && !meta.funcDeps.contains(f->name)) {
        continue;
      }
      m_data->toReport.emplace(f.get());
    }
    for (auto const& u : b->units) {
      if (!meta.startUnit.contains(u->filename) &&
          !meta.unitDeps.contains(u->filename)) {
        continue;
      }
      m_data->toReport.emplace(u.get());
    }
  }
}

void AnalysisIndex::start() { ClassGraph::init(); }
void AnalysisIndex::stop()  { ClassGraph::destroy(); }

void AnalysisIndex::push_context(const Context& ctx) {
  m_data->contexts.emplace_back(ctx);
}

void AnalysisIndex::pop_context() {
  assertx(!m_data->contexts.empty());
  m_data->contexts.pop_back();
}

bool AnalysisIndex::set_in_type_cns(bool b) {
  auto const was = m_data->inTypeCns;
  m_data->inTypeCns = b;
  return was;
}

void AnalysisIndex::freeze() {
  {
    Trace::Bump bump{Trace::hhbbc_index, m_data->traceBump};
    FTRACE(2, "Freezing index...\n");
  }
  assertx(!m_data->frozen);
  assertx(m_data->mode != Mode::Final);
  m_data->frozen = true;

  // We're going to be recording dependencies, so we must force actual
  // unserialization again.
  m_data->unserializeCache.clear();

  // We're going to do a final set of analysis to record dependencies,
  // so we must re-add the original set of items to the worklist.
  assertx(!m_data->worklist.next());
  for (auto const fc : m_data->toReport) {
    Trace::Bump bump{Trace::hhbbc_index, fc.traceBump()};
    m_data->deps->reset(fc);
    m_data->worklist.schedule(fc);
  }

  // toReport is unordered so the worklist can be in indeterminate
  // order. Sort it to make it deterministic.
  m_data->worklist.sort();
}

bool AnalysisIndex::frozen() const { return m_data->frozen; }

std::vector<php::Unit*> AnalysisIndex::units_to_emit() const {
  assertx(m_data->mode == Mode::Final);

  hphp_fast_set<php::Unit*> units;
  for (auto const& b : m_data->reportBundles) {
    for (auto& u : b->units) {
      if (is_native_unit(*u)) continue;
      units.emplace(u.get());
    }
  }

  for (auto const& b : m_data->reportBundles) {
    for (auto const& c : b->classes) {
      auto u = folly::get_default(m_data->units, c->unit);
      always_assert(u && units.contains(u));
    }
    for (auto const& f : b->funcs) {
      auto u = folly::get_default(m_data->units, f->unit);
      always_assert(u && units.contains(u));
    }
  }

  std::vector<php::Unit*> out{begin(units), end(units)};
  std::sort(
    begin(out), end(out),
    [] (const php::Unit* u1, const php::Unit* u2) {
      return string_data_lt{}(u1->filename, u2->filename);
    }
  );
  return out;
}

const php::Unit& AnalysisIndex::lookup_func_unit(const php::Func& f) const {
  auto const it = m_data->units.find(f.unit);
  always_assert_flog(
    it != end(m_data->units),
    "Attempting to access missing unit {} for func {}",
    f.unit, func_fullname(f)
  );
  return *it->second;
}

const php::Unit& AnalysisIndex::lookup_func_original_unit(const php::Func& f) const {
  auto const unit = f.originalUnit ? f.originalUnit : f.unit;
  auto const it = m_data->units.find(unit);
  always_assert_flog(
    it != end(m_data->units),
    "Attempting to access missing original unit {} for func {}",
    unit, func_fullname(f)
  );
  return *it->second;
}

const php::Unit& AnalysisIndex::lookup_class_unit(const php::Class& c) const {
  auto const it = m_data->units.find(c.unit);
  always_assert_flog(
    it != end(m_data->units),
    "Attempting to access missing unit {} for class {}",
    c.unit, c.name
  );
  return *it->second;
}

const php::Unit& AnalysisIndex::lookup_unit(SString n) const {
  auto const it = m_data->units.find(n);
  always_assert_flog(
    it != end(m_data->units),
    "Attempting to access missing unit {}",
    n
  );
  return *it->second;
}

const php::Class*
AnalysisIndex::lookup_const_class(const php::Const& cns) const {
  m_data->deps->add(AnalysisDeps::Class { cns.cls });
  return folly::get_default(m_data->classes, cns.cls);
}

const php::Class* AnalysisIndex::lookup_class(SString name) const {
  return folly::get_default(m_data->classes, name);
}

void AnalysisIndex::for_each_unit_func(
  const php::Unit& unit,
  std::function<void(const php::Func&)> f
) const {
  for (auto const func : unit.funcs) {
    f(*m_data->funcs.at(func));
  }
}

void AnalysisIndex::for_each_unit_func_mutable(
  php::Unit& unit,
  std::function<void(php::Func&)> f
) {
  for (auto const func : unit.funcs) {
    f(*m_data->funcs.at(func));
  }
}

void AnalysisIndex::for_each_unit_class(
  const php::Unit& unit,
  std::function<void(const php::Class&)> f
) const {
  for (auto const cls : unit.classes) {
    f(*m_data->classes.at(cls));
  }
}

void AnalysisIndex::for_each_unit_class_mutable(
  php::Unit& unit,
  std::function<void(php::Class&)> f
) {
  for (auto const cls : unit.classes) {
    f(*m_data->classes.at(cls));
  }
}

const php::Class&
AnalysisIndex::lookup_closure_context(const php::Class& cls) const {
  if (!cls.closureContextCls) return cls;
  auto const p = folly::get_default(m_data->classes, cls.closureContextCls);
  always_assert_flog(
    p,
    "Closure {} is missing its context class {}",
    cls.name, cls.closureContextCls
  );
  return *p;
}

CompactVector<const php::Func*>
AnalysisIndex::lookup_extra_methods(const php::Class& cls) const {
  CompactVector<const php::Func*> out;
  if (cls.attrs & AttrNoExpandTrait) return out;
  if (!cls.cinfo) return out;

  out.reserve(cls.cinfo->extraMethods.size());
  for (auto const meth : cls.cinfo->extraMethods) {
    auto const f = func_from_meth_ref(*m_data, meth);
    always_assert_flog(
      f,
      "Class {} is missing one of its extra methods {}",
      cls.name,
      show(meth)
    );
    out.emplace_back(f);
  }

  std::sort(
    begin(out), end(out),
    [] (const php::Func* f1, const php::Func* f2) {
      assertx(f1->cls);
      assertx(f2->cls);
      if (f1->cls != f2->cls) {
        return string_data_lt_type{}(f1->cls->name, f2->cls->name);
      }
      return string_data_lt_func{}(f1->name, f2->name);
    }
  );
  return out;
}

CompactVector<php::Func*>
AnalysisIndex::lookup_func_closure_invokes(const php::Func& f) const {
  CompactVector<php::Func*> out;
  auto const& closures = folly::get_default(m_data->funcToClosures, &f);
  out.reserve(closures.size());
  for (auto const c : closures) {
    assertx(c->methods.size() == 1);
    out.emplace_back(c->methods[0].get());
  }
  std::sort(
    begin(out), end(out),
    [] (const php::Func* f1, const php::Func* f2) {
      return string_data_lt{}(f1->cls->name, f2->cls->name);
    }
  );
  return out;
}

res::Func AnalysisIndex::resolve_func(SString n) const {
  n = normalizeNS(n);
  m_data->deps->add(AnalysisDeps::Func { n });
  if (auto const finfo = folly::get_default(m_data->finfos, n)) {
    return res::Func { res::Func::Fun2 { finfo } };
  }
  if (m_data->badFuncs.contains(n)) {
    return res::Func { res::Func::MissingFunc { n } };
  }
  return res::Func { res::Func::FuncName { n } };
}

Optional<res::Class> AnalysisIndex::resolve_class(SString n) const {
  n = normalizeNS(n);
  m_data->deps->add(AnalysisDeps::Class { n });
  if (auto const cinfo = folly::get_default(m_data->cinfos, n)) {
    return res::Class::get(*cinfo);
  }
  if (m_data->typeAliases.contains(n)) return std::nullopt;
  // A php::Class should always be accompanied by it's ClassInfo,
  // unless if it's uninstantiable. So, if we have a php::Class here,
  // we know it's uninstantiable.
  if (m_data->badClasses.contains(n) || m_data->classes.contains(n)) {
    return std::nullopt;
  }
  return res::Class::getOrCreate(n);
}

Optional<res::Class> AnalysisIndex::resolve_class(const php::Class& cls) const {
  m_data->deps->add(AnalysisDeps::Class { cls.name });
  if (cls.cinfo) return res::Class::get(*cls.cinfo);
  return std::nullopt;
}

res::Func AnalysisIndex::resolve_func_or_method(const php::Func& f) const {
  m_data->deps->add(f);
  if (!f.cls) return res::Func { res::Func::Fun2 { &func_info(*m_data, f) } };
  return res::Func { res::Func::Method2 { &func_info(*m_data, f) } };
}

Type AnalysisIndex::lookup_constant(SString name) const {
  m_data->deps->add(AnalysisDeps::Constant { name });

  if (auto const p = folly::get_ptr(m_data->constants, name)) {
    auto const cns = p->first;
    if (type(cns->val) != KindOfUninit) return from_cell(cns->val);
    if (m_data->dynamicConstants.contains(name)) return TInitCell;
    auto const fname = Constant::funcNameFromName(name);
    auto const fit = m_data->finfos.find(fname);
    // We might have the unit present by chance, but without an
    // explicit dependence on the constant, we might not have the init
    // func present.
    if (fit == end(m_data->finfos)) return TInitCell;
    return unctx(return_type_for_func(*fit->second->func).t);
  }
  return m_data->badConstants.contains(name) ? TBottom : TInitCell;
}

std::vector<std::pair<SString, ConstIndex>>
AnalysisIndex::lookup_flattened_class_type_constants(
  const php::Class& cls
) const {
  std::vector<std::pair<SString, ConstIndex>> out;

  auto const cinfo = cls.cinfo;
  if (!cinfo) return out;

  out.reserve(cinfo->clsConstants.size());
  for (auto const& [name, idx] : cinfo->clsConstants) {
    if (idx.kind != ConstModifierFlags::Kind::Type) continue;
    out.emplace_back(name, idx.idx);
  }
  std::sort(
    begin(out), end(out),
    [] (auto const& p1, auto const& p2) {
      return string_data_lt{}(p1.first, p2.first);
    }
  );
  return out;
}

std::vector<std::pair<SString, ClsConstInfo>>
AnalysisIndex::lookup_class_constants(const php::Class& cls) const {
  std::vector<std::pair<SString, ClsConstInfo>> out;
  out.reserve(cls.constants.size());
  for (auto const& cns : cls.constants) {
    if (cns.kind != ConstModifierFlags::Kind::Value) continue;
    if (!cns.val) continue;
    if (cns.val->m_type != KindOfUninit) {
      out.emplace_back(cns.name, ClsConstInfo{ from_cell(*cns.val), 0 });
    } else if (!cls.cinfo) {
      out.emplace_back(cns.name, ClsConstInfo{ TInitCell, 0 });
    } else {
      out.emplace_back(cns.name, info_for_class_constant(cls, cns));
    }
  }
  return out;
}

ClsConstLookupResult
AnalysisIndex::lookup_class_constant(const Type& cls,
                                     const Type& name) const {
  ITRACE(4, "lookup_class_constant: ({}) {}::{}\n",
         show(current_context(*m_data)), show(cls), show(name));
  Trace::Indent _;

  AnalysisIndexAdaptor adaptor{*this};
  InTypeCns _2{adaptor, false};

  using R = ClsConstLookupResult;

  auto const conservative = [] {
    ITRACE(4, "conservative\n");
    return R{ TInitCell, TriBool::Maybe, true };
  };

  auto const notFound = [] {
    ITRACE(4, "not found\n");
    return R{ TBottom, TriBool::No, false };
  };

  if (!is_specialized_cls(cls)) return conservative();

  // We could easily support the case where we don't know the constant
  // name, but know the class (like we do for properties), by unioning
  // together all possible constants. However it very rarely happens,
  // but when it does, the set of constants to union together can be
  // huge and it becomes very expensive.
  if (!is_specialized_string(name)) return conservative();
  auto const sname = sval_of(name);

  Optional<R> result;
  Optional<R> iresult;
  auto const addResult = [&] (R r) {
    if (!result.has_value()) {
      result.emplace(std::move(r));
    } else {
      *result |= r;
      ITRACE(4, "  -> {}\n", show(*result));
    }
  };

  // Look up the constant on a specific ClassInfo2 and return the
  // result. Does not call addResult — the caller decides where to
  // accumulate.
  auto const processOne = [&] (const ClassInfo2& cinfo) -> R {
    ITRACE(4, "{}:\n", cinfo.name);
    Trace::Indent _;

    // Does the constant exist on this class?
    auto const idx = folly::get_ptr(cinfo.clsConstants, sname);
    if (!idx) return notFound();

    // Is it an actual non-type-constant?
    assertx(!m_data->badClasses.contains(idx->idx.cls));
    if (idx->kind != ConstModifierFlags::Kind::Value) return notFound();

    m_data->deps->add(idx->idx);

    auto const cnsCls = folly::get_default(m_data->classes, idx->idx.cls);
    if (!cnsCls) return conservative();

    assertx(idx->idx.idx < cnsCls->constants.size());
    auto const& cns = cnsCls->constants[idx->idx.idx];
    assertx(cns.kind == ConstModifierFlags::Kind::Value);
    if (!cns.val.has_value()) return notFound();

    auto r = [&] {
      if (type(*cns.val) != KindOfUninit) {
        // Fully resolved constant with a known value. We don't need
        // to register a dependency on the constant because the value
        // will never change.
        auto mightThrow = bool(cinfo.cls->attrs & AttrInternal);
        return R{ from_cell(*cns.val), TriBool::Yes, mightThrow };
      }

      ITRACE(4, "(dynamic)\n");

      auto info = info_for_class_constant(*cinfo.cls, cns);
      return R{
        std::move(info.type),
        TriBool::Yes,
        true
      };
    }();
    ITRACE(4, "-> {}\n", show(r));
    return r;
  };

  auto const process = [&] (const ClassInfo2& cinfo) {
    addResult(processOne(cinfo));
  };

  // Process a loaded ClassInfo2's cnsSubInfo for the constant,
  // returning the aggregated result. Returns nullopt if the constant
  // is not found on this class.
  auto const processSubInfo = [&] (const ClassInfo2& cinfo) -> Optional<R> {
    auto const sinfo = folly::get_ptr(cinfo.cnsSubInfo, sname);
    if (!sinfo) return std::nullopt;

    auto r = sinfo->result;
    for (auto const dynamic : sinfo->dynamic) {
      m_data->deps->add(AnalysisDeps::Class { dynamic });
      auto const childInfo = folly::get_default(m_data->cinfos, dynamic);
      if (childInfo) {
        r |= processOne(*childInfo);
      } else {
        r |= conservative();
      }
    }
    return r;
  };

  auto const onSub = [&] (res::Class rcls) {
    m_data->deps->add(AnalysisDeps::Class { rcls.name() });
    auto const c = rcls.cls();
    if (!c || !c->cinfo) {
      // Class not loaded. Walk parents to find loaded ancestors whose
      // cnsSubInfo provides a sound upper bound (the unloaded class's
      // subtree is a subset of each parent's subtree). Intersect
      // results from multiple parents for a tighter bound. This
      // preserves monotonicity: narrowing a type from a loaded parent
      // to an unloaded child produces at worst the parent's result.
      auto const g = rcls.graph();
      g.ensure();
      if (g.isMissing()) {
        addResult(conservative());
        return;
      }
      Optional<R> parentResult;
      g.walkParents(
        [&] (ClassGraph p) {
          p.ensureCInfo();
          auto const pcinfo = p.cinfo2();
          if (!pcinfo) return true;
          auto r = processSubInfo(*pcinfo);
          if (!r) r.emplace(notFound());
          if (!parentResult) {
            parentResult.emplace(std::move(*r));
          } else {
            *parentResult &= *r;
          }
          return false;
        }
      );
      if (parentResult) {
        addResult(std::move(*parentResult));
      } else {
        addResult(conservative());
      }
      return;
    }
    auto r = processSubInfo(*c->cinfo);
    if (!r) {
      addResult(notFound());
      return;
    }
    addResult(std::move(*r));
  };

  auto const& dcls = dcls_of(cls);
  if (dcls.isExact() || dcls.isIsectAndExact()) {
    auto const rcls = dcls.smallestCls();
    m_data->deps->add(AnalysisDeps::Class { rcls.name() });
    auto const c = rcls.cls();
    if (!c || !c->cinfo) {
      // Exact class not loaded. Use the same parent-walking strategy
      // as onSub: the exact class's constant must be within the
      // bounds of any loaded parent's constant info.
      onSub(rcls);
    } else {
      process(*c->cinfo);
    }
  } else if (dcls.isSub()) {
    onSub(dcls.smallestCls());
  } else {
    assertx(dcls.isIsect());
    auto const& isect = dcls.isect();
    assertx(isect.size() > 1);
    for (auto const rcls : isect) {
      onSub(rcls);
      if (!result.has_value()) {
        if (!iresult.has_value()) {
          iresult.emplace(notFound());
        } else {
          *iresult &= notFound();
        }
      } else if (!iresult.has_value()) {
        iresult = std::move(result);
      } else {
        *iresult &= *result;
      }
      result.reset();
    }
  }

  if (iresult.has_value()) {
    assertx(!result.has_value());
    ITRACE(4, "union -> {}\n", show(*iresult));
    return *iresult;
  }
  if (result.has_value()) {
    ITRACE(4, "union -> {}\n", show(*result));
    return *result;
  }

  return notFound();
}

ClsTypeConstLookupResult
AnalysisIndex::lookup_class_type_constant(
  const Type& cls,
  const Type& name,
  const Index::ClsTypeConstLookupResolver& resolver
) const {
  ITRACE(4, "lookup_class_type_constant: ({}) {}::{}\n",
         show(current_context(*m_data)), show(cls), show(name));
  Trace::Indent _;

  using R = ClsTypeConstLookupResult;

  auto const conservative = [] {
    ITRACE(4, "conservative\n");
    return R{
      TypeStructureResolution { TSDictN, true },
      TriBool::Maybe,
      TriBool::Maybe
    };
  };

  auto const notFound = [] {
    ITRACE(4, "not found\n");
    return R {
      TypeStructureResolution { TBottom, false },
      TriBool::No,
      TriBool::No
    };
  };

  // Unlike lookup_class_constant, we distinguish abstract from
  // not-found, as the runtime sometimes treats them differently.
  auto const abstract = [] {
    ITRACE(4, "abstract\n");
    return R {
      TypeStructureResolution { TBottom, false },
      TriBool::No,
      TriBool::Yes
    };
  };

  if (!is_specialized_cls(cls)) return conservative();

  // As in lookup_class_constant, we could handle this, but it's not
  // worth it.
  if (!is_specialized_string(name)) return conservative();
  auto const sname = sval_of(name);

  Optional<R> result;
  auto const addResult = [&] (R r) {
    if (!result.has_value()) {
      result.emplace(std::move(r));
    } else {
      *result |= r;
      ITRACE(4, "  -> {}\n", show(*result));
    }
  };

  auto const process = [&] (const ClassInfo2& cinfo) {
    ITRACE(4, "{}:\n", cinfo.name);
    Trace::Indent _;

    // Does the type constant exist on this class?
    auto const idx = folly::get_ptr(cinfo.clsConstants, sname);
    if (!idx) {
      addResult(notFound());
      return;
    }

    // Is it an actual non-abstract type-constant?
    assertx(!m_data->badClasses.contains(idx->idx.cls));
    if (idx->kind != ConstModifierFlags::Kind::Type) {
      addResult(notFound());
      return;
    }

    m_data->deps->add(idx->idx);

    auto const cnsCls = folly::get_default(m_data->classes, idx->idx.cls);
    if (!cnsCls) {
      addResult(conservative());
      return;
    }

    assertx(idx->idx.idx < cnsCls->constants.size());
    auto const& cns = cnsCls->constants[idx->idx.idx];
    assertx(cns.kind == ConstModifierFlags::Kind::Type);
    if (!cns.val.has_value()) {
      addResult(abstract());
      return;
    }
    assertx(tvIsDict(*cns.val));

    ITRACE(4, "({}) {}\n", cns.cls, show(dict_val(val(*cns.val).parr)));

    // If we've been given a resolver, use it. Otherwise resolve it in
    // the normal way.
    auto resolved = resolver
      ? resolver(cns, *cinfo.cls)
      : resolve_type_structure(
        AnalysisIndexAdaptor { *this }, cns, *cinfo.cls
      );

    // The result of resolve_type_structure isn't, in general,
    // static. However a type-constant will always be, so force that
    // here.
    assertx(resolved.type.is(BBottom) || resolved.type.couldBe(BUnc));
    resolved.type &= TUnc;
    auto r = R{
      std::move(resolved),
      TriBool::Yes,
      TriBool::No
    };
    ITRACE(4, "-> {}\n", show(r));
    addResult(std::move(r));
  };

  // Can't use what we use for properties here because of the
  // possibility of contextual sensitive type-constants (we must visit
  // all subclasses).
  auto const& dcls = dcls_of(cls);
  auto const rcls = dcls.smallestCls();
  if (dcls.isExact() || dcls.isIsectAndExact()) {
    m_data->deps->add(AnalysisDeps::Class { rcls.name() });
    auto const c = rcls.cls();
    if (!c || !c->cinfo) return conservative();
    process(*c->cinfo);
  } else {
    auto const full = rcls.forEachSubclass(
      [&] (SString c, Attr) {
        m_data->deps->add(AnalysisDeps::Class { c });
        auto const childInfo = folly::get_default(m_data->cinfos, c);
        if (childInfo) {
          process(*childInfo);
        } else {
          addResult(conservative());
        }
      }
    );
    if (!full) return conservative();
  }

  if (result.has_value()) {
    ITRACE(4, "union -> {}\n", show(*result));
    return *result;
  }
  return notFound();
}

ClsTypeConstLookupResult
AnalysisIndex::lookup_class_type_constant(const php::Class& ctx,
                                          SString name,
                                          ConstIndex idx) const {
  ITRACE(4, "lookup_class_type_constant: ({}) {}::{} (from {})\n",
         show(current_context(*m_data)),
         ctx.name, name,
         show(idx, AnalysisIndexAdaptor{ *this }));
  Trace::Indent _;

  assertx(!m_data->badClasses.contains(idx.cls));

  using R = ClsTypeConstLookupResult;

  auto const conservative = [] {
    ITRACE(4, "conservative\n");
    return R {
      TypeStructureResolution { TSDictN, true },
      TriBool::Maybe,
      TriBool::Maybe
    };
  };

  auto const notFound = [] {
    ITRACE(4, "not found\n");
    return R {
      TypeStructureResolution { TBottom, false },
      TriBool::No,
      TriBool::No
    };
  };

  // Unlike lookup_class_constant, we distinguish abstract from
  // not-found, as the runtime sometimes treats them differently.
  auto const abstract = [] {
    ITRACE(4, "abstract\n");
    return R {
      TypeStructureResolution { TBottom, false },
      TriBool::No,
      TriBool::Yes
    };
  };

  m_data->deps->add(idx);
  auto const cinfo = folly::get_default(m_data->cinfos, idx.cls);
  if (!cinfo) return conservative();

  assertx(idx.idx < cinfo->cls->constants.size());
  auto const& cns = cinfo->cls->constants[idx.idx];
  if (cns.kind != ConstModifierFlags::Kind::Type) return notFound();
  if (!cns.val.has_value()) return abstract();

  assertx(tvIsDict(*cns.val));

  ITRACE(4, "({}) {}\n", cns.cls, show(dict_val(val(*cns.val).parr)));

  auto resolved = resolve_type_structure(
    AnalysisIndexAdaptor { *this }, cns, ctx
  );

  // The result of resolve_type_structure isn't, in general,
  // static. However a type-constant will always be, so force that
  // here.
  assertx(resolved.type.is(BBottom) || resolved.type.couldBe(BUnc));
  resolved.type &= TUnc;
  auto const r = R{
    std::move(resolved),
    TriBool::Yes,
    TriBool::No
  };
  ITRACE(4, "-> {}\n", show(r));
  return r;
}

PropState AnalysisIndex::lookup_private_props(const php::Class& cls) const {
  if (cls.cinfo && !cls.cinfo->inferred.privateProps.empty()) {
    auto cleaned = cls.cinfo->inferred.privateProps;
    for (auto& [n, e] : cleaned) {
      m_data->deps->add(AnalysisDeps::Property{ cls.name, n });
      e.ty = unserialize_type(std::move(e.ty));
    }
    return cleaned;
  }
  m_data->deps->add(AnalysisDeps::AnyProperty { cls.name });
  return make_unknown_propstate(
    *m_data,
    cls,
    [&] (const php::Prop& prop) {
      return (prop.attrs & AttrPrivate) && !(prop.attrs & AttrStatic);
    }
  );
}

PropState AnalysisIndex::lookup_private_statics(const php::Class& cls) const {
  if (cls.cinfo && !cls.cinfo->inferred.privateStatics.empty()) {
    auto cleaned = cls.cinfo->inferred.privateStatics;
    for (auto& [n, e] : cleaned) {
      m_data->deps->add(AnalysisDeps::Property{ cls.name, n });
      e.ty = unserialize_type(std::move(e.ty));
    }
    return cleaned;
  }
  m_data->deps->add(AnalysisDeps::AnyProperty { cls.name });
  return make_unknown_propstate(
    *m_data,
    cls,
    [&] (const php::Prop& prop) {
      return (prop.attrs & AttrPrivate) && (prop.attrs & AttrStatic);
    }
  );
}

PropState AnalysisIndex::lookup_public_statics(const php::Class& cls) const {
  // Public static property tracking not yet implemented, so be
  // conservative.
  return make_unknown_propstate(
    *m_data,
    cls,
    [&] (const php::Prop& prop) {
      return
        (prop.attrs & (AttrPublic|AttrProtected)) &&
        (prop.attrs & AttrStatic);
    }
  );
}

// Visit all classes that declare a given property without traversing
// the full class hierarchy.
//
// Parameters:
//   dcls - The class representing where the property is accessed
//        - from (which might not be the class which declares it).
//   prop - Property name to search for (nullptr to visit all properties)
//   f    - Invoked for each class that declares the property
//   i    - Invoked when merging results from intersection types
//   m    - Invoked when property has no declaring class
//
// Returns true if all relevant information was available, false if
// any were missing (indicating incomplete information requiring
// conservative fallback). Automatically registers dependencies on
// all declaring classes.
template <typename F, typename I, typename M>
bool AnalysisIndex::visit_prop_decls(const DCls& dcls,
                                     SString prop,
                                     const F& f,
                                     const I& i,
                                     const M& m) const {
  auto const addDep = [&] (SString cls) {
    if (prop) {
      m_data->deps->add(AnalysisDeps::Property { cls, prop });
    } else {
      m_data->deps->add(AnalysisDeps::AnyProperty { cls });
    }
  };

  auto const onDInfo = [&] (const PropDeclInfo& dinfo, bool sub) {
    auto success = true;

    if (dinfo.decl) {
      addDep(dinfo.decl);
      if (auto const cinfo = folly::get_default(m_data->cinfos, dinfo.decl)) {
        f(*cinfo);
      } else {
        success = false;
      }
    } else {
      m();
    }

    if (!sub) return success;
    // If the dinfo is empty, it means the property might exist in a
    // subclass, but isn't present in this class. Be pessimistic in
    // those cases. This is distinguished from having no dinfo at all,
    // which means it doesn't exist here or in any subclasses.
    if (!dinfo.decl && dinfo.subDecls.empty()) return false;

    for (auto const c : dinfo.subDecls) {
      addDep(c);
      if (auto const cinfo = folly::get_default(m_data->cinfos, c)) {
        f(*cinfo);
      } else {
        success = false;
      }
    }

    return success;
  };

  auto const onRCls = [&] (res::Class rcls, bool sub) {
    rcls.graph().ensureCInfo();
    auto const cinfo = rcls.cinfo2();
    if (!cinfo) return false;
    if (prop) {
      if (auto const dinfo = folly::get_ptr(cinfo->propDeclInfo, prop)) {
        return onDInfo(*dinfo, sub);
      }
      // No entry means it definitely doesn't exist.
      m();
      return true;
    } else {
      auto success = true;
      for (auto const& [n, dinfo] : cinfo->propDeclInfo) {
        success &= onDInfo(dinfo, sub);
      }
      return success;
    }
  };

  if (dcls.isExact()) {
    return onRCls(dcls.cls(), false);
  } else if (dcls.isSub()) {
    return onRCls(dcls.cls(), true);
  } else if (dcls.isIsect()) {
    auto const& isect = dcls.isect();
    assertx(isect.size() > 1);
    auto success = true;
    for (auto const r : isect) {
      success &= onRCls(r, true);
      i();
    }
    return success;
  } else {
    // Even though this has an intersection list, it must be the exact
    // class, so it's sufficient to process that.
    assertx(dcls.isIsectAndExact());
    return onRCls(dcls.isectAndExact().first, false);
  }
}

PropLookupResult
AnalysisIndex::lookup_static(Context ctx,
                             const PropertiesInfo& privateProps,
                             const Type& cls,
                             const Type& name) const {
  ITRACE(4, "lookup_static: {} {}::${}\n", show(ctx), show(cls), show(name));
  Trace::Indent _;

  using R = PropLookupResult;

  // First try to obtain the property name as a static string
  auto const sname = [&] () -> SString {
    // Treat non-string names conservatively, but the caller should be
    // checking this.
    if (!is_specialized_string(name)) return nullptr;
    return sval_of(name);
  }();

  // Conservative result when we can't do any better. The type can be
  // anything, and anything might throw.
  auto const conservative = [&] {
    ITRACE(4, "conservative\n");
    return R{
      TInitCell,
      sname,
      TriBool::Maybe,
      TriBool::Maybe,
      TriBool::Maybe,
      TriBool::Maybe,
      TriBool::Maybe,
      true
    };
  };

  // The property definitely wasn't found.
  auto const notFound = [&] {
    ITRACE(4, "nothing found\n");
    return PropLookupResult{
      TBottom,
      sname,
      TriBool::No,
      TriBool::No,
      TriBool::No,
      TriBool::No,
      TriBool::No,
      false
    };
  };

  // If we don't know what `cls' is, there's not much we can do.
  if (!is_specialized_cls(cls)) return conservative();

  // Turn the context class into a ClassInfo2* for convenience.
  if (ctx.cls && !ctx.cls->cinfo) return conservative();
  auto const ctxCls = ctx.cls ? ctx.cls->cinfo : nullptr;

  auto const initMightRaise =
    class_init_might_raise(*m_data, dcls_of(cls));

  auto const type = [&] (const php::Prop& prop,
                         const ClassInfo2& cinfo) {
    switch (prop.attrs & (AttrPublic|AttrProtected|AttrPrivate)) {
      case AttrPublic:
      case AttrProtected: {
        // Tracking of public statics not yet implemented. Use what we
        // can infer from the type-constraint.
        return union_of(
          adjust_type_for_prop(
            AnalysisIndexAdaptor { *this },
            *cinfo.cls,
            &prop.typeConstraints,
            TInitCell
          ),
          initial_type_for_public_sprop(
            *m_data,
            *cinfo.cls,
            prop
          )
        );
      }
      case AttrPrivate: {
        assertx(ctxCls == &cinfo);
        auto const elem = privateProps.readPrivateStatic(prop.name);
        if (!elem) return TInitCell;
        return remove_uninit(elem->ty);
      }
    }
    always_assert(false);
  };

  auto const fromProp = [&] (const php::Prop& prop,
                             const ClassInfo2& cinfo) {
    // The property was definitely found. Compute its attributes
    // from the prop metadata.
    return PropLookupResult{
      type(prop, cinfo),
      sname,
      TriBool::Yes,
      yesOrNo(prop.attrs & AttrIsConst),
      yesOrNo(prop.attrs & AttrIsReadonly),
      yesOrNo(prop.attrs & AttrLateInit),
      yesOrNo(prop.attrs & AttrInternal),
      initMightRaise
    };
  };

  Optional<R> result;
  auto const addResult = [&] (R r) {
    if (!result.has_value()) {
      result.emplace(std::move(r));
    } else {
      *result |= r;
      ITRACE(4, "  -> {}\n", show(*result));
    }
  };
  Optional<R> iresult;

  auto const full = visit_prop_decls(
    dcls_of(cls),
    sname,
    [&] (const ClassInfo2& cinfo) {
      if (sname) {
        for (auto const& prop : cinfo.cls->properties) {
          if (prop.name != sname) continue;
          // We have a matching prop. If its not static or not
          // accessible, the access will not succeed.
          if (!(prop.attrs & AttrStatic) ||
              !static_is_accessible(ctxCls, &cinfo, prop)) {
            ITRACE(
              6, "{}::${} found but inaccessible\n",
              cinfo.cls->name, sname
            );
            addResult(notFound());
            return;
          }

          // Otherwise its a match
          auto r = fromProp(prop, cinfo);
          ITRACE(6, "found {}:${} {}\n", cinfo.cls->name, prop.name, show(r));
          addResult(std::move(r));
          return;
        }

        addResult(notFound());
        return;
      }

      addResult(notFound());
      for (auto const& prop : cinfo.cls->properties) {
        if (!(prop.attrs & AttrStatic) ||
            !static_is_accessible(ctxCls, &cinfo, prop)) {
          ITRACE(
            6, "skipping inaccessible {}::${}\n",
            cinfo.cls->name, prop.name
          );
          continue;
        }

        auto r = fromProp(prop, cinfo);
        ITRACE(6, "including {}:${} {}\n", cinfo.cls->name, prop.name, show(r));
        addResult(std::move(r));
      }
    },
    [&] {
      if (!result.has_value()) {
        if (!iresult.has_value()) {
          iresult.emplace(notFound());
        } else {
          *iresult &= notFound();
        }
      } else if (!iresult.has_value()) {
        iresult = std::move(result);
      } else {
        *iresult &= *result;
      }
      result.reset();
    },
    [&] { addResult(notFound()); }
  );
  if (!full) return conservative();

  if (iresult.has_value()) {
    assertx(!result.has_value());
    ITRACE(4, "union -> {}\n", show(*iresult));
    return *iresult;
  }
  if (result.has_value()) {
    ITRACE(4, "union -> {}\n", show(*result));
    return *result;
  }
  return notFound();
}

Type AnalysisIndex::lookup_public_prop(const Type& obj,
                                       const Type& name) const {
  ITRACE(4, "lookup_public_prop: {}::${}\n", show(obj), show(name));
  Trace::Indent _;

  if (!is_specialized_obj(obj)) return TCell;

  if (!is_specialized_string(name)) return TCell;
  auto const sname = sval_of(name);

  Optional<Type> type;
  auto const addType = [&] (Type t) {
    if (!type.has_value()) {
      type.emplace(std::move(t));
    } else {
      *type |= t;
      ITRACE(4, "  -> {}\n", show(*type));
    }
  };
  Optional<Type> itype;

  auto const full = visit_prop_decls(
    dobj_of(obj),
    sname,
    [&] (const ClassInfo2& cinfo) {
      for (auto const& prop : cinfo.cls->properties) {
        if (prop.name != sname) continue;
        // Make sure its non-static and public. Otherwise its another
        // function's problem.
        if (prop.attrs & (AttrStatic | AttrPrivate)) {
          ITRACE(
            6, "{}::${} found but ineligible\n",
            cinfo.cls->name, sname
          );
          break;
        }

        // Otherwise its a match

        // Get a type corresponding to its declared type-hint (if any).
        auto ty = adjust_type_for_prop(
          AnalysisIndexAdaptor { *this },
          *cinfo.cls,
          &prop.typeConstraints,
          TCell
        );
        // We might have to include the initial value which might be
        // outside of the type-hint.
        auto initialTy = loosen_all(from_cell(prop.val));
        if (initialTy.subtypeOf(TUninit)) {
          m_data->deps->add(
            AnalysisDeps::Class { cinfo.name },
            AnalysisDeps::Type::PropInitVals
          );
        } else if (prop.attrs & AttrSystemInitialValue) {
          ty |= initialTy;
        }

        ITRACE(6, "found {}:${} {}\n", cinfo.cls->name, prop.name, show(ty));
        addType(std::move(ty));
        break;
      }
      return;
    },
    [&] {
      if (!type.has_value()) {
        if (!itype.has_value()) itype.emplace(TCell);
      } else if (!itype.has_value()) {
        itype = std::move(type);
      } else {
        *itype &= *type;
      }
      type.reset();
    },
    [&] { addType(TCell); }
  );
  if (!full) return TCell;

  if (itype.has_value()) {
    assertx(!type.has_value());
    ITRACE(4, "union -> {}\n", show(*itype));
    return *itype;
  }
  if (type.has_value()) {
    ITRACE(4, "union -> {}\n", show(*type));
    return *type;
  }

  // Unlike in the static case, we cannot assert TBottom if we don't
  // find anything. Properties can be set dynamically, so even if we
  // don't find a declaration, it could still exist.
  return TCell;
}

Slot AnalysisIndex::lookup_iface_vtable_slot(const php::Class& c) const {
  assertx(m_data->mode == Mode::Final);
  return folly::get_default(m_data->ifaceSlotMap, c.name, kInvalidSlot);
}

Index::ReturnType AnalysisIndex::lookup_return_type(MethodsInfo* methods,
                                                    res::Func rfunc) const {
  using R = Index::ReturnType;

  auto const remove = [] (R ret) {
    return R {
      unctx(std::move(ret.t)),
      ret.effectFree,
      ret.canSuspend
    };
  };

  auto const fromFInfo = [&] (const FuncInfo2& finfo) {
    m_data->deps->add(*finfo.func, AnalysisDeps::Type::RetType);
    return remove(return_type_for_func(*finfo.func));
  };

  auto const meth = [&] (const FuncInfo2& finfo) {
    if (methods) {
      if (auto ret = methods->lookupReturnType(*finfo.func)) {
        return remove(std::move(*ret));
      }
    }
    return fromFInfo(finfo);
  };

  return match<R>(
    rfunc.val,
    [&] (res::Func::FuncName f) {
      m_data->deps->add(
        AnalysisDeps::Func { f.name },
        AnalysisDeps::Type::RetType
      );
      return R{ TInitCell, false };
    },
    [&] (res::Func::MethodName m) {
      // If we know the name of the class, we can register a
      // dependency on it. If not, nothing we can do.
      if (m.cls) m_data->deps->add(AnalysisDeps::Class { m.cls });
      return R{ TInitCell, false };
    },
    [&] (res::Func::Fun)                -> R { always_assert(false); },
    [&] (res::Func::Method)             -> R { always_assert(false); },
    [&] (res::Func::MethodFamily)       -> R { always_assert(false); },
    [&] (res::Func::MethodOrMissing)    -> R { always_assert(false); },
    [&] (res::Func::MissingFunc)        { return R{ TBottom, false }; },
    [&] (res::Func::MissingMethod)      { return R{ TBottom, false }; },
    [&] (const res::Func::Isect&)       -> R { always_assert(false); },
    [&] (res::Func::Fun2 f)             { return fromFInfo(*f.finfo); },
    [&] (res::Func::Method2 m)          { return meth(*m.finfo); },
    [&] (res::Func::MethodFamily2)      -> R { always_assert(false); },
    [&] (res::Func::MethodOrMissing2 m) { return meth(*m.finfo); },
    [&] (const res::Func::Isect2&)      -> R { always_assert(false); }
  );
}

Index::ReturnType
AnalysisIndex::lookup_return_type(MethodsInfo* methods,
                                  const CompactVector<Type>& args,
                                  const NamedArgNameVec* argNames,
                                  const Type& context,
                                  res::Func rfunc) const {
  using R = Index::ReturnType;

  auto const contextual = [&] (const FuncInfo2& finfo, R ret) {
    return context_sensitive_return_type(
      *m_data,
      methods,
      { finfo.func, args, copy_arg_names(argNames), context },
      std::move(ret)
    );
  };

  auto const fromFInfo = [&] (const FuncInfo2& finfo) {
    m_data->deps->add(*finfo.func, AnalysisDeps::Type::RetType);
    return contextual(finfo, return_type_for_func(*finfo.func));
  };

  auto const meth = [&] (const FuncInfo2& finfo) {
    if (methods) {
      if (auto ret = methods->lookupReturnType(*finfo.func)) {
        return contextual(finfo, std::move(*ret));
      }
    }
    return fromFInfo(finfo);
  };

  return match<R>(
    rfunc.val,
    [&] (res::Func::FuncName f) {
      m_data->deps->add(
        AnalysisDeps::Func { f.name },
        AnalysisDeps::Type::RetType
      );
      return R{ TInitCell, false };
    },
    [&] (res::Func::MethodName m) {
      // If we know the name of the class, we can register a
      // dependency on it. If not, nothing we can do.
      if (m.cls) m_data->deps->add(AnalysisDeps::Class { m.cls });
      return R{ TInitCell, false };
    },
    [&] (res::Func::Fun)                -> R { always_assert(false); },
    [&] (res::Func::Method)             -> R { always_assert(false); },
    [&] (res::Func::MethodFamily)       -> R { always_assert(false); },
    [&] (res::Func::MethodOrMissing)    -> R { always_assert(false); },
    [&] (res::Func::MissingFunc)        { return R{ TBottom, false }; },
    [&] (res::Func::MissingMethod)      { return R{ TBottom, false }; },
    [&] (const res::Func::Isect&)       -> R { always_assert(false); },
    [&] (res::Func::Fun2 f)             { return fromFInfo(*f.finfo); },
    [&] (res::Func::Method2 m)          { return meth(*m.finfo); },
    [&] (res::Func::MethodFamily2)      -> R { always_assert(false); },
    [&] (res::Func::MethodOrMissing2 m) { return meth(*m.finfo); },
    [&] (const res::Func::Isect2&)      -> R { always_assert(false); }
  );
}

Index::ReturnType
AnalysisIndex::lookup_foldable_return_type(const CallContext& calleeCtx) const {
  constexpr size_t maxNestingLevel = 2;

  using R = Index::ReturnType;

  auto const& func = *calleeCtx.callee;

  auto const ctxType =
    adjust_closure_context(AnalysisIndexAdaptor { *this }, calleeCtx);

  // Don't fold functions when staticness mismatches
  if (!func.isClosureBody) {
    if ((func.attrs & AttrStatic) && ctxType.couldBe(TObj)) {
      return R{ TInitCell, false };
    }
    if (!(func.attrs & AttrStatic) && ctxType.couldBe(TCls)) {
      return R{ TInitCell, false };
    }
  }

  auto const& finfo = func_info(*m_data, func);
  // No need to call unserialize_type here. If it's a scalar, there's
  // nothing to unserialize anyways.
  if (finfo.inferred.effectFree && is_scalar(finfo.inferred.returnTy)) {
    return R{ finfo.inferred.returnTy, finfo.inferred.effectFree };
  }

  auto const& caller = first_func_context(*m_data);

  using T = AnalysisDeps::Type;
  m_data->deps->add(func, T::ScalarRetType | T::Bytecode);
  if (m_data->foldableInterpNestingLevel > maxNestingLevel) {
    return R{ TInitCell, false };
  }

  if (!func.rawBlocks) {
    ITRACE_MOD(
      Trace::hhbbc, 4,
      "Skipping inline interp of {} because bytecode not present\n",
      func_fullname(func)
    );
    return R{ TInitCell, false };
  }

  auto contextualRet = [&] () -> Optional<Type> {
    ++m_data->foldableInterpNestingLevel;
    SCOPE_EXIT { --m_data->foldableInterpNestingLevel; };

    auto const wf = php::WideFunc::cns(&func);
    auto const fa = analyze_func_inline(
      AnalysisIndexAdaptor { *this },
      AnalysisContext {
        func.unit,
        wf,
        func.cls,
        &context_for_deps(*m_data)
      },
      ctxType,
      calleeCtx.args,
      calleeCtx.argNames,
      nullptr,
      CollectionOpts::EffectFreeOnly
    );
    if (!fa.effectFree) return std::nullopt;
    return fa.inferredReturn;
  }();

  if (!contextualRet) {
    ITRACE_MOD(
      Trace::hhbbc, 4,
      "Foldable inline analysis failed due to possible side-effects\n"
    );
    return R{ TInitCell, false };
  }

  auto const insensitive = unctx(return_type_for_func(func).t);

  ITRACE_MOD(
    Trace::hhbbc, 4,
    "Foldable return type: {}, context insensitive type: {}\n",
    show(*contextualRet),
    show(insensitive)
  );

  auto const error_context = [&] {
    using namespace folly::gen;
    return fmt::format(
      "{} calling {} (context: {}, args: {})",
      show(caller),
      func_fullname(func),
      show(calleeCtx.context),
      from(calleeCtx.args)
        | map([] (const Type& t) { return show(t); })
        | unsplit<std::string>(",")
    );
  };

  // The context sensitive type could be a subtype of the insensitive
  // type if the analysis took advantage of the known arguments. On
  // the other-hand, it could be a supertype of the insensitive type
  // if we didn't have the same dependencies present as when the
  // insensitive type was produced. So, we cannot make any assumptions
  // about the two's relationship (except that they must have a
  // non-empty intersection).
  always_assert_flog(
    contextualRet->is(BBottom) || contextualRet->couldBe(insensitive),
    "Context sensitive return type for {} is {} "
    "which is not compatible with context insensitive "
    "return type {}\n",
    error_context(),
    show(*contextualRet),
    show(insensitive)
  );
  *contextualRet &= insensitive;
  if (!is_scalar(*contextualRet)) return R{ TInitCell, false };
  return R{ *contextualRet, true };
}

std::pair<Index::ReturnType, size_t>
AnalysisIndex::lookup_return_type_raw(const php::Func& f) const {
  auto const& finfo = func_info(*m_data, f);
  return std::make_pair(
    Index::ReturnType{
      unserialize_type(finfo.inferred.returnTy),
      finfo.inferred.effectFree,
      finfo.inferred.canSuspend
    },
    finfo.inferred.returnRefinements
  );
}

CompactVector<Type>
AnalysisIndex::lookup_closure_use_vars(const php::Func& func) const {
  assertx(func.isClosureBody);
  assertx(func.cls);
  assertx(is_closure(*func.cls));

  auto const numUseVars = closure_num_use_vars(&func);
  if (!numUseVars) return {};
  m_data->deps->add(
    AnalysisDeps::Class{ func.cls->name },
    AnalysisDeps::Type::UseVars
  );
  auto const cinfo = func.cls->cinfo;
  if (!cinfo) return CompactVector<Type>{numUseVars, TCell};
  auto const& inferred = cinfo->inferred.useVars;

  CompactVector<Type> out;
  out.reserve(numUseVars);
  for (size_t i = 0; i < numUseVars; ++i) {
    out.emplace_back(unserialize_type(inferred.get_default(i, TCell)));
  }

  if (auto const rinfo = retained_for_context(*m_data)) {
    auto better = false;
    if (auto const info = rinfo->get(*cinfo)) {
      auto const& retained = info->useVars;
      for (size_t i = 0; i < numUseVars; ++i) {
        out[i] &= unserialize_type(retained.get_default(i, TCell));
        auto const old = unserialize_type(inferred.get_default(i, TCell));
        if (out[i].strictSubtypeOf(old)) better = true;
      }
    }

    if (should_retain(*cinfo, better, *m_data)) {
      ITRACE_MOD(
        Trace::hhbbc, 4,
        "Retaining inferred closure use-vars type information about {}\n",
        func.cls
      );
      auto& info = rinfo->retain(*cinfo);
      info.useVars.clear();
      info.useVars.reserve(numUseVars);
      for (auto const& t : out) info.useVars.emplace_back(serialize_type(t));
    }
  }

  return out;
}

CompactVector<Type>
AnalysisIndex::lookup_closure_use_vars_raw(const php::Func& func) const {
  assertx(func.isClosureBody);
  assertx(func.cls);
  assertx(is_closure(*func.cls));

  auto const numUseVars = closure_num_use_vars(&func);
  if (!numUseVars) return {};
  auto const cinfo = func.cls->cinfo;
  if (!cinfo) return CompactVector<Type>{numUseVars, TCell};
  auto const& inferred = cinfo->inferred.useVars;

  CompactVector<Type> out;
  out.reserve(numUseVars);
  for (size_t i = 0; i < numUseVars; ++i) {
    out.emplace_back(unserialize_type(inferred.get_default(i, TCell)));
  }
  return out;
}

bool AnalysisIndex::func_depends_on_arg(const php::Func& func,
                                        size_t arg) const {
  m_data->deps->add(func, AnalysisDeps::Type::UnusedParams);
  auto const& finfo = func_info(*m_data, func);
  if (arg >= finfo.inferred.unusedParams.size()) return true;

  auto depends = !finfo.inferred.unusedParams.test(arg);
  if (auto const rinfo = retained_for_context(*m_data)) {
    auto better = false;
    if (auto const info = rinfo->get(finfo)) {
      if (depends && info->unusedParams.test(arg)) {
        depends = false;
        better = true;
      }
    }

    if (should_retain(finfo, better, *m_data)) {
      ITRACE_MOD(
        Trace::hhbbc, 4,
        "Retaining inferred param dependency information ({} on {}) about {}\n",
        depends ? "depends" : "does not depend",
        arg,
        func_fullname(func)
      );
      auto& info = rinfo->retain(finfo);
      info.unusedParams.set(arg, !depends);
    }
  }

  return depends;
}

/*
 * Given a DCls, return the most specific res::Func for that DCls. For
 * intersections, this will call process/general on every component of
 * the intersection and combine the results. process is called to
 * obtain a res::Func from a ClassInfo. If a ClassInfo isn't
 * available, general will be called instead.
 */
template <typename P, typename G>
res::Func AnalysisIndex::rfunc_from_dcls(const DCls& dcls,
                                         SString name,
                                         const P& process,
                                         const G& general) const {
  using Func = res::Func;
  using Class = res::Class;

  /*
   * Combine together multiple res::Funcs together. Since the DCls
   * represents a class which is a subtype of every ClassInfo in the
   * list, every res::Func we get is true.
   *
   * The relevant res::Func types in order from most general to more
   * specific are:
   *
   * MethodName -> FuncFamily -> MethodOrMissing -> Method -> Missing
   *
   * Since every res::Func in the intersection is true, we take the
   * res::Func which is most specific. Two different res::Funcs cannot
   * be contradict. For example, we shouldn't get a Method and a
   * Missing since one implies there's no func and the other implies
   * one specific func. Or two different res::Funcs shouldn't resolve
   * to two different methods.
   */
  auto missing = TriBool::Maybe;
  Func::Isect2 isect;
  const php::Func* singleMethod = nullptr;

  auto const onFunc = [&] (Func func) {
    match(
      func.val,
      [&] (Func::MethodName)      {},
      [&] (Func::Method)          { always_assert(false); },
      [&] (Func::MethodFamily)    { always_assert(false); },
      [&] (Func::MethodOrMissing) { always_assert(false); },
      [&] (Func::MissingMethod) {
        assertx(missing != TriBool::No);
        singleMethod = nullptr;
        isect.families.clear();
        missing = TriBool::Yes;
      },
      [&] (Func::FuncName)        { always_assert(false); },
      [&] (Func::Fun)             { always_assert(false); },
      [&] (Func::Fun2)            { always_assert(false); },
      [&] (Func::Method2 m) {
        if (singleMethod) {
          assertx(missing != TriBool::Yes);
          assertx(isect.families.empty());
          if (singleMethod != m.finfo->func) {
            singleMethod = nullptr;
            missing = TriBool::Yes;
          } else {
            missing = TriBool::No;
          }
        } else if (missing != TriBool::Yes) {
          singleMethod = m.finfo->func;
          isect.families.clear();
          missing = TriBool::No;
        }
      },
      [&] (Func::MethodFamily2)   { always_assert(false); },
      [&] (Func::MethodOrMissing2 m) {
        if (singleMethod) {
          assertx(missing != TriBool::Yes);
          assertx(isect.families.empty());
          if (singleMethod != m.finfo->func) {
            singleMethod = nullptr;
            missing = TriBool::Yes;
          }
        } else if (missing != TriBool::Yes) {
          singleMethod = m.finfo->func;
          isect.families.clear();
        }
      },
      [&] (Func::MissingFunc)     { always_assert(false); },
      [&] (const Func::Isect&)    { always_assert(false); },
      [&] (const Func::Isect2&)   { always_assert(false); }
    );
  };

  auto const onClass = [&] (Class cls, bool isExact) {
    auto const g = cls.graph();
    g.ensureCInfo();

    if (auto const cinfo = g.cinfo2()) {
      onFunc(process(cinfo, isExact, dcls.containsNonRegular()));
    } else {
      // The class doesn't have a ClassInfo present, so we cannot call
      // process. We can, however, look at any parents that do have a
      // ClassInfo. This won't result in as good results, but it
      // preserves monotonicity.
      g.ensure();
      onFunc(general(dcls.containsNonRegular()));
      if (g.isMissing()) return;

      if (!dcls.containsNonRegular() && !g.mightBeRegular()) {
        g.ensureWithChildren(true);
        if (g.hasCompleteChildren()) {
          if (isExact) {
            onFunc(
              Func { Func::MissingMethod { dcls.smallestCls().name(), name } }
            );
            return;
          }

          auto const common = g.commonParentsOfRegSubs();
          if (common.empty()) {
            onFunc(
              Func { Func::MissingMethod { dcls.smallestCls().name(), name } }
            );
            return;
          }

          for (auto const p : common) {
            p.ensureCInfo();
            if (auto const cinfo = p.cinfo2()) {
              onFunc(process(cinfo, false, false));
            }
          }
          return;
        }
      }

      g.walkParents(
        [&] (ClassGraph p) {
          p.ensureCInfo();
          if (auto const cinfo = p.cinfo2()) {
            onFunc(process(cinfo, false, dcls.containsNonRegular()));
            return false;
          }
          return true;
        }
      );
    }
  };

  if (dcls.isExact() || dcls.isSub()) {
    // If this isn't an intersection, there's only one class to
    // process and we're done.
    onClass(dcls.cls(), dcls.isExact());
  } else if (dcls.isIsect()) {
    for (auto const c : dcls.isect()) onClass(c, false);
  } else {
    assertx(dcls.isIsectAndExact());
    auto const [e, i] = dcls.isectAndExact();
    onClass(e, true);
    for (auto const c : *i) onClass(c, false);
  }

  // If we got a method, that always wins. Again, every res::Func is
  // true, and method is more specific than a FuncFamily, so it is
  // preferred.
  if (singleMethod) {
    assertx(missing != TriBool::Yes);
    // If missing is Maybe, then *every* resolution was to a
    // MethodName or MethodOrMissing, so include that fact here by
    // using MethodOrMissing.
    if (missing == TriBool::Maybe) {
      return Func {
        Func::MethodOrMissing2 { &func_info(*m_data, *singleMethod) }
      };
    }
    return Func { Func::Method2 { &func_info(*m_data, *singleMethod) } };
  }
  // We only got unresolved classes. If missing is TriBool::Yes, the
  // function doesn't exist. Otherwise be pessimistic.
  if (isect.families.empty()) {
    if (missing == TriBool::Yes) {
      return Func { Func::MissingMethod { dcls.smallestCls().name(), name } };
    }
    assertx(missing == TriBool::Maybe);
    return general(dcls.containsNonRegular());
  }
  // Isect case. Isects always might contain missing funcs.
  assertx(missing == TriBool::Maybe);

  // We could add a FuncFamily multiple times, so remove duplicates.
  std::sort(begin(isect.families), end(isect.families));
  isect.families.erase(
    std::unique(begin(isect.families), end(isect.families)),
    end(isect.families)
  );
  // If everything simplifies down to a single FuncFamily, just use
  // that.
  if (isect.families.size() == 1) {
    return Func {
      Func::MethodFamily2 { isect.families[0], isect.regularOnly }
    };
  }
  return Func { std::move(isect) };
}

res::Func AnalysisIndex::resolve_method(const Type& thisType,
                                        SString name) const {
  assertx(thisType.subtypeOf(BCls) || thisType.subtypeOf(BObj));

  using Func = res::Func;

  auto const general = [&] (SString maybeCls, bool) {
    assertx(name != s_construct.get());
    return Func { Func::MethodName { maybeCls, name } };
  };

  auto const process = [&] (ClassInfo2* cinfo,
                            bool isExact,
                            bool includeNonRegular) {
    assertx(name != s_construct.get());

    // In some cases we can resolve a method exactly if the name
    // matches a private method declared on the context.
    auto const priv = [&] () -> const php::Func* {
      auto const& ctx = current_context(*m_data);
      if (!ctx.cls || !ctx.cls->cinfo) return nullptr;
      m_data->deps->add(AnalysisDeps::Class { ctx.cls->name });

      auto const meth = folly::get_ptr(ctx.cls->cinfo->methods, name);
      if (!meth || !(meth->attrs & AttrPrivate) || !meth->topLevel()) {
        return nullptr;
      }
      m_data->deps->add(meth->meth());

      auto const check = [&] {
        if (ctx.cls == cinfo->cls) return true;

        auto const ctxType =
          subCls(res::Class::get(*ctx.cls->cinfo), includeNonRegular);
        auto const cinfoType = isExact
          ? clsExact(res::Class::get(*cinfo), includeNonRegular)
          : subCls(res::Class::get(*cinfo), includeNonRegular);
        if (!cinfoType.subtypeOf(ctxType)) return false;
        if (ctxType.subtypeOf(cinfoType))  return true;
        return false;
      }();
      if (!check) return nullptr;
      return func_from_meth_ref(*m_data, meth->meth());
    }();
    if (priv) return Func { Func::Method2 { &func_info(*m_data, *priv) } };

    auto const meth = folly::get_ptr(cinfo->methods, name);
    if (!meth) {
      // We don't store metadata for special methods, so be pessimistic
      // (the lack of a method entry does not mean the call might fail
      // at runtme).
      if (is_special_method_name(name)) {
        return Func { Func::MethodName { cinfo->name, name } };
      }
      // We're only considering this class, not it's subclasses. Since
      // it doesn't exist here, the resolution will always fail.
      if (isExact) {
        return Func { Func::MissingMethod { cinfo->name, name } };
      }
      // The method isn't present on this class, but it might be in the
      // subclasses. In most cases try a general lookup to get a
      // slightly better type than nothing.
      if (includeNonRegular ||
          !(cinfo->cls->attrs & (AttrInterface|AttrAbstract))) {
        return general(cinfo->name, includeNonRegular);
      }

      // A special case is if we're only considering regular classes,
      // and this is an interface or abstract class. For those, we
      // "expand" the method families table to include any methods
      // defined in *all* regular subclasses. This is needed to
      // preserve monotonicity. Check this now.
      auto const entry = folly::get_ptr(cinfo->methodFamilies, name);
      // If no entry, treat it pessimistically like the rest of the
      // cases.
      if (!entry) return general(cinfo->name, false);
      // We found an entry. This cannot be empty (remember the method
      // is guaranteed to exist on *all* regular subclasses), and must
      // be complete (for the same reason). Use it.
      assertx(!entry->m_regularIncomplete);
      return match<Func>(
        entry->m_meths,
        [&] (const FuncFamilyEntry::BothFF&) {
          // Be conservative for now
          return general(cinfo->name, false);
        },
        [&] (const FuncFamilyEntry::FFAndSingle& e) {
          m_data->deps->add(e.m_regular);
          auto const func = func_from_meth_ref(*m_data, e.m_regular);
          if (!func) return general(cinfo->name, false);
          return Func { Func::Method2 { &func_info(*m_data, *func) } };
        },
        [&] (const FuncFamilyEntry::FFAndNone&) -> Func {
          always_assert(false);
        },
        [&] (const FuncFamilyEntry::BothSingle& e) {
          m_data->deps->add(e.m_all);
          auto const func = func_from_meth_ref(*m_data, e.m_all);
          if (!func) return general(cinfo->name, false);
          return Func { Func::Method2 { &func_info(*m_data, *func) } };
        },
        [&] (const FuncFamilyEntry::SingleAndNone&) -> Func {
          always_assert(false);
        },
        [&] (const FuncFamilyEntry::None&) -> Func {
          always_assert(false);
        }
      );
    }

    // We found a method declared on this class.

    m_data->deps->add(meth->meth());
    auto const func = func_from_meth_ref(*m_data, meth->meth());
    if (!func) return general(cinfo->name, includeNonRegular);

    // We don't store method family information about special methods
    // and they have special inheritance semantics.
    if (is_special_method_name(name)) {
      // If we know the class exactly, we can use ftarget.
      if (isExact) {
        return Func { Func::Method2 { &func_info(*m_data, *func) } };
      }
      // The method isn't overwritten, but they don't inherit, so it
      // could be missing.
      if (meth->attrs & AttrNoOverride) {
        return Func { Func::MethodOrMissing2 { &func_info(*m_data, *func) } };
      }
      // Otherwise be pessimistic.
      return Func { Func::MethodName { cinfo->name, name } };
    }

    // Private method handling: Private methods have special lookup
    // rules. If we're in the context of a particular class, and that
    // class defines a private method, an instance of the class will
    // always call that private method (even if overridden) in that
    // context.
    assertx(cinfo->cls);
    auto const& ctx = current_context(*m_data);
    if (ctx.cls == cinfo->cls) {
      // The context matches the current class. If we've looked up a
      // private method (defined on this class), then that's what
      // we'll call.
      if ((meth->attrs & AttrPrivate) && meth->topLevel()) {
        return Func { Func::Method2 { &func_info(*m_data, *func) } };
      }
    } else if ((meth->attrs & AttrPrivate) || meth->hasPrivateAncestor()) {
      // Otherwise the context doesn't match the current class. If the
      // looked up method is private, or has a private ancestor,
      // there's a chance we'll call that method (or
      // ancestor). Otherwise there's no private method in the
      // inheritance tree we'll call.
      auto conservative = false;
      auto const ancestor = [&] () -> const php::Func* {
        if (!ctx.cls) return nullptr;
        m_data->deps->add(AnalysisDeps::Class { ctx.cls->name });

        // Look up the ClassInfo corresponding to the context.
        auto const ctxCInfo = ctx.cls->cinfo;
        if (!ctxCInfo) return nullptr;
        // Is this context a parent of our class?
        if (!cinfo->classGraph.isChildOf(ctxCInfo->classGraph)) {
          return nullptr;
        }
        // It is. See if it defines a private method.
        auto const ctxMeth = folly::get_ptr(ctxCInfo->methods, name);
        if (!ctxMeth) return nullptr;
        // If it defines a private method, use it.
        if ((ctxMeth->attrs & AttrPrivate) && ctxMeth->topLevel()) {
          m_data->deps->add(ctxMeth->meth());
          auto const ctxFunc = func_from_meth_ref(*m_data, ctxMeth->meth());
          if (!ctxFunc) conservative = true;
          return ctxFunc;
        }
        // Otherwise do normal lookup.
        return nullptr;
      }();
      if (ancestor) {
        return Func { Func::Method2 { &func_info(*m_data, *ancestor) } };
      } else if (conservative) {
        return Func { Func::MethodName { cinfo->name, name } };
      }
    }

    // If we're only including regular subclasses, and this class
    // itself isn't regular, the result may not necessarily include
    // func.
    if (!includeNonRegular && !is_regular_class(*cinfo->cls)) {
      // We're not including this base class. If we're exactly this
      // class, there's no method at all. It will always be missing.
      if (isExact) {
        return Func { Func::MissingMethod { cinfo->name, name } };
      }
      if (meth->noOverrideRegular()) {
        // The method isn't overridden in a subclass, but we can't use
        // the base class either. This leaves two cases. Either the
        // method isn't overridden because there are no regular
        // subclasses (in which case there's no resolution at all), or
        // because there's regular subclasses, but they use the same
        // method (in which case the result is just func).
        if (!cinfo->classGraph.mightHaveRegularSubclass()) {
          return Func { Func::MissingMethod { cinfo->name, name } };
        }
        return Func { Func::Method2 { &func_info(*m_data, *func) } };
      }
      // Otherwise, fall through into the general case.
    } else if (isExact ||
               meth->attrs & AttrNoOverride ||
               (!includeNonRegular && meth->noOverrideRegular())) {
      // Either we want all classes, or the base class is regular. If
      // the method isn't overridden we know it must be just func (the
      // override bits include it being missing in a subclass, so we
      // know it cannot be missing either).
      return Func { Func::Method2 { &func_info(*m_data, *func) } };
    }

    // Look up the entry in the normal method family table and use
    // whatever is there.
    auto const entry = folly::get_ptr(cinfo->methodFamilies, name);
    // Since this method isn't AttrNoOverride, We should always have
    // an entry for it.
    always_assert(entry != nullptr);

    return match<Func>(
      entry->m_meths,
      [&] (const FuncFamilyEntry::BothFF&) {
        // Be conservative for now
        return general(cinfo->name, includeNonRegular);
      },
      [&] (const FuncFamilyEntry::FFAndSingle& e) {
        if (includeNonRegular) return general(cinfo->name, true);
        m_data->deps->add(e.m_regular);
        auto const func = func_from_meth_ref(*m_data, e.m_regular);
        if (!func) return general(cinfo->name, false);
        return entry->m_regularIncomplete
          ? Func { Func::MethodOrMissing2 { &func_info(*m_data, *func) } }
          : Func { Func::Method2 { &func_info(*m_data, *func) } };
      },
      [&] (const FuncFamilyEntry::FFAndNone&) {
        assertx(includeNonRegular);
        return general(cinfo->name, true);
      },
      [&] (const FuncFamilyEntry::BothSingle& e) {
        m_data->deps->add(e.m_all);
        auto const func = func_from_meth_ref(*m_data, e.m_all);
        if (!func) return general(cinfo->name, includeNonRegular);
        return
          ((includeNonRegular && entry->m_allIncomplete) ||
           (!includeNonRegular && entry->m_regularIncomplete))
          ? Func { Func::MethodOrMissing2 { &func_info(*m_data, *func) } }
          : Func { Func::Method2 { &func_info(*m_data, *func) } };
      },
      [&] (const FuncFamilyEntry::SingleAndNone& e) {
        assertx(includeNonRegular);
        m_data->deps->add(e.m_all);
        auto const func = func_from_meth_ref(*m_data, e.m_all);
        if (!func) return general(cinfo->name, true);
        return entry->m_allIncomplete
          ? Func { Func::MethodOrMissing2 { &func_info(*m_data, *func) } }
          : Func { Func::Method2 { &func_info(*m_data, *func) } };
      },
      [&] (const FuncFamilyEntry::None&) -> Func {
        always_assert(false);
      }
    );
  };

  auto const isClass = thisType.subtypeOf(BCls);
  if (name == s_construct.get()) {
    if (isClass) {
      return Func { Func::MethodName { nullptr, s_construct.get() } };
    }
    return resolve_ctor(thisType);
  }

  if (isClass) {
    if (!is_specialized_cls(thisType)) return general(nullptr, true);
  } else if (!is_specialized_obj(thisType)) {
    return general(nullptr, false);
  }

  auto const& dcls = isClass ? dcls_of(thisType) : dobj_of(thisType);
  if (dcls.isCtx()) {
    auto const& ctx = current_context(*m_data);
    assertx(ctx.cls);
    if (ctx.cls->cinfo) {
      m_data->deps->add(AnalysisDeps::Class { ctx.cls->name });
      auto const meth = folly::get_ptr(ctx.cls->cinfo->methods, name);
      if (meth && (meth->attrs & AttrPrivate) && meth->topLevel()) {
        if (auto const func = func_from_meth_ref(*m_data, meth->meth())) {
          m_data->deps->add(meth->meth());
          return Func { Func::Method2 { &func_info(*m_data, *func) } };
        }
      }
    }
  }

  return rfunc_from_dcls(
    dcls,
    name,
    process,
    [&] (bool i) { return general(dcls.smallestCls().name(), i); }
  );
}

res::Func AnalysisIndex::resolve_ctor(const Type& obj) const {
  assertx(obj.subtypeOf(BObj));

  using Func = res::Func;

  // Can't say anything useful if we don't know the object type.
  if (!is_specialized_obj(obj)) {
    return Func { Func::MethodName { nullptr, s_construct.get() } };
  }

  auto const& dcls = dobj_of(obj);
  return rfunc_from_dcls(
    dcls,
    s_construct.get(),
    [&] (ClassInfo2* cinfo, bool isExact, bool includeNonRegular) {
      // We're dealing with an object here, which never uses
      // non-regular classes.
      assertx(!includeNonRegular);

      // See if this class has a ctor.
      auto const meth = folly::get_ptr(cinfo->methods, s_construct.get());
      if (!meth) {
        // There's no ctor on this class. This doesn't mean the ctor
        // won't exist at runtime, it might get the default ctor, so
        // we have to be conservative.
        return Func { Func::MethodName { cinfo->name, s_construct.get() } };
      }
      m_data->deps->add(meth->meth());

      // We have a ctor, but it might be overridden in a subclass.
      assertx(!(meth->attrs & AttrStatic));
      auto const func = func_from_meth_ref(*m_data, meth->meth());
      if (!func) {
        // Relevant function doesn't exist on the AnalysisIndex. Be
        // conservative.
        return Func { Func::MethodName { cinfo->name, s_construct.get() } };
      }
      assertx(!(func->attrs & AttrStatic));

      // If this class is known exactly, or we know nothing overrides
      // this ctor, we know this ctor is precisely it.
      if (isExact || meth->noOverrideRegular()) {
        // If this class isn't regular, and doesn't have any regular
        // subclasses (or if it's exact), this resolution will always
        // fail.
        if (!is_regular_class(*cinfo->cls) &&
            (isExact || !cinfo->classGraph.mightHaveRegularSubclass())) {
          return Func {
            Func::MissingMethod { cinfo->name, s_construct.get() }
          };
        }
        return Func { Func::Method2 { &func_info(*m_data, *func) } };
      }

      // Look up the entry in the normal method family table and use
      // whatever is there.
      auto const entry =
        folly::get_ptr(cinfo->methodFamilies, s_construct.get());
      // Since this method isn't AttrNoOverride, We should always have
      // an entry for it.
      always_assert(entry != nullptr);

      return match<Func>(
        entry->m_meths,
        [&] (const FuncFamilyEntry::BothFF&) {
          // Be conservative for now
          return Func {
            Func::MethodName { dcls.smallestCls().name(), s_construct.get() }
          };
        },
        [&] (const FuncFamilyEntry::FFAndSingle& e) {
          if (includeNonRegular) {
            return Func {
              Func::MethodName { dcls.smallestCls().name(), s_construct.get() }
            };
          }
          m_data->deps->add(e.m_regular);
          auto const func = func_from_meth_ref(*m_data, e.m_regular);
          if (!func) {
            return Func {
              Func::MethodName { dcls.smallestCls().name(), s_construct.get() }
            };
          }
          return entry->m_regularIncomplete
            ? Func { Func::MethodOrMissing2 { &func_info(*m_data, *func) } }
            : Func { Func::Method2 { &func_info(*m_data, *func) } };
        },
        [&] (const FuncFamilyEntry::FFAndNone&) {
          assertx(includeNonRegular);
          return Func {
            Func::MethodName { dcls.smallestCls().name(), s_construct.get() }
          };
        },
        [&] (const FuncFamilyEntry::BothSingle& e) {
          m_data->deps->add(e.m_all);
          auto const func = func_from_meth_ref(*m_data, e.m_all);
          if (!func) {
            return Func {
              Func::MethodName { dcls.smallestCls().name(), s_construct.get() }
            };
          }
          return
            ((includeNonRegular && entry->m_allIncomplete) ||
             (!includeNonRegular && entry->m_regularIncomplete))
            ? Func { Func::MethodOrMissing2 { &func_info(*m_data, *func) } }
            : Func { Func::Method2 { &func_info(*m_data, *func) } };
        },
        [&] (const FuncFamilyEntry::SingleAndNone& e) {
          assertx(includeNonRegular);
          m_data->deps->add(e.m_all);
          auto const func = func_from_meth_ref(*m_data, e.m_all);
          if (!func) {
            return Func {
              Func::MethodName { dcls.smallestCls().name(), s_construct.get() }
            };
          }
          return entry->m_allIncomplete
            ? Func { Func::MethodOrMissing2 { &func_info(*m_data, *func) } }
            : Func { Func::Method2 { &func_info(*m_data, *func) } };
        },
        [&] (const FuncFamilyEntry::None&) -> Func {
          always_assert(false);
        }
      );
    },
    [&] (bool includeNonRegular) {
      assertx(!includeNonRegular);
      return Func {
        Func::MethodName { dcls.smallestCls().name(), s_construct.get() }
      };
    }
  );
}

std::pair<const php::TypeAlias*, bool>
AnalysisIndex::lookup_type_alias(SString name) const {
  m_data->deps->add(AnalysisDeps::Class { name });
  if (m_data->classes.contains(name)) return std::make_pair(nullptr, false);
  if (auto const ta = folly::get_ptr(m_data->typeAliases, name)) {
    return std::make_pair(ta->first, true);
  }
  return std::make_pair(nullptr, !m_data->badClasses.contains(name));
}

Index::ClassOrTypeAlias
AnalysisIndex::lookup_class_or_type_alias(SString n) const {
  n = normalizeNS(n);
  m_data->deps->add(AnalysisDeps::Class { n });
  if (auto const cls = folly::get_default(m_data->classes, n)) {
    return Index::ClassOrTypeAlias{cls, nullptr, true};
  }
  if (auto const ta = folly::get_ptr(m_data->typeAliases, n)) {
    return Index::ClassOrTypeAlias{nullptr, ta->first, true};
  }
  return Index::ClassOrTypeAlias{
    nullptr,
    nullptr,
    !m_data->badClasses.contains(n)
  };
}

PropMergeResult AnalysisIndex::merge_static_type(
    Context ctx,
    PublicSPropMutations& publicMutations,
    PropertiesInfo& privateProps,
    const Type& cls,
    const Type& name,
    const Type& val,
    bool checkUB,
    bool ignoreConst,
    bool mustBeReadOnly) const {
  ITRACE(
    4, "merge_static_type: {} {}::${} {}\n",
    show(ctx), show(cls), show(name), show(val)
  );
  Trace::Indent _;

  assertx(val.subtypeOf(BInitCell));

  using R = PropMergeResult;

  // In some cases we might try to merge Bottom if we're in
  // unreachable code. This won't affect anything, so just skip out
  // early.
  if (val.subtypeOf(BBottom)) return R{ TBottom, TriBool::No };

  // Try to turn the given property name into a static string
  auto const sname = [&] () -> SString {
    // Non-string names are treated conservatively here. The caller
    // should be checking for these and doing the right thing.
    if (!is_specialized_string(name)) return nullptr;
    return sval_of(name);
  }();

  // The case where we don't know `cls':
  auto const unknownCls = [&] {
    if (!sname) {
      // Very bad case. We don't know `cls' or the property name. This
      // mutation can be affecting anything, so merge it into all
      // properties (this drops type information for public
      // properties).
      ITRACE(4, "unknown class and prop. merging everything\n");
      privateProps.mergeInAllPrivateStatics(
        AnalysisIndexAdaptor { *this },
        unctx(val),
        ignoreConst,
        mustBeReadOnly
      );
    } else {
      // Otherwise we don't know `cls', but do know the property
      // name. We'll store this mutation separately and union it in to
      // any lookup with the same name.
      ITRACE(4, "unknown class. merging all props with name {}\n", sname);

      // Assume that it could possibly affect any private property
      // with the same name.
      privateProps.mergeInPrivateStatic(
        AnalysisIndexAdaptor { *this },
        sname,
        unctx(val),
        ignoreConst,
        mustBeReadOnly
      );
    }

    // To be conservative, say we might throw and be conservative
    // about conversions.
    return PropMergeResult{
      loosen_likeness(val),
      TriBool::Maybe
    };
  };

  // If we don't find a property, then the mutation will definitely
  // fail.
  auto const notFound = [&] {
    return PropMergeResult{
      TBottom,
      TriBool::Yes
    };
  };

  // check if we can determine the class.
  if (!is_specialized_cls(cls)) return unknownCls();

  if (ctx.cls && !ctx.cls->cinfo) return unknownCls();
  auto const ctxCls = ctx.cls ? ctx.cls->cinfo : nullptr;

  auto const initMightRaise =
    class_init_might_raise(*m_data, dcls_of(cls));

  // Perform the actual merge for a given property, returning the
  // effects of that merge.
  auto const merge = [&] (const php::Prop& prop, const ClassInfo2& cinfo) {
    // First calculate the effects of the type-constraint.
    auto effects = prop_tc_effects(
      AnalysisIndexAdaptor { *this },
      *cinfo.cls,
      prop,
      val,
      checkUB
    );
    // No point in merging if the type-constraint will always fail.
    if (effects.throws == TriBool::Yes) {
      ITRACE(
        6, "tc would throw on {}::${} with {}, skipping\n",
        cinfo.cls->name, prop.name, show(val)
      );
      return effects;
    } else if (effects.throws == TriBool::No) {
      if (initMightRaise) effects.throws = TriBool::Maybe;
    }

    assertx(!effects.adjusted.subtypeOf(BBottom));

    ITRACE(
      6, "merging {} into {}::${}\n",
      show(effects), cinfo.cls->name, prop.name
    );

    switch (prop.attrs & (AttrPublic|AttrProtected|AttrPrivate)) {
      case AttrPublic:
      case AttrProtected:
        // If the property is internal, accessing it may throw
        // TODO(T131951529): we can do better by checking modules here
        if ((prop.attrs & AttrInternal) && effects.throws == TriBool::No) {
          ITRACE(6, "{}::${} is internal, "
                 "being pessimistic with regards to throwing\n",
                 cinfo.cls->name, prop.name);
          return PropMergeResult{
            effects.adjusted,
            TriBool::Maybe
          };
        }
        return effects;
      case AttrPrivate: {
        assertx(ctxCls == &cinfo);
        privateProps.mergeInPrivateStaticPreAdjusted(
          prop.name,
          unctx(effects.adjusted)
        );
        return effects;
      }
    }
    always_assert(false);
  };

  Optional<R> result;
  auto const addResult = [&] (R r) {
    if (!result.has_value()) {
      result.emplace(std::move(r));
    } else {
      *result |= r;
      ITRACE(4, "  -> {}\n", show(*result));
    }
  };
  Optional<R> iresult;

  auto const full = visit_prop_decls(
    dcls_of(cls),
    sname,
    [&] (const ClassInfo2& cinfo) {
      if (sname) {
        for (auto const& prop : cinfo.cls->properties) {
          if (prop.name != sname) continue;
          // We found a property with the right name, but its
          // inaccessible from this context (or not even static). This
          // mutation will fail, so we don't need to modify the type.
          if (!(prop.attrs & AttrStatic) ||
              !static_is_accessible(ctxCls, &cinfo, prop)) {
            ITRACE(
              6, "{}::${} found but inaccessible\n",
              cinfo.cls->name, sname
            );
            addResult(notFound());
            return;
          }
          // Mutations to AttrConst properties will fail as well, unless
          // it we want to override that behavior.
          if (!ignoreConst && (prop.attrs & AttrIsConst)) {
            ITRACE(
              6, "{}:${} found but const\n",
              cinfo.cls->name, sname
            );
            addResult(notFound());
            return;
          }
          if (mustBeReadOnly && !(prop.attrs & AttrIsReadonly)) {
            ITRACE(
              6, "{}:${} found but is mutable and must be readonly\n",
              cinfo.cls->name, sname
            );
            addResult(notFound());
            return;
          }

          auto r = merge(prop, cinfo);
          ITRACE(6, "including {}:${} {}\n", cinfo.cls->name, prop.name, show(r));
          addResult(std::move(r));
          return;
        }

        addResult(notFound());
        return;
      }

      addResult(notFound());
      for (auto const& prop : cinfo.cls->properties) {
        if (!(prop.attrs & AttrStatic) ||
            !static_is_accessible(ctxCls, &cinfo, prop)) {
          ITRACE(
            6, "skipping inaccessible {}::${}\n",
            cinfo.cls->name, prop.name
          );
          continue;
        }

        auto r = merge(prop, cinfo);
        ITRACE(6, "including {}:${} {}\n", cinfo.cls->name, prop.name, show(r));
        addResult(std::move(r));
      }
    },
    [&] {
      if (!result.has_value()) {
        if (!iresult.has_value()) {
          iresult.emplace(notFound());
        } else {
          *iresult &= notFound();
        }
      } else if (!iresult.has_value()) {
        iresult = std::move(result);
      } else {
        *iresult &= *result;
      }
      result.reset();
    },
    [&] { addResult(notFound()); }
  );

  if (!full) return unknownCls();

  if (iresult.has_value()) {
    assertx(!result.has_value());
    ITRACE(4, "union -> {}\n", show(*iresult));
    return *iresult;
  }
  if (result.has_value()) {
    ITRACE(4, "union -> {}\n", show(*result));
    return *result;
  }

  ITRACE(6, "nothing found\n");
  return notFound();
}

void AnalysisIndex::refine_constants(const FuncAnalysisResult& fa) {
  assertx(m_data->mode != Mode::Final);

  auto const& func = *fa.ctx.func;
  if (func.cls) return;

  auto const name = Constant::nameFromFuncName(func.name);
  if (!name) return;

  auto const cnsPtr = folly::get_ptr(m_data->constants, name);
  always_assert_flog(
    cnsPtr,
    "Attempting to refine constant {} "
    "which we don't have meta-data for",
    name
  );
  auto const cns = cnsPtr->first;
  auto const val = tv(fa.inferredReturn);
  if (!val) {
    always_assert_flog(
      type(cns->val) == KindOfUninit,
      "Constant value invariant violated in {}.\n"
      "    Value went from {} to {}",
      name,
      show(from_cell(cns->val)),
      show(fa.inferredReturn)
    );
    return;
  }

  if (type(cns->val) != KindOfUninit) {
    always_assert_flog(
      equal(from_cell(cns->val), fa.inferredReturn),
      "Constant value invariant violated in {}.\n"
      "    Value went from {} to {}",
      name,
      show(from_cell(cns->val)),
      show(fa.inferredReturn)
    );
  } else {
    always_assert_flog(
      !m_data->frozen,
      "Attempting to refine constant {} to {} when index is frozen",
      name,
      show(fa.inferredReturn)
    );
    cns->val = *val;
    m_data->deps->update(*cns);
  }
}

void AnalysisIndex::refine_class_constants(const FuncAnalysisResult& fa) {
  assertx(m_data->mode != Mode::Final);

  auto const resolved = fa.resolvedInitializers.left();
  if (!resolved || resolved->empty()) return;

  assertx(fa.ctx.func->cls);
  auto& constants = fa.ctx.func->cls->constants;

  for (auto const& c : *resolved) {
    assertx(c.first < constants.size());
    auto& cns = constants[c.first];
    assertx(cns.kind == ConstModifierFlags::Kind::Value);
    always_assert(cns.val.has_value());
    always_assert(type(*cns.val) == KindOfUninit);

    auto cinfo = fa.ctx.func->cls->cinfo;
    if (auto const val = tv(c.second.type)) {
      assertx(type(*val) != KindOfUninit);
      always_assert_flog(
        !m_data->frozen,
        "Attempting to refine class constant {}::{} to {} "
        "when index is frozen",
        fa.ctx.func->cls->name,
        cns.name,
        show(c.second.type)
      );
      cns.val = *val;
      if (cinfo) cinfo->inferred.clsConstantInfo.erase(cns.name);
      m_data->deps->update(
        cns,
        ConstIndex { fa.ctx.func->cls->name, c.first }
      );
    } else if (cinfo) {
      auto old = folly::get_default(
        cinfo->inferred.clsConstantInfo,
        cns.name,
        ClsConstInfo{ TInitCell, 0 }
      );
      old.type = unserialize_type(std::move(old.type));

      if (c.second.type.strictlyMoreRefined(old.type)) {
        always_assert(c.second.refinements > old.refinements);
        always_assert_flog(
          !m_data->frozen,
          "Attempting to refine class constant {}::{} to {} "
          "when index is frozen",
          cinfo->name,
          cns.name,
          show(c.second.type)
        );
        cinfo->inferred.clsConstantInfo.insert_or_assign(
          cns.name,
          ClsConstInfo {
            serialize_type(c.second.type),
            c.second.refinements
          }
        );
        m_data->deps->update(cns, ConstIndex { cinfo->name, c.first });
      } else {
        always_assert_flog(
          c.second.type.moreRefined(old.type),
          "Class constant type invariant violated for {}::{}\n"
          "    {} is not at least as refined as {}\n",
          fa.ctx.func->cls->name,
          cns.name,
          show(c.second.type),
          show(old.type)
        );
      }
    }
  }
}

void AnalysisIndex::refine_return_info(const FuncAnalysisResult& fa) {
  assertx(m_data->mode != Mode::Final);

  auto const& func = *fa.ctx.func;
  auto& finfo = func_info(*m_data, func);

  auto changes = AnalysisDeps::Type::None;

  auto const oldReturnTy = unserialize_type(finfo.inferred.returnTy);
  if (fa.inferredReturn.strictlyMoreRefined(oldReturnTy)) {
    if (finfo.inferred.returnRefinements < options.returnTypeRefineLimit) {
      finfo.inferred.returnTy = serialize_type(fa.inferredReturn);
      finfo.inferred.returnRefinements += fa.localReturnRefinements + 1;
      if (finfo.inferred.returnRefinements > options.returnTypeRefineLimit) {
        FTRACE(
          1, "maxed out return type refinements at {} {}\n",
          func.unit, func_fullname(func)
        );
      }
      changes |= AnalysisDeps::Type::RetType;
      if (is_scalar(finfo.inferred.returnTy)) {
        changes |= AnalysisDeps::Type::ScalarRetType;
      }
    } else {
      FTRACE(
        1, "maxed out return type refinements at {} {}\n",
        func.unit, func_fullname(func)
      );
    }
  } else {
    always_assert_flog(
      fa.inferredReturn.moreRefined(oldReturnTy),
      "Index return type invariant violated in {} {}.\n"
      "   {} is not at least as refined as {}\n",
      func.unit, func_fullname(func),
      show(fa.inferredReturn),
      show(oldReturnTy)
    );
  }

  always_assert_flog(
    !finfo.inferred.effectFree || fa.effectFree,
    "Index effect-free invariant violated in {} {}.\n"
    "    Went from true to false\n",
    func.unit,
    func_fullname(func)
  );

  if (finfo.inferred.effectFree != fa.effectFree) {
    finfo.inferred.effectFree = fa.effectFree;
    changes |= AnalysisDeps::Type::RetType;
  }

  always_assert_flog(
    canSuspendUpdateAllowed(fa.canSuspend, finfo.inferred.canSuspend),
    "Index canSuspend changed incompatibly in {} {} ({} to {}).\n",
    func.unit,
    func_fullname(func),
    finfo.inferred.canSuspend ? "yes" : "no",
    fa.canSuspend ? "yes" : "no"
  );

  if (finfo.inferred.canSuspend != fa.canSuspend) {
    finfo.inferred.canSuspend = fa.canSuspend;
    changes |= AnalysisDeps::Type::RetType;
  }

  auto const unusedParams = ~fa.usedParams;
  if (finfo.inferred.unusedParams != unusedParams) {
    always_assert_flog(
      (finfo.inferred.unusedParams | unusedParams) == unusedParams,
      "Index unused params decreased in {} {}.\n",
      func.unit, func_fullname(func)
    );
    finfo.inferred.unusedParams = unusedParams;
    changes |= AnalysisDeps::Type::UnusedParams;
  }

  if (finfo.inferred.retParam == NoLocalId && fa.retParam != NoLocalId) {
    // This is just a heuristic; it doesn't mean that the value passed
    // in was returned, but that the value of the parameter at the
    // point of the RetC was returned. We use it to make (heuristic)
    // decisions about whether to do inline interps, so we only allow
    // it to change once. (otherwise later passes might not do the
    // inline interp, and get worse results, which breaks
    // monotonicity).
    finfo.inferred.retParam = fa.retParam;
    changes |= AnalysisDeps::Type::RetParam;
  }

  always_assert_flog(
    !m_data->frozen || changes == AnalysisDeps::Type::None,
    "Attempting to refine return info for {} {} ({}) "
    "when index is frozen",
    func.unit,
    func_fullname(func),
    show(changes)
  );

  if (changes & AnalysisDeps::Type::RetType) {
    if (auto const name = Constant::nameFromFuncName(func.name)) {
      auto const cns = folly::get_ptr(m_data->constants, name);
      always_assert_flog(
        cns,
        "Attempting to update constant {} type, but constant is not present!",
        name
      );
      m_data->deps->update(*cns->first);
    }
  }

  if (changes != AnalysisDeps::Type::None &&
      fa.reanalyzeOnUpdate) {
    ITRACE(2, "Updated return info for {} in a way that requires re-analysis\n",
           func_fullname(*fa.ctx.func));
    m_data->worklist.schedule(fc_from_context(fa.ctx, *m_data));
  }

  m_data->deps->update(func, changes);
}

void AnalysisIndex::refine_closure_use_vars(const FuncAnalysisResult& fa) {
  assertx(m_data->mode != Mode::Final);

  for (auto const& [cls, vars] : fa.closureUseTypes) {
    assertx(is_closure(*cls));

    if constexpr (debug) {
      for (size_t i = 0; i < vars.size(); ++i) {
        always_assert_flog(
          equal(vars[i], unctx(vars[i])),
          "Closure {} cannot have a used var with a context dependent type",
          cls->name
        );
      }
    }

    if (!cls->cinfo) continue;

    auto& current = cls->cinfo->inferred.useVars;
    current.reserve(vars.size());

    auto changed = false;
    for (size_t i = 0, size = vars.size(); i < size; ++i) {
      auto const old = unserialize_type(current.get_default(i, TCell));
      if (vars[i].strictSubtypeOf(old)) {
        current.ensure(i, TCell) = serialize_type(vars[i]);
        changed = true;
      } else {
        always_assert_flog(
          vars[i].moreRefined(old),
          "Index closure use-var invariant violated for {}.\n"
          "   {} is not at least as refined as {}\n",
          cls->name,
          show(vars[i]),
          show(old)
        );
      }
    }

    always_assert_flog(
      !m_data->frozen || !changed,
      "Attempting to refine closure use-var info for {} "
      "when index is frozen",
      cls->name
    );

    if (changed) {
      m_data->deps->update(*cls, AnalysisDeps::Type::UseVars);
    }
  }
}

void AnalysisIndex::refine_private_propstate(const php::Class& cls,
                                             const PropState& from,
                                             PropState& to) const {
  assertx(!from.empty());
  auto const DEBUG_ONLY wasEmpty = to.empty();

  for (auto const& prop : cls.properties) {
    auto const newElem = folly::get_ptr(from, prop.name);
    if (!newElem) continue;

    if (!to.contains(prop.name)) {
      assertx(wasEmpty);
      to.emplace(
        prop.name,
        PropStateElem{
          TCell,
          newElem->tc,
          newElem->attrs,
          true
        }
      );
    }

    assertx(to.contains(prop.name));
    auto& oldElem = to[prop.name];
    assertx(oldElem.tc == newElem->tc);

    auto const oldT = unserialize_type(oldElem.ty);
    auto newT = unserialize_type(newElem->ty);

    auto changed = false;

    if (newT.strictlyMoreRefined(oldT)) {
      oldElem.ty = serialize_type(std::move(newT));
      changed = true;
    } else {
      always_assert_flog(
        newT.moreRefined(oldT),
        "Property refinement failed on {}::${} -- {} was not a subtype of {}\n",
        cls.name,
        prop.name,
        show(newT),
        show(oldT)
      );
    }

    if (newElem->everModified) {
      always_assert_flog(
        oldElem.everModified,
        "Property refinement failed on {}::${} -- "
        "ever-modified flag went from false to true\n",
        cls.name, prop.name
      );
    } else if (oldElem.everModified) {
      oldElem.everModified = false;
      changed = true;
    }

    if (changed) {
      always_assert_flog(
        !m_data->frozen,
        "Attempting to update property {}::${} when index is frozen",
        cls.name, prop.name
      );
      m_data->deps->update(cls, prop);
    }
  }
}

void AnalysisIndex::refine_private_props(const ClassAnalysis& ca) {
  assertx(m_data->mode != Mode::Final);
  assertx(ca.ctx.cls);

  if (!ca.ctx.cls->cinfo) return;
  if (ca.privateProperties.empty()) return;
  assertx(!is_used_trait(*ca.ctx.cls));

  refine_private_propstate(
    *ca.ctx.cls,
    ca.privateProperties,
    ca.ctx.cls->cinfo->inferred.privateProps
  );
}

void AnalysisIndex::refine_private_statics(const ClassAnalysis& ca) {
  assertx(m_data->mode != Mode::Final);
  assertx(ca.ctx.cls);

  if (!ca.ctx.cls->cinfo) return;
  if (ca.privateStatics.empty()) return;
  assertx(!is_used_trait(*ca.ctx.cls));

  // We can't store context dependent types in private statics since
  // they could be accessed using different contexts.
  //
  // I don't think this is needed anymore.
  auto cleaned = ca.privateStatics;
  for (auto& [name, elem] : cleaned) {
    elem.ty = unctx(unserialize_type(std::move(elem.ty)));
  }

  refine_private_propstate(
    *ca.ctx.cls,
    cleaned,
    ca.ctx.cls->cinfo->inferred.privateStatics
  );
}

void AnalysisIndex::update_prop_initial_values(const FuncAnalysisResult& fa) {
  assertx(m_data->mode != Mode::Final);

  auto const resolved = fa.resolvedInitializers.right();
  if (!resolved || resolved->empty()) return;

  assertx(fa.ctx.func->cls);
  auto& props = const_cast<php::Class*>(fa.ctx.func->cls)->properties;

  auto changed = false;
  auto changedInitialVal = false;
  for (auto const& [idx, info] : *resolved) {
    assertx(idx < props.size());
    auto& prop = props[idx];

    if (info.satisfies) {
      if (!(prop.attrs & AttrInitialSatisfiesTC)) {
        always_assert_flog(
          !m_data->frozen,
          "Attempting to update AttrInitialSatisfiesTC for {}::{} "
          "when index is frozen",
          fa.ctx.func->cls->name,
          prop.name
        );
        attribute_setter(prop.attrs, true, AttrInitialSatisfiesTC);
        changed = true;
      }
    } else {
      always_assert_flog(
        !(prop.attrs & AttrInitialSatisfiesTC),
        "AttrInitialSatisfiesTC invariant violated for {}::{}\n"
        "  Went from true to false",
        fa.ctx.func->cls->name, prop.name
      );
    }

    always_assert_flog(
      IMPLIES(!(prop.attrs & AttrDeepInit), !info.deepInit),
      "AttrDeepInit invariant violated for {}::{}\n"
      "  Went from false to true",
      fa.ctx.func->cls->name, prop.name
    );
    if (bool(prop.attrs & AttrDeepInit) != info.deepInit) {
      always_assert_flog(
        !m_data->frozen,
        "Attempting to update AttrDeepInit for {}::{} "
        "when index is frozen",
        fa.ctx.func->cls->name,
        prop.name
      );
      attribute_setter(prop.attrs, info.deepInit, AttrDeepInit);
    }

    if (type(info.val) != KindOfUninit) {
      always_assert_flog(
        !m_data->frozen,
        "Attempting to update property initial value for {}::{} "
        "to {} when index is frozen",
        fa.ctx.func->cls->name,
        prop.name,
        show(from_cell(info.val))
      );
      if (type(prop.val) == KindOfUninit) {
        prop.val = info.val;
        changedInitialVal = true;
      } else {
        always_assert_flog(
          equal(from_cell(prop.val), from_cell(info.val)),
          "Property initial value invariant violated for {}::{}\n"
          "  Value went from {} to {}",
          fa.ctx.func->cls->name, prop.name,
          show(from_cell(prop.val)), show(from_cell(info.val))
        );
      }
    } else {
      always_assert_flog(
        type(prop.val) == KindOfUninit,
        "Property initial value invariant violated for {}::{}\n"
        " Value went from {} to not set",
        fa.ctx.func->cls->name, prop.name,
        show(from_cell(prop.val))
      );
    }
  }

  if (changedInitialVal) {
    ITRACE(
      2, "Updated property init info for {} in a way that requires re-analysis\n",
      fa.ctx.func->cls->name
    );
    m_data->worklist.schedule(fc_from_context(fa.ctx, *m_data));
    m_data->deps->update(
      *fa.ctx.func->cls,
      AnalysisDeps::Type::PropInitVals
    );
  }

  if (!changed) return;

  auto const cinfo = fa.ctx.func->cls->cinfo;
  if (!cinfo) return;

  assertx(cinfo->hasBadInitialPropValues);
  auto const noBad = std::all_of(
    begin(props), end(props),
    [] (const php::Prop& prop) {
      return bool(prop.attrs & AttrInitialSatisfiesTC);
    }
  );

  if (noBad) {
    cinfo->hasBadInitialPropValues = false;
    m_data->deps->update(
      *cinfo->cls,
      AnalysisDeps::Type::ClassInitMightRaise
    );
  }
}

void AnalysisIndex::update_type_consts(const ClassAnalysis& analysis) {
  assertx(m_data->mode != Mode::Final);

  if (analysis.resolvedTypeConsts.empty()) return;

  always_assert_flog(
    !m_data->frozen,
    "Attempting to update type constants for {} when index is frozen",
    analysis.ctx.cls->name
  );

  auto const cls = const_cast<php::Class*>(analysis.ctx.cls);
  auto const cinfo = cls->cinfo;
  if (!cinfo) return;

  for (auto const& update : analysis.resolvedTypeConsts) {
    auto const srcCls = folly::get_default(m_data->classes, update.from.cls);
    assertx(srcCls);
    assertx(update.from.idx < srcCls->constants.size());

    auto& newCns = [&] () -> php::Const& {
      auto& srcCns = srcCls->constants[update.from.idx];
      if (srcCls == cls) {
        assertx(!srcCns.resolvedTypeStructure ||
                srcCns.resolvedTypeStructure == update.resolved);
        return srcCns;
      }
      cinfo->clsConstants[srcCns.name] =
        ClassInfo2::ConstIndexAndKind {
         ConstIndex { cinfo->name, (ConstIndex::Idx)cls->constants.size() },
         srcCns.kind
      };
      cls->constants.emplace_back(srcCns);
      return cls->constants.back();
    }();

    newCns.resolvedTypeStructure = update.resolved;
    newCns.contextInsensitive = update.contextInsensitive;
    newCns.invariance = update.invariance;
    newCns.resolvedLocally = true;
  }
}

void AnalysisIndex::update_bytecode(FuncAnalysisResult& fa) {
  assertx(m_data->mode != Mode::Final);

  auto func = php::WideFunc::mut(const_cast<php::Func*>(fa.ctx.func));
  auto const update = HHBBC::update_bytecode(func, std::move(fa.blockUpdates));
  if (update == UpdateBCResult::None) return;

  always_assert_flog(
    !m_data->frozen,
    "Attempting to update bytecode for {} when index is frozen",
    func_fullname(*fa.ctx.func)
  );

  if (fa.reanalyzeOnUpdate ||
      update == UpdateBCResult::ChangedAnalyze ||
      fa.ctx.func->name == s_86cinit.get()) {
    ITRACE(2, "Updated bytecode for {} in a way that requires re-analysis\n",
           func_fullname(*fa.ctx.func));
    m_data->worklist.schedule(fc_from_context(fa.ctx, *m_data));
  }

  m_data->deps->update(*fa.ctx.func, AnalysisDeps::Type::Bytecode);
}

void AnalysisIndex::update_type_aliases(const UnitAnalysis& ua) {
  assertx(m_data->mode != Mode::Final);
  assertx(ua.ctx.unit);
  if (ua.resolvedTypeAliases.empty()) return;

  always_assert_flog(
    !m_data->frozen,
    "Attempting to update type-aliases for unit {} when index is frozen\n",
    ua.ctx.unit
  );

  auto const& unit = lookup_unit(ua.ctx.unit);
  for (auto const& update : ua.resolvedTypeAliases) {
    assertx(update.idx < unit.typeAliases.size());
    auto& ta = *unit.typeAliases[update.idx];
    ta.resolvedTypeStructure = update.resolved;
    ta.resolvedLocally = true;
  }
}

// Finish using the AnalysisIndex and calculate the output to be
// returned back from the job.
AnalysisIndex::Output AnalysisIndex::finish() {
  assertx(m_data->mode != Mode::Final);
  assertx(m_data->frozen);

  Variadic<AnalysisIndexBundle> bundles;
  AnalysisOutput::Meta meta;

  // Remove any 86cinits that are now unneeded.
  meta.removedFuncs = strip_unneeded_constant_inits(*m_data);

  auto const moveNewAuxs = [&] (AuxClassGraphs& auxs) {
    auxs.noChildren = std::move(auxs.newNoChildren);
    auxs.withChildren = std::move(auxs.newWithChildren);
  };

  TSStringSet keepClasses;
  for (auto const [n, c] : m_data->classes) {
    if (!m_data->toReport.contains(c)) continue;

    keepClasses.emplace(n);
    for (auto const& clo : c->closures) {
      keepClasses.emplace(clo->name);
    }

    mark_fixed_class_constants(*c, *m_data);
    always_assert(
      meta.cnsBases.emplace(n, record_cns_bases(*c, *m_data)).second
    );

    if (debug && is_closure(*c)) {
      auto const d = m_data->deps->get(c);
      always_assert(!d || d->empty());
    }
    meta.classDeps.emplace(n, m_data->deps->take(c));
    for (auto const& clo : c->closures) {
      assertx(m_data->deps->take(clo.get()).empty());
      mark_fixed_class_constants(*clo, *m_data);
    }
    if (auto cinfo = folly::get_default(m_data->cinfos, n)) {
      moveNewAuxs(cinfo->auxClassGraphs);
      if (debug) {
        always_assert(IMPLIES(is_closure(*c), cinfo->retained.empty()));
        for (auto const& clo : cinfo->closures) {
          always_assert(clo->retained.empty());
        }
      }
      cinfo->retained.flip();
    }
  }

  FSStringSet keepFuncs;
  for (auto const [n, f] : m_data->funcs) {
    if (!m_data->toReport.contains(f)) continue;
    keepFuncs.emplace(n);
    meta.funcDeps.emplace(n, m_data->deps->take(f));

    auto const closures = folly::get_ptr(m_data->funcToClosures, f);
    if (closures) {
      for (auto const& clo : *closures) keepClasses.emplace(clo->name);
    }

    auto const finfo = folly::get_default(m_data->finfos, n);
    always_assert(finfo);
    if (finfo->auxClassGraphs) moveNewAuxs(*finfo->auxClassGraphs);
    finfo->retained.flip();
  }

  SStringSet keepUnits;
  for (auto const [n, u] : m_data->units) {
    if (!m_data->toReport.contains(u)) continue;
    keepUnits.emplace(n);
    meta.unitDeps.emplace(n, m_data->deps->take(u));
    mark_fixed_unit(*u, m_data->deps->getChanges());
  }

  SStringSet keepConstants;
  for (auto const& [_, p] : m_data->constants) {
    if (!m_data->toReport.contains(p.second) &&
        !meta.removedFuncs.contains(Constant::funcNameFromName(p.first->name))) {
      continue;
    }
    keepConstants.emplace(p.first->name);
  }

  for (auto& b : m_data->reportBundles) {
    for (auto& bc : b->classBytecode) {
      auto cls = folly::get_default(m_data->classes, bc->cls);
      always_assert(cls);

      size_t idx = 0;
      for (auto& meth : cls->methods) {
        assertx(idx < bc->methodBCs.size());
        auto& methBC = bc->methodBCs[idx++];
        always_assert(methBC.name == meth->name);
        methBC.bc = std::move(meth->rawBlocks);
      }
      for (auto& clo : cls->closures) {
        assertx(idx < bc->methodBCs.size());
        auto& methBC = bc->methodBCs[idx++];
        assertx(clo->methods.size() == 1);
        always_assert(methBC.name == clo->methods[0]->name);
        methBC.bc = std::move(clo->methods[0]->rawBlocks);
      }
      assertx(idx == bc->methodBCs.size());
    }

    for (auto& bc : b->funcBytecode) {
      auto func = folly::get_default(m_data->funcs, bc->name);
      always_assert(func);
      bc->bc = std::move(func->rawBlocks);
    }
  }

  bundles.vals.reserve(m_data->reportBundles.size());
  for (auto& b : m_data->reportBundles) {
    AnalysisIndexBundle aib;
    aib.ptr = decltype(aib.ptr){b.release()};
    bundles.vals.emplace_back(std::move(aib));
  }

  meta.changed = std::move(m_data->deps->getChanges());
  meta.changed.filter(keepClasses, keepFuncs, keepUnits, keepConstants);

  return std::make_tuple(std::move(bundles), std::move(meta));
}

//////////////////////////////////////////////////////////////////////

bool AnalysisIndexAdaptor::frozen() const {
  return index.frozen();
}

void AnalysisIndexAdaptor::push_context(const Context& ctx) const {
  index.push_context(ctx);
}

void AnalysisIndexAdaptor::pop_context() const {
  index.pop_context();
}

bool AnalysisIndexAdaptor::set_in_type_cns(bool b) const {
  return index.set_in_type_cns(b);
}

const php::Unit* AnalysisIndexAdaptor::lookup_func_unit(const php::Func& func) const {
  return &index.lookup_func_unit(func);
}
const php::Unit*
AnalysisIndexAdaptor::lookup_func_original_unit(const php::Func& func) const {
  return &index.lookup_func_original_unit(func);
}
const php::Unit* AnalysisIndexAdaptor::lookup_class_unit(const php::Class& cls) const {
  return &index.lookup_class_unit(cls);
}
const php::Class* AnalysisIndexAdaptor::lookup_const_class(const php::Const& cns) const {
  return index.lookup_const_class(cns);
}
const php::Class* AnalysisIndexAdaptor::lookup_closure_context(const php::Class& cls) const {
  return &index.lookup_closure_context(cls);
}
const php::Class* AnalysisIndexAdaptor::lookup_class(SString c) const {
  return index.lookup_class(c);
}

CompactVector<const php::Func*>
AnalysisIndexAdaptor::lookup_extra_methods(const php::Class& c) const {
  return index.lookup_extra_methods(c);
}

void AnalysisIndexAdaptor::for_each_unit_func(
  const php::Unit& u,
  std::function<void(const php::Func&)> f
) const {
  index.for_each_unit_func(u, std::move(f));
}
void AnalysisIndexAdaptor::for_each_unit_func_mutable(
  php::Unit& u,
  std::function<void(php::Func&)> f
) {
  index.for_each_unit_func_mutable(u, std::move(f));
}
void AnalysisIndexAdaptor::for_each_unit_class(
  const php::Unit& u,
  std::function<void(const php::Class&)> f
) const {
  index.for_each_unit_class(u, std::move(f));
}
void AnalysisIndexAdaptor::for_each_unit_class_mutable(
  php::Unit& u,
  std::function<void(php::Class&)> f
) {
  index.for_each_unit_class_mutable(u, std::move(f));
}

Optional<res::Class> AnalysisIndexAdaptor::resolve_class(SString n) const {
  return index.resolve_class(n);
}
Optional<res::Class>
AnalysisIndexAdaptor::resolve_class(const php::Class& c) const {
  return index.resolve_class(c);
}
std::pair<const php::TypeAlias*, bool>
AnalysisIndexAdaptor::lookup_type_alias(SString n) const {
  return index.lookup_type_alias(n);
}
Index::ClassOrTypeAlias
AnalysisIndexAdaptor::lookup_class_or_type_alias(SString n) const {
  return index.lookup_class_or_type_alias(n);
}

res::Func AnalysisIndexAdaptor::resolve_func_or_method(const php::Func& f) const {
  return index.resolve_func_or_method(f);
}
res::Func AnalysisIndexAdaptor::resolve_func(SString f) const {
  return index.resolve_func(f);
}
res::Func AnalysisIndexAdaptor::resolve_method(Context,
                                               const Type& t,
                                               SString n) const {
  return index.resolve_method(t, n);
}
res::Func AnalysisIndexAdaptor::resolve_ctor(const Type& obj) const {
  return index.resolve_ctor(obj);
}

std::vector<std::pair<SString, ClsConstInfo>>
AnalysisIndexAdaptor::lookup_class_constants(const php::Class& cls) const {
  return index.lookup_class_constants(cls);
}

ClsConstLookupResult
AnalysisIndexAdaptor::lookup_class_constant(Context,
                                            const Type& cls,
                                            const Type& name) const {
  return index.lookup_class_constant(cls, name);
}

ClsTypeConstLookupResult
AnalysisIndexAdaptor::lookup_class_type_constant(
  const Type& cls,
  const Type& name,
  const Index::ClsTypeConstLookupResolver& resolver
) const {
  return index.lookup_class_type_constant(cls, name, resolver);
}

ClsTypeConstLookupResult
AnalysisIndexAdaptor::lookup_class_type_constant(const php::Class& ctx,
                                                 SString n,
                                                 ConstIndex idx) const {
  return index.lookup_class_type_constant(ctx, n, idx);
}

std::vector<std::pair<SString, ConstIndex>>
AnalysisIndexAdaptor::lookup_flattened_class_type_constants(
  const php::Class& cls
) const {
  return index.lookup_flattened_class_type_constants(cls);
}

Type AnalysisIndexAdaptor::lookup_constant(Context, SString n) const {
  return index.lookup_constant(n);
}
bool AnalysisIndexAdaptor::func_depends_on_arg(const php::Func* f,
                                               size_t arg) const {
  return index.func_depends_on_arg(*f, arg);
}
Index::ReturnType
AnalysisIndexAdaptor::lookup_foldable_return_type(Context,
                                                  const CallContext& callee) const {
  return index.lookup_foldable_return_type(callee);
}
Index::ReturnType AnalysisIndexAdaptor::lookup_return_type(Context,
                                                           MethodsInfo* methods,
                                                           res::Func func,
                                                           Dep) const {
  return index.lookup_return_type(methods, func);
}
Index::ReturnType AnalysisIndexAdaptor::lookup_return_type(Context,
                                                           MethodsInfo* methods,
                                                           const CompactVector<Type>& args,
                                                           const NamedArgNameVec* argNames,
                                                           const Type& context,
                                                           res::Func func,
                                                           Dep) const {
  return index.lookup_return_type(methods, args, argNames, context, func);
}

std::pair<Index::ReturnType, size_t>
AnalysisIndexAdaptor::lookup_return_type_raw(const php::Func* f) const {
  return index.lookup_return_type_raw(*f);
}
CompactVector<Type>
AnalysisIndexAdaptor::lookup_closure_use_vars(const php::Func& f) const {
  return index.lookup_closure_use_vars(f);
}
CompactVector<Type>
AnalysisIndexAdaptor::lookup_closure_use_vars_raw(const php::Func& f) const {
  return index.lookup_closure_use_vars_raw(f);
}

PropState AnalysisIndexAdaptor::lookup_private_props(const php::Class* cls,
                                                     bool) const {
  return index.lookup_private_props(*cls);
}
PropState AnalysisIndexAdaptor::lookup_private_statics(const php::Class* cls,
                                                       bool) const {
  return index.lookup_private_statics(*cls);
}
PropState AnalysisIndexAdaptor::lookup_public_statics(const php::Class* cls) const {
  return index.lookup_public_statics(*cls);
}

PropLookupResult AnalysisIndexAdaptor::lookup_static(Context ctx,
                                                     const PropertiesInfo& p,
                                                     const Type& c,
                                                     const Type& n) const {
  return index.lookup_static(ctx, p, c, n);
}

Type AnalysisIndexAdaptor::lookup_public_prop(const Type& obj,
                                              const Type& name) const {
  return index.lookup_public_prop(obj, name);
}

PropMergeResult
AnalysisIndexAdaptor::merge_static_type(Context ctx,
                                        PublicSPropMutations& publicMutations,
                                        PropertiesInfo& privateProps,
                                        const Type& cls,
                                        const Type& name,
                                        const Type& val,
                                        bool checkUB,
                                        bool ignoreConst,
                                        bool mustBeReadOnly) const {
  return index.merge_static_type(
    ctx,
    publicMutations,
    privateProps,
    cls,
    name,
    val,
    checkUB,
    ignoreConst,
    mustBeReadOnly
  );
}

Slot AnalysisIndexAdaptor::lookup_iface_vtable_slot(const php::Class* c) const {
  return index.lookup_iface_vtable_slot(*c);
}

bool AnalysisIndexAdaptor::tracking_public_sprops() const {
  return index.tracking_public_sprops();
}

//////////////////////////////////////////////////////////////////////

}
