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
#include "hphp/hhbbc/index/build.h"
#include "hphp/hhbbc/index/internal.h"

#include "hphp/hhbbc/interp.h"
#include "hphp/hhbbc/unit-util.h"

namespace HPHP::HHBBC {

TRACE_SET_MOD(hhbbc_index)

//////////////////////////////////////////////////////////////////////

using namespace extern_worker;
namespace coro = folly::coro;

//////////////////////////////////////////////////////////////////////

namespace {

using IndexData = Index::IndexData;

//////////////////////////////////////////////////////////////////////

Index::Input::UnitMeta make_native_unit_meta(IndexData& index) {
  auto unit = make_native_unit();
  auto const name = unit->filename;

  std::vector<std::pair<SString, bool>> constants;
  constants.reserve(unit->constants.size());
  for (auto const& cns : unit->constants) {
    constants.emplace_back(cns->name, type(cns->val) == KindOfUninit);
  }

  auto unitRef = coro::blockingWait(index.client->store(std::move(unit)));
  Index::Input::UnitMeta meta{ std::move(unitRef), name };
  meta.constants = std::move(constants);
  return meta;
}

}

// Set up the async state, populate the (initial) table of
// extern-worker refs in the Index, and build some metadata needed for
// class flattening.
IndexFlattenMetadata make_remote(IndexData& index,
                                 Config config,
                                 Index::Input input,
                                 std::unique_ptr<TicketExecutor> executor,
                                 std::unique_ptr<Client> client,
                                 DisposeCallback dispose) {
  trace_time tracer("make remote", index.sample);
  tracer.ignore_client_stats();

  assertx(input.classes.size() == input.classBC.size());
  assertx(input.funcs.size() == input.funcBC.size());

  index.executor = std::move(executor);
  index.client = std::move(client);
  index.disposeClient = std::move(dispose);

  // Kick off the storage of the global config. We'll start early so
  // it will (hopefully) be done before we need it.
  index.configRef = std::make_unique<CoroAsyncValue<Ref<Config>>>(
    [&index, config = std::move(config)] () mutable {
      return index.client->store(std::move(config));
    },
    index.executor->sticky()
  );

  // Create a fake unit to store native constants and add it as an
  // input.
  input.units.emplace_back(make_native_unit_meta(index));

  IndexFlattenMetadata flattenMeta;
  SStringToOneT<LSString> methCallerUnits;

  flattenMeta.cls.reserve(input.classes.size());
  flattenMeta.allCls.reserve(input.classes.size());
  flattenMeta.allFuncs.reserve(input.funcs.size());

  // Add unit and class information to their appropriate tables. This
  // is also where we'll detect duplicate funcs and class names (which
  // should be caught earlier during parsing).
  for (auto& unit : input.units) {
    FTRACE(5, "unit {} -> {}\n", unit.name, unit.unit.id().toString());

    for (auto& typeMapping : unit.typeMappings) {
      auto const name = typeMapping.name;
      auto const isTypeAlias = typeMapping.isTypeAlias;
      always_assert_flog(
        flattenMeta.typeMappings.emplace(name, std::move(typeMapping)).second,
        "Duplicate type-mapping: {}",
        name
      );
      if (isTypeAlias) {
        always_assert(index.typeAliasToUnit.emplace(name, unit.name).second);
        index.unitsWithTypeAliases.emplace(unit.name);
      }
    }

    index.allUnits.emplace(unit.name);

    always_assert_flog(
      index.unitRefs.emplace(unit.name, std::move(unit.unit)).second,
      "Duplicate unit: {}",
      unit.name
    );

    always_assert(
      index.unitPredeps.emplace(unit.name, std::move(unit.predeps)).second
    );
    always_assert(
      index.unitCInitPredeps.emplace(
        unit.name,
        std::move(unit.cinitPredeps)
      ).second
    );

    for (auto const& [cnsName, hasInit] : unit.constants) {
      always_assert_flog(
        index.constantToUnit.emplace(
          cnsName,
          std::make_pair(unit.name, hasInit)
        ).second,
        "Duplicate constant: {}",
        cnsName
      );
    }
  }

  for (auto& cls : input.classes) {
    FTRACE(5, "class {} -> {}\n", cls.name, cls.cls.id().toString());
    always_assert_flog(
      index.classRefs.emplace(cls.name, std::move(cls.cls)).second,
      "Duplicate class: {}",
      cls.name
    );
    always_assert(index.classToUnit.emplace(cls.name, cls.unit).second);

    auto& meta = flattenMeta.cls[cls.name];
    if (cls.closureFunc) {
      assertx(cls.closures.empty());
      index.funcToClosures[cls.closureFunc].emplace(cls.name);
      index.closureToFunc.emplace(cls.name, cls.closureFunc);
      meta.isClosure = true;
    }
    index.classToClosures[cls.name].insert(
      begin(cls.closures),
      end(cls.closures)
    );
    for (auto const clo : cls.closures) {
      index.closureToClass.emplace(clo, cls.name);
    }

    meta.deps.insert(begin(cls.dependencies), end(cls.dependencies));
    meta.unresolvedTypes = std::move(cls.unresolvedTypes);
    meta.idx = flattenMeta.allCls.size();
    flattenMeta.allCls.emplace_back(cls.name);

    if (!meta.isClosure) index.allClassesToAnalyze.emplace(cls.name);

    if (cls.typeMapping) {
      auto const name = cls.typeMapping->name;
      always_assert_flog(
        flattenMeta.typeMappings.emplace(
          name, std::move(*cls.typeMapping)
        ).second,
        "Duplicate type-mapping: {}",
        name
      );
    }
  }

  // Funcs have an additional wrinkle, however. A func might be a meth
  // caller. Meth callers are special in that they might be present
  // (with the same name) in multiple units. However only one "wins"
  // and is actually emitted in the repo. We detect that here and
  // select a winner. The "losing" meth callers will be actually
  // removed from their unit after class flattening.
  for (auto& func : input.funcs) {
    FTRACE(5, "func {} -> {}\n", func.name, func.func.id().toString());

    if (func.methCaller) {
      // If this meth caller a duplicate of one we've already seen?
      auto const [existing, emplaced] =
        methCallerUnits.emplace(func.name, func.unit);
      if (!emplaced) {
        // It is. The duplicate shouldn't be in the same unit,
        // however.
        always_assert_flog(
          existing->second != func.unit,
          "Duplicate meth-caller {} in same unit {}",
          func.name,
          func.unit
        );
        // The winner is the one with the unit with the "lesser"
        // name. This is completely arbitrary.
        if (string_data_lt{}(func.unit, existing->second)) {
          // This one wins. Schedule the older entry for deletion and
          // take over it's position in the map.
          FTRACE(
            4, "  meth caller {} from unit {} taking priority over unit {}",
            func.name, func.unit, existing->second
          );
          flattenMeta.unitDeletions[existing->second].emplace_back(func.name);
          existing->second = func.unit;
          index.funcRefs.at(func.name) = std::move(func.func);
          index.funcToUnit.at(func.name) = func.unit;
        } else {
          // This one loses. Schedule it for deletion.
          flattenMeta.unitDeletions[func.unit].emplace_back(func.name);
        }
        continue;
      }
      // It's not. Treat it like anything else.
    }

    // If not a meth caller, treat it like anything else.
    always_assert_flog(
      index.funcRefs.emplace(func.name, std::move(func.func)).second,
      "Duplicate func: {}",
      func.name
    );

    index.funcToUnit.emplace(func.name, func.unit);
    index.allFuncs.emplace(func.name);

    auto& meta = flattenMeta.func[func.name];
    meta.unresolvedTypes = std::move(func.unresolvedTypes);

    flattenMeta.allFuncs.emplace_back(func.name);
  }

  for (auto& bc : input.classBC) {
    FTRACE(5, "class bytecode {} -> {}\n", bc.name, bc.bc.id().toString());

    always_assert_flog(
      index.classRefs.contains(bc.name),
      "Class bytecode for non-existent class {}",
      bc.name
    );
    always_assert_flog(
      index.classBytecodeRefs.emplace(bc.name, std::move(bc.bc)).second,
      "Duplicate class bytecode: {}",
      bc.name
    );
  }

  for (auto& bc : input.funcBC) {
    FTRACE(5, "func bytecode {} -> {}\n", bc.name, bc.bc.id().toString());

    always_assert_flog(
      index.funcRefs.contains(bc.name),
      "Func bytecode for non-existent func {}",
      bc.name
    );

    if (bc.methCaller) {
      // Only record this bytecode if it's associated meth-caller was
      // kept.
      auto const it = methCallerUnits.find(bc.name);
      always_assert_flog(
        it != end(methCallerUnits),
        "Bytecode for func {} is marked as meth-caller, "
        "but func is not a meth-caller",
        bc.name
      );
      auto const unit = it->second;
      if (bc.unit != unit) {
        FTRACE(
          4,
          "Bytecode for meth-caller func {} in unit {} "
          "skipped because the meth-caller was dropped\n",
          bc.name, bc.unit
        );
        continue;
      }
    } else {
      always_assert_flog(
        !methCallerUnits.contains(bc.name),
        "Bytecode for func {} is not marked as meth-caller, "
        "but func is a meth-caller",
        bc.name
      );
    }

    always_assert_flog(
      index.funcBytecodeRefs.emplace(bc.name, std::move(bc.bc)).second,
      "Duplicate func bytecode: {}",
      bc.name
    );
  }

  if constexpr (debug) {
    for (auto const f : special_builtins()) {
      always_assert_flog(
        index.funcRefs.contains(f) &&
        index.funcToUnit.contains(f),
        "{} is marked as a builtin, but does not exist",
        f
      );
    }

    for (auto const& [cns, unitAndInit] : index.constantToUnit) {
      if (!unitAndInit.second) continue;
      if (is_native_unit(unitAndInit.first)) continue;
      auto const initName = Constant::funcNameFromName(cns);
      always_assert_flog(
        index.funcRefs.contains(initName),
        "Constant {} is marked as having initialization func {}, "
        "but it does not exist",
        cns, initName
      );
    }
  }

  return flattenMeta;
}

//////////////////////////////////////////////////////////////////////

namespace {

void remote_func_info_to_local(IndexData& index,
                               const php::Func& func,
                               FuncInfo2& rfinfo) {
  assertx(func.name == rfinfo.name);
  auto finfo = func_info(index, &func);
  assertx(finfo->returnTy.is(BInitCell));
  finfo->returnTy = std::move(rfinfo.inferred.returnTy);
  finfo->returnRefinements = rfinfo.inferred.returnRefinements;
  finfo->retParam = rfinfo.inferred.retParam;
  finfo->effectFree = rfinfo.inferred.effectFree;
  finfo->canSuspend = rfinfo.inferred.canSuspend;
  finfo->unusedParams = rfinfo.inferred.unusedParams;
}

// Convert the FuncInfo2s we loaded from extern-worker into their
// equivalent FuncInfos.
void make_func_infos_local(IndexData& index,
                           std::vector<std::unique_ptr<FuncInfo2>> remote) {
  trace_time tracer{"make func-infos local"};
  tracer.ignore_client_stats();

  parallel::for_each(
    remote,
    [&] (const std::unique_ptr<FuncInfo2>& rfinfo) {
      auto const it = index.funcs.find(rfinfo->name);
      always_assert_flog(
        it != end(index.funcs),
        "Func-info for {} has no associated php::Func in index",
        rfinfo->name
      );
      remote_func_info_to_local(index, *it->second, *rfinfo);
    }
  );
}

// Convert the ClassInfo2s we loaded from extern-worker into their
// equivalent ClassInfos (and store it in the Index).
void make_class_infos_local(
  IndexData& index,
  std::vector<std::unique_ptr<ClassInfo2>> remote,
  std::vector<std::unique_ptr<FuncFamily2>> funcFamilies
) {
  trace_time tracer{"make class-infos local"};
  tracer.ignore_client_stats();

  assertx(index.allClassInfos.empty());
  assertx(index.classInfo.empty());

  // First create a ClassInfo for each ClassInfo2. Since a ClassInfo
  // can refer to other ClassInfos, we can't do much more at this
  // stage.
  auto newCInfos = parallel::map(
    remote,
    [&] (const std::unique_ptr<ClassInfo2>& in) {
      std::vector<std::unique_ptr<ClassInfo>> out;

      auto const make = [&] (const ClassInfo2& cinfo) {
        auto c = std::make_unique<ClassInfo>();
        auto const it = index.classes.find(cinfo.name);
        always_assert_flog(
          it != end(index.classes),
          "Class-info for {} has no associated php::Class in index",
          cinfo.name
        );
        c->cls = it->second;
        out.emplace_back(std::move(c));
      };

      make(*in);
      for (auto const& clo : in->closures) make(*clo);
      return out;
    }
  );

  // Build table mapping name to ClassInfo.
  for (auto& cinfos : newCInfos) {
    for (auto& cinfo : cinfos) {
      always_assert(
        index.classInfo.emplace(cinfo->cls->name, cinfo.get()).second
      );
      index.allClassInfos.emplace_back(std::move(cinfo));
    }
  }
  newCInfos.clear();
  newCInfos.shrink_to_fit();
  index.allClassInfos.shrink_to_fit();

  // Set AttrNoOverride to true for all methods. If we determine it's
  // actually overridden below, we'll clear it.
  initialize_method_no_override_attrs(*index.program);

  auto const get = [&] (SString name) {
    auto const it = index.classInfo.find(name);
    always_assert_flog(
      it != end(index.classInfo),
      "Class-info for {} not found in index",
      name
    );
    return it->second;
  };

  FFStateMap ffState;
  for (auto const& ff : funcFamilies) {
    always_assert(
      ffState.emplace(ff->m_id, std::make_unique<FFState>(*ff)).second
    );
  }

  std::mutex extraMethodLock;

  // Now that we can map name to ClassInfo, we can populate the rest
  // of the fields in each ClassInfo.
  parallel::for_each(
    remote,
    [&] (std::unique_ptr<ClassInfo2>& rcinfos) {
      auto const process = [&] (std::unique_ptr<ClassInfo2> rcinfo) {
        auto const cinfo = get(rcinfo->name);
        if (rcinfo->parent) cinfo->parent = get(rcinfo->parent);

        if (!(cinfo->cls->attrs & AttrNoExpandTrait)) {
          auto const traits = rcinfo->classGraph.usedTraits();
          cinfo->usedTraits.reserve(traits.size());
          for (auto const trait : traits) {
            cinfo->usedTraits.emplace_back(get(trait.name()));
          }
          cinfo->usedTraits.shrink_to_fit();
        }
        cinfo->traitProps = std::move(rcinfo->traitProps);

        cinfo->clsConstants.reserve(rcinfo->clsConstants.size());
        for (auto const& [name, cns] : rcinfo->clsConstants) {
          auto const it = index.classes.find(cns.idx.cls);
          always_assert_flog(
            it != end(index.classes),
            "php::Class for {} not found in index",
            name
          );
          cinfo->clsConstants.emplace(
            name,
            ClassInfo::ConstIndex { it->second, cns.idx.idx }
          );
        }

        for (size_t i = 0, size = cinfo->cls->constants.size(); i < size; ++i) {
          auto const& cns = cinfo->cls->constants[i];
          if (cns.kind != ConstModifierFlags::Kind::Value) continue;
          if (!cns.val.has_value())                    continue;
          if (cns.val->m_type != KindOfUninit)         continue;
          if (i >= cinfo->clsConstTypes.size()) {
            cinfo->clsConstTypes.resize(i+1, ClsConstInfo { TInitCell, 0 });
          }
          cinfo->clsConstTypes[i] = folly::get_default(
            rcinfo->inferred.clsConstantInfo,
            cns.name,
            ClsConstInfo { TInitCell, 0 }
          );
        }
        cinfo->clsConstTypes.shrink_to_fit();

        {
          std::vector<std::pair<SString, MethTabEntry>> methods;
          methods.reserve(cinfo->methods.size());
          for (auto const& [name, mte] : rcinfo->methods) {
            methods.emplace_back(name, mte);
          }
          std::sort(
            begin(methods), end(methods),
            [] (auto const& p1, auto const& p2) { return p1.first < p2.first; }
          );
          cinfo->methods.insert(
            folly::sorted_unique, begin(methods), end(methods)
          );
          cinfo->methods.shrink_to_fit();
        }
        clear_overridden_methods(index, *cinfo);

        cinfo->hasBadRedeclareProp = rcinfo->hasBadRedeclareProp;
        cinfo->hasBadInitialPropValues = rcinfo->hasBadInitialPropValues;
        cinfo->hasConstProp = rcinfo->hasConstProp;
        cinfo->hasReifiedParent = rcinfo->hasReifiedParent;
        cinfo->subHasConstProp = rcinfo->subHasConstProp;
        cinfo->isMocked = rcinfo->isMocked;
        cinfo->isSubMocked = rcinfo->isSubMocked;

        cinfo->classGraph = rcinfo->classGraph;
        cinfo->classGraph.setCInfo(*cinfo);

        convert_method_families(
          index, *cinfo, rcinfo->methodFamilies, ffState
        );

        if (!rcinfo->extraMethods.empty()) {
          // This is rare. Only happens with unflattened traits, so
          // taking a lock here is fine.
          std::lock_guard<std::mutex> _{extraMethodLock};
          auto& extra = index.classExtraMethodMap[cinfo->cls];
          for (auto const& meth : rcinfo->extraMethods) {
            extra.emplace(func_from_meth_ref(index, meth));
          }
        }

        // Build the FuncInfo for every method on this class. The
        // FuncInfos already have default types, so update them with the
        // type from the FuncInfo2. Any class types here will be
        // unresolved (will be resolved later).
        assertx(cinfo->cls->methods.size() == rcinfo->funcInfos.size());
        for (size_t i = 0, size = cinfo->cls->methods.size(); i < size; ++i) {
          auto& func = cinfo->cls->methods[i];
          auto& rfi = rcinfo->funcInfos[i];
          remote_func_info_to_local(index, *func, *rfi);
        }
      };

      for (auto& clo : rcinfos->closures) process(std::move(clo));
      process(std::move(rcinfos));
    }
  );

  remote.clear();
  remote.shrink_to_fit();

  for (auto const& [name, entry] : index.nameOnlyMethodFamilies) {
    add_name_only_method_family(index, name, entry, ffState);
  }

  ffState.clear();
  funcFamilies.clear();
  decltype(index.nameOnlyMethodFamilies){}.swap(index.nameOnlyMethodFamilies);

  link_func_families(index);
}

}

// Clears the AttrNoOverride set by initialize_method_no_override_attrs on
// the methods build subclass lists found to be overridden.
void clear_overridden_methods(IndexData& index, const ClassInfo& cinfo) {
  for (auto const& [_, mte] : cinfo.methods) {
    if (mte.attrs & AttrNoOverride) continue;
    attribute_setter(
      func_from_meth_ref(index, mte.meth())->attrs,
      false,
      AttrNoOverride
    );
  }
}

// Convert the method families build subclass lists produced for cinfo
// into its methodFamilies and methodFamiliesAux. Needs cinfo's methods
// and class graph.
void convert_method_families(IndexData& index,
                             ClassInfo& cinfo,
                             const SStringToOneT<FuncFamilyEntry>& families,
                             const FFStateMap& ffState) {
  auto const noOverride = [&] (SString name) {
    if (auto const mte = folly::get_ptr(cinfo.methods, name)) {
      return bool(mte->attrs & AttrNoOverride);
    }
    return true;
  };

  auto const noOverrideRegular = [&] (SString name) {
    if (auto const mte = folly::get_ptr(cinfo.methods, name)) {
      return mte->noOverrideRegular();
    }
    return true;
  };

  std::vector<std::pair<SString, FuncFamilyOrSingle>> entries;
  std::vector<std::pair<SString, FuncFamilyOrSingle>> aux;
  for (auto const& [name, entry] : families) {
    assertx(!is_special_method_name(name));

    auto expanded = false;
    if (!cinfo.methods.contains(name)) {
      if (!(cinfo.cls->attrs & (AttrAbstract|AttrInterface))) continue;
      if (!cinfo.classGraph.mightHaveRegularSubclass()) continue;
      if (entry.m_regularIncomplete || entry.m_privateAncestor) continue;
      if (name == s_construct.get()) continue;
      expanded = true;
    } else if (noOverride(name)) {
      continue;
    }

    match(
      entry.m_meths,
      [&, name=name, &entry=entry] (const FuncFamilyEntry::BothFF& e) {
        auto const it = ffState.find(e.m_ff);
        assertx(it != end(ffState));
        auto const& state = it->second;

        if (expanded) {
          if (state->m_ff->m_regular.empty()) return;
          if (state->m_ff->m_regular.size() == 1) {
            entries.emplace_back(
              name,
              FuncFamilyOrSingle{
                func_from_meth_ref(index, state->m_ff->m_regular[0]),
                false
              }
            );
            return;
          }
          entries.emplace_back(
            name,
            FuncFamilyOrSingle{
              state->expanded(index),
              false
            }
          );
          return;
        }

        entries.emplace_back(
          name,
          FuncFamilyOrSingle{
            state->notExpanded(index),
            entry.m_allIncomplete
          }
        );
      },
      [&, name=name, &entry=entry] (const FuncFamilyEntry::FFAndSingle& e) {
        if (expanded) {
          if (e.m_nonRegularPrivate) return;
          entries.emplace_back(
            name,
            FuncFamilyOrSingle{
              func_from_meth_ref(index, e.m_regular),
              false
            }
          );
          return;
        }

        auto const it = ffState.find(e.m_ff);
        assertx(it != end(ffState));

        entries.emplace_back(
          name,
          FuncFamilyOrSingle{
            it->second->notExpanded(index),
            entry.m_allIncomplete
          }
        );
        if (noOverrideRegular(name)) return;
        aux.emplace_back(
          name,
          FuncFamilyOrSingle{
            func_from_meth_ref(index, e.m_regular),
            false
          }
        );
      },
      [&, name=name, &entry=entry] (const FuncFamilyEntry::FFAndNone& e) {
        if (expanded) return;
        auto const it = ffState.find(e.m_ff);
        assertx(it != end(ffState));

        entries.emplace_back(
          name,
          FuncFamilyOrSingle{
            it->second->notExpanded(index),
            entry.m_allIncomplete
          }
        );
        if (!noOverrideRegular(name)) {
          aux.emplace_back(name, FuncFamilyOrSingle{});
        }
      },
      [&, name=name, &entry=entry] (const FuncFamilyEntry::BothSingle& e) {
        if (expanded && e.m_nonRegularPrivate) return;
        entries.emplace_back(
          name,
          FuncFamilyOrSingle{
            func_from_meth_ref(index, e.m_all),
            !expanded && entry.m_allIncomplete
          }
        );
      },
      [&, name=name, &entry=entry] (const FuncFamilyEntry::SingleAndNone& e) {
        if (expanded) return;
        entries.emplace_back(
          name,
          FuncFamilyOrSingle{
            func_from_meth_ref(index, e.m_all),
            entry.m_allIncomplete
          }
        );
        if (!noOverrideRegular(name)) {
          aux.emplace_back(name, FuncFamilyOrSingle{});
        }
      },
      [&, &entry=entry] (const FuncFamilyEntry::None&) {
        assertx(entry.m_allIncomplete);
      }
    );
  }

  // Sort the lists of new entries, so we can insert them into the
  // method family maps (which are sorted_vector_maps) in bulk.
  std::sort(
    begin(entries), end(entries),
    [] (auto const& p1, auto const& p2) { return p1.first < p2.first; }
  );
  std::sort(
    begin(aux), end(aux),
    [] (auto const& p1, auto const& p2) { return p1.first < p2.first; }
  );
  if (!entries.empty()) {
    cinfo.methodFamilies.insert(
      folly::sorted_unique, begin(entries), end(entries)
    );
  }
  if (!aux.empty()) {
    cinfo.methodFamiliesAux.insert(
      folly::sorted_unique, begin(aux), end(aux)
    );
  }
  cinfo.methodFamilies.shrink_to_fit();
  cinfo.methodFamiliesAux.shrink_to_fit();
}

IndexData::MethodFamilyEntry
make_name_only_method_family(IndexData& index,
                             const FuncFamilyEntry& entry,
                             const FFStateMap& ffState) {
  return match<IndexData::MethodFamilyEntry>(
    entry.m_meths,
    [&] (const FuncFamilyEntry::BothFF& e) {
      auto const it = ffState.find(e.m_ff);
      assertx(it != end(ffState));

      FuncFamilyOrSingle f{ it->second->notExpanded(index), true };
      return IndexData::MethodFamilyEntry { f, f };
    },
    [&] (const FuncFamilyEntry::FFAndSingle& e) {
      auto const it = ffState.find(e.m_ff);
      assertx(it != end(ffState));

      return IndexData::MethodFamilyEntry {
        FuncFamilyOrSingle {
          it->second->notExpanded(index),
          true
        },
        FuncFamilyOrSingle {
          func_from_meth_ref(index, e.m_regular),
          true
        }
      };
    },
    [&] (const FuncFamilyEntry::FFAndNone& e) {
      auto const it = ffState.find(e.m_ff);
      assertx(it != end(ffState));

      return IndexData::MethodFamilyEntry {
        FuncFamilyOrSingle {
          it->second->notExpanded(index),
          true
        },
        FuncFamilyOrSingle {}
      };
    },
    [&] (const FuncFamilyEntry::BothSingle& e) {
      FuncFamilyOrSingle f{ func_from_meth_ref(index, e.m_all), true };
      return IndexData::MethodFamilyEntry { f, f };
    },
    [&] (const FuncFamilyEntry::SingleAndNone& e) {
      return IndexData::MethodFamilyEntry {
        FuncFamilyOrSingle {
          func_from_meth_ref(index, e.m_all),
          true
        },
        FuncFamilyOrSingle {}
      };
    },
    [&] (const FuncFamilyEntry::None&) -> IndexData::MethodFamilyEntry {
      always_assert(false);
      not_reached();
    }
  );
}

void add_name_only_method_family(IndexData& index,
                                 SString name,
                                 const FuncFamilyEntry& entry,
                                 const FFStateMap& ffState) {
  index.methodFamilies.emplace(
    name,
    make_name_only_method_family(index, entry, ffState)
  );
}

// Generate the back links from FuncInfo to their FuncFamilies. Must run
// after all of the FuncFamilies have been created.
void link_func_families(IndexData& index) {
  std::vector<FuncFamily*> work;
  work.reserve(index.funcFamilies.size());
  for (auto const& kv : index.funcFamilies) work.emplace_back(kv.first.get());

  // First calculate the needed capacity for each FuncInfo's family
  // list. We use this to presize the family list. This is superior
  // just pushing back and then shrinking the vectors, as that can
  // excessively fragment the heap.
  {
    std::vector<std::atomic<size_t>> capacities(index.nextFuncId);

    parallel::for_each(
      work,
      [&] (FuncFamily* ff) {
        for (auto const pf : ff->possibleFuncs()) {
          ++capacities[pf.ptr()->idx];
        }
      }
    );

    parallel::for_each(
      index.funcInfo,
      [&] (FuncInfo& fi) {
        if (!fi.func) return;
        fi.families.reserve(capacities[fi.func->idx]);
      }
    );
  }

  // Different threads can touch the same FuncInfo when adding to the
  // func family list, so use sharded locking scheme.
  std::array<std::mutex, 256> locks;
  parallel::for_each(
    work,
    [&] (FuncFamily* ff) {
      for (auto const pf : ff->possibleFuncs()) {
        auto finfo = func_info(index, pf.ptr());
        auto& lock = locks[pointer_hash<FuncInfo>{}(finfo) % locks.size()];
        std::lock_guard<std::mutex> _{lock};
        finfo->families.emplace_back(ff);
      }
    }
  );
}

// Switch to "local" mode, in which all calculations are expected to
// be done locally (not using extern-worker). This involves
// downloading everything out of extern-worker and converting it. To
// improve efficiency, we first aggregate many small(er) items into
// larger aggregate blobs in external workers, then download the
// larger blobs.
void make_local(IndexData& index) {
  trace_time tracer{"make local", index.sample};
  tracer.ignore_client_stats();

  using namespace folly::gen;

  // These aren't needed below so we can free them immediately.
  decltype(index.funcToClosures){}.swap(index.funcToClosures);
  decltype(index.classToClosures){}.swap(index.classToClosures);
  decltype(index.classToUnit){}.swap(index.classToUnit);
  decltype(index.funcToUnit){}.swap(index.funcToUnit);
  decltype(index.constantToUnit){}.swap(index.constantToUnit);
  decltype(index.unitsWithTypeAliases){}.swap(index.unitsWithTypeAliases);
  decltype(index.closureToFunc){}.swap(index.closureToFunc);
  decltype(index.closureToClass){}.swap(index.closureToClass);
  decltype(index.classToCnsBases){}.swap(index.classToCnsBases);
  decltype(index.allClassesToAnalyze){}.swap(index.allClassesToAnalyze);
  decltype(index.allFuncs){}.swap(index.allFuncs);
  decltype(index.extraMethods){}.swap(index.extraMethods);
  decltype(index.unitToOriginalUnits){}.swap(index.unitToOriginalUnits);
  decltype(index.classToBundle){}.swap(index.classToBundle);
  decltype(index.funcToBundle){}.swap(index.funcToBundle);
  decltype(index.unitToBundle){}.swap(index.unitToBundle);

  // Unlike other cases, we want to bound each bucket to roughly the
  // same total byte size (since ultimately we're going to download
  // everything).
  constexpr size_t kSizePerBucket = 256*1024*1024;

  // Most items have already been grouped together into bundles. So,
  // we only need to aggregate the bundles and func-families. Luckily
  // the names for either are disjoint, so we don't have to worry
  // about name collisions here.
  SStringToOneT<Ref<FuncFamilyGroup>> nameToFuncFamilyGroup;
  auto const& [items, totalSize] = [&] {
    std::vector<SString> items;
    size_t totalSize = 0;

    for (auto const& [name, ref] : index.bundleRefs) {
      totalSize += ref.id().m_size;
      items.emplace_back(name);
    }

    for (auto const& [_, ref] : index.funcFamilyRefs) {
      auto const name = makeStaticString(ref.id().toString());
      if (!nameToFuncFamilyGroup.emplace(name, ref).second) continue;
      totalSize += ref.id().m_size;
      items.emplace_back(name);
    }

    std::sort(begin(items), end(items), string_data_lt{});
    return std::make_pair(items, totalSize);
  }();

  // Back out the number of buckets we want from the total size of
  // everything and the target size of a bucket.
  auto const numBuckets = (totalSize + kSizePerBucket - 1) / kSizePerBucket;
  auto buckets = consistently_bucketize(
    items,
    (items.size() + numBuckets - 1) / numBuckets
  );

  // We're going to be downloading all bytecode, so to avoid wasted
  // memory, try to re-use identical bytecode.
  Optional<php::FuncBytecode::Reuser> reuser;
  reuser.emplace();
  php::FuncBytecode::s_reuser = reuser.get_pointer();
  SCOPE_EXIT { php::FuncBytecode::s_reuser = nullptr; };

  std::mutex lock;
  auto program = std::make_unique<php::Program>();

  // Index stores ClassInfos, not ClassInfo2s, so we need a place to
  // store them until we convert it.
  std::vector<std::unique_ptr<ClassInfo2>> remoteClassInfos;

  std::vector<std::unique_ptr<FuncInfo2>> remoteFuncInfos;

  std::vector<std::unique_ptr<MethodsWithoutCInfo>> remoteMethInfos;

  hphp_fast_set<FuncFamily2::Id> remoteFuncFamilyIds;
  std::vector<std::unique_ptr<FuncFamily2>> remoteFuncFamilies;

  struct Bundle {
    std::vector<std::unique_ptr<ClassBundle>> bundles;
    std::vector<FuncFamilyGroup> funcFamilies;
  };

  // Rate-limit downloads to avoid memory blowups
  folly::fibers::Semaphore semaphore{100};

  auto const run = [&] (std::vector<SString> chunks) -> coro::movable_task<void> {
    co_await coro::co_reschedule_on_current_executor;

    if (chunks.empty()) co_return;

    co_await semaphore.co_wait();

    std::vector<Ref<FuncFamilyGroup>> funcFamilies;
    std::vector<UniquePtrRef<ClassBundle>> bundles;

    for (auto const name : chunks) {
      if (auto const r = folly::get_ptr(nameToFuncFamilyGroup, name)) {
        funcFamilies.emplace_back(*r);
      }
      if (auto const r = folly::get_ptr(index.bundleRefs, name)) {
        bundles.emplace_back(*r);
      }
    }

    Bundle chunk;
    auto [b, ff] = co_await coro::collectAll(
      index.client->load(std::move(bundles)),
      index.client->load(std::move(funcFamilies))
    );

    chunk.bundles.insert(
      end(chunk.bundles),
      std::make_move_iterator(begin(b)),
      std::make_move_iterator(end(b))
    );
    chunk.funcFamilies.insert(
      end(chunk.funcFamilies),
      std::make_move_iterator(begin(ff)),
      std::make_move_iterator(end(ff))
    );

    for (auto& bundle : chunk.bundles) {
      always_assert(bundle->classes.size() == bundle->classBytecode.size());
      for (size_t i = 0, size = bundle->classes.size(); i < size; ++i) {
        auto& cls = bundle->classes[i];
        auto& bc = bundle->classBytecode[i];

        size_t bcIdx = 0;
        for (auto& meth : cls->methods) {
          assertx(bcIdx < bc->methodBCs.size());
          auto& methBC = bc->methodBCs[bcIdx++];
          always_assert(methBC.name == meth->name);
          always_assert(!meth->rawBlocks);
          meth->rawBlocks = std::move(methBC.bc);
        }
        for (auto& clo : cls->closures) {
          assertx(bcIdx < bc->methodBCs.size());
          auto& methBC = bc->methodBCs[bcIdx++];
          assertx(clo->methods.size() == 1);
          always_assert(methBC.name == clo->methods[0]->name);
          always_assert(!clo->methods[0]->rawBlocks);
          clo->methods[0]->rawBlocks = std::move(methBC.bc);
        }
        assertx(bcIdx == bc->methodBCs.size());
      }
      bundle->classBytecode.clear();

      always_assert(bundle->funcs.size() == bundle->funcBytecode.size());
      for (size_t i = 0, size = bundle->funcs.size(); i < size; ++i) {
        auto& bytecode = bundle->funcBytecode[i];
        bundle->funcs[i]->rawBlocks = std::move(bytecode->bc);
      }
      bundle->funcBytecode.clear();

      // And add it to our php::Program.
      std::scoped_lock<std::mutex> _{lock};
      for (auto& unit : bundle->units) {
        // Local execution doesn't need the native unit, so strip it
        // out.
        if (is_native_unit(*unit)) continue;
        program->units.emplace_back(std::move(unit));
      }
      for (auto& cls : bundle->classes) {
        program->classes.emplace_back(std::move(cls));
      }
      for (auto& func : bundle->funcs) {
        program->funcs.emplace_back(std::move(func));
      }
      remoteClassInfos.insert(
        end(remoteClassInfos),
        std::make_move_iterator(begin(bundle->classInfos)),
        std::make_move_iterator(end(bundle->classInfos))
      );
      remoteFuncInfos.insert(
        end(remoteFuncInfos),
        std::make_move_iterator(begin(bundle->funcInfos)),
        std::make_move_iterator(end(bundle->funcInfos))
      );
      remoteMethInfos.insert(
        end(remoteMethInfos),
        std::make_move_iterator(begin(bundle->methInfos)),
        std::make_move_iterator(end(bundle->methInfos))
      );
    }

    if (!chunk.funcFamilies.empty()) {
      std::scoped_lock<std::mutex> _{lock};
      for (auto& group : chunk.funcFamilies) {
        // The same func family can be on multiple groups, so only
        // insert the first one with a given id.
        for (auto& ff : group.m_ffs) {
          if (remoteFuncFamilyIds.emplace(ff->m_id).second) {
            remoteFuncFamilies.emplace_back(std::move(ff));
          }
        }
      }
    }

    semaphore.signal();
    co_return;
  };

  // We're going to load ClassGraphs concurrently.
  ClassGraph::initConcurrent();

  {
    // Temporarily suppress case collision logging
    auto oldTypeLogLevel = Cfg::Eval::LogTsameCollisions;
    Cfg::Eval::LogTsameCollisions = 0;
    SCOPE_EXIT {
      Cfg::Eval::LogTsameCollisions = oldTypeLogLevel;
    };

    trace_time _{"make local download", index.sample};
    coro::blockingWait(coro::collectAllRange(
      from(buckets)
        | move
        | map([&] (std::vector<SString> chunks) {
            return co_withExecutor(index.executor->sticky(), run(std::move(chunks)));
          })
        | as<std::vector>()
    ));
  }

  // Deserialization done.
  ClassGraph::stopConcurrent();

  // We've used any refs we need. Free them now to save memory.
  decltype(index.funcFamilyRefs){}.swap(index.funcFamilyRefs);
  decltype(index.bundleRefs){}.swap(index.bundleRefs);

  // Done with any extern-worker stuff at this point:
  index.configRef.reset();

  Logger::FInfo(
    "{}",
    index.client->getStats().toString(
      "hhbbc",
      fmt::format(
        "{} units, {} classes, {} class-infos, {} funcs",
        program->units.size(),
        program->classes.size(),
        remoteClassInfos.size(),
        program->funcs.size()
      )
    )
  );

  if (index.sample) {
    index.client->getStats().logSample("hhbbc", *index.sample);
  }

  index.disposeClient(
    std::move(index.executor),
    std::move(index.client)
  );
  index.disposeClient = decltype(index.disposeClient){};

  php::FuncBytecode::s_reuser = nullptr;
  reuser.reset();

  buckets.clear();
  nameToFuncFamilyGroup.clear();
  remoteFuncFamilyIds.clear();

  program->units.shrink_to_fit();
  program->classes.shrink_to_fit();
  program->funcs.shrink_to_fit();
  index.program = std::move(program);

  // For now we don't require system constants in any extern-worker
  // stuff we do. So we can just add it to the Index now.
  add_system_constants_to_index(index);

  // Buid Index data structures from the php::Program.
  add_program_to_index(index);

  // Convert the FuncInfo2s into FuncInfos.
  make_func_infos_local(
    index,
    std::move(remoteFuncInfos)
  );

  // Convert the ClassInfo2s into ClassInfos.
  make_class_infos_local(
    index,
    std::move(remoteClassInfos),
    std::move(remoteFuncFamilies)
  );

  // Convert any "orphan" FuncInfo2s (those representing methods for a
  // class without a ClassInfo).
  parallel::for_each(
    remoteMethInfos,
    [&] (std::unique_ptr<MethodsWithoutCInfo>& meths) {
      auto const cls = folly::get_default(index.classes, meths->cls);
      always_assert_flog(
        cls,
        "php::Class for {} not found in index",
        meths->cls
      );
      assertx(cls->methods.size() == meths->finfos.size());
      for (size_t i = 0, size = cls->methods.size(); i < size; ++i) {
        remote_func_info_to_local(index, *cls->methods[i], *meths->finfos[i]);
      }

      assertx(cls->closures.size() == meths->closureInvokes.size());
      for (size_t i = 0, size = cls->closures.size(); i < size; ++i) {
        auto const& clo = cls->closures[i];
        assertx(clo->methods.size() == 1);
        remote_func_info_to_local(
          index,
          *clo->methods[0],
          *meths->closureInvokes[i]
        );
      }
    }
  );

  // Ensure that all classes are unserialized since all local
  // processing requires that.

  trace_time tracer2{"unserialize classes"};
  tracer2.ignore_client_stats();

  parallel::for_each(
    index.allClassInfos,
    [&] (std::unique_ptr<ClassInfo>& cinfo) {
      for (auto& [ty, _] : cinfo->clsConstTypes) {
        ty = unserialize_classes(
          IndexAdaptor { *index.m_index },
          std::move(ty)
        );
      }
    }
  );

  parallel::for_each(
    index.funcInfo,
    [&] (FuncInfo& fi) {
      if (!fi.func) return;
      fi.returnTy = unserialize_classes(
        IndexAdaptor { *index.m_index },
        std::move(fi.returnTy)
      );
    }
  );
}

//////////////////////////////////////////////////////////////////////

std::vector<SString> Index::Input::makeDeps(const php::Class& cls) {
  std::vector<SString> deps;
  if (cls.parentName) deps.emplace_back(cls.parentName);
  deps.insert(deps.end(), cls.interfaceNames.begin(), cls.interfaceNames.end());
  deps.insert(deps.end(), cls.usedTraitNames.begin(), cls.usedTraitNames.end());
  deps.insert(
    deps.end(),
    cls.includedEnumNames.begin(),
    cls.includedEnumNames.end()
  );
  return deps;
}

//////////////////////////////////////////////////////////////////////

namespace {

using MaterializeClass = std::tuple<
  Index::Input::R<php::Class>,
  Index::Input::R<php::ClassBytecode>
>;
using MaterializeFunc = std::tuple<
  Index::Input::R<php::Func>,
  Index::Input::R<php::FuncBytecode>
>;

struct MaterializeChunk {
  std::vector<MaterializeClass> classes;
  std::vector<MaterializeFunc> funcs;
  std::vector<Index::Input::R<php::Unit>> units;

  size_t size() const {
    return 2 * classes.size() + 2 * funcs.size() + units.size();
  }
};

struct LoadedMaterializeChunk {
  std::vector<
    std::tuple<
      std::unique_ptr<php::Class>,
      std::unique_ptr<php::ClassBytecode>
    >
  > classes;
  std::vector<
    std::tuple<
      std::unique_ptr<php::Func>,
      std::unique_ptr<php::FuncBytecode>
    >
  > funcs;
  std::vector<std::unique_ptr<php::Unit>> units;
};

std::vector<MaterializeChunk> make_materialize_chunks(Index::Input input) {
  assertx(input.classes.size() == input.classBC.size());
  assertx(input.funcs.size() == input.funcBC.size());

  constexpr size_t kLoadChunkSize = 500;
  std::vector<MaterializeChunk> chunks;
  auto const chunkFor = [&] (size_t size) -> MaterializeChunk& {
    if (chunks.empty() || chunks.back().size() + size > kLoadChunkSize) {
      chunks.emplace_back();
    }
    return chunks.back();
  };

  TSStringToOneT<Index::Input::R<php::ClassBytecode>> classBytecode;
  classBytecode.reserve(input.classBC.size());
  for (auto& bc : input.classBC) {
    always_assert(
      classBytecode.emplace(bc.name, std::move(bc.bc)).second
    );
  }

  for (auto& cls : input.classes) {
    auto const it = classBytecode.find(cls.name);
    always_assert(it != end(classBytecode));
    chunkFor(2).classes.emplace_back(
      std::move(cls.cls),
      std::move(it->second)
    );
    classBytecode.erase(it);
  }
  always_assert(classBytecode.empty());

  using FuncBytecodeRef = Index::Input::R<php::FuncBytecode>;
  FSStringToOneT<FuncBytecodeRef> funcBytecode;
  FSStringToOneT<SStringToOneT<FuncBytecodeRef>> methCallerBytecode;
  funcBytecode.reserve(input.funcBC.size());
  methCallerBytecode.reserve(input.funcBC.size());
  for (auto& bc : input.funcBC) {
    if (bc.methCaller) {
      always_assert(
        methCallerBytecode[bc.name]
          .emplace(bc.unit, std::move(bc.bc))
          .second
      );
    } else {
      always_assert(
        funcBytecode.emplace(bc.name, std::move(bc.bc)).second
      );
    }
  }

  for (auto& func : input.funcs) {
    if (func.methCaller) {
      auto const nameIt = methCallerBytecode.find(func.name);
      always_assert(nameIt != end(methCallerBytecode));
      auto const unitIt = nameIt->second.find(func.unit);
      always_assert(unitIt != end(nameIt->second));
      chunkFor(2).funcs.emplace_back(
        std::move(func.func),
        std::move(unitIt->second)
      );
      nameIt->second.erase(unitIt);
      if (nameIt->second.empty()) methCallerBytecode.erase(nameIt);
    } else {
      auto const it = funcBytecode.find(func.name);
      always_assert(it != end(funcBytecode));
      chunkFor(2).funcs.emplace_back(
        std::move(func.func),
        std::move(it->second)
      );
      funcBytecode.erase(it);
    }
  }
  always_assert(funcBytecode.empty());
  always_assert(methCallerBytecode.empty());

  for (auto& unit : input.units) {
    chunkFor(1).units.emplace_back(std::move(unit.unit));
  }

  return chunks;
}

coro::movable_task<LoadedMaterializeChunk> load_materialize_chunk(
    Client& client,
    MaterializeChunk chunk) {
  co_await coro::co_reschedule_on_current_executor;

  auto [classes, funcs, units] = co_await coro::collectAll(
    client.load(std::move(chunk.classes)),
    client.load(std::move(chunk.funcs)),
    client.load(std::move(chunk.units))
  );
  co_return LoadedMaterializeChunk{
    std::move(classes),
    std::move(funcs),
    std::move(units)
  };
}

void add_materialize_chunk(
    php::Program& program,
    LoadedMaterializeChunk chunk) {
  for (auto& [cls, bytecode] : chunk.classes) {
    always_assert(bytecode->cls == cls->name);
    always_assert(
      bytecode->methodBCs.size() ==
      cls->methods.size() + cls->closures.size()
    );
    size_t idx = 0;
    for (auto& method : cls->methods) {
      assertx(idx < bytecode->methodBCs.size());
      auto& methodBC = bytecode->methodBCs[idx++];
      always_assert(methodBC.name == method->name);
      always_assert(!method->rawBlocks);
      method->rawBlocks = std::move(methodBC.bc);
    }
    for (auto& closure : cls->closures) {
      assertx(idx < bytecode->methodBCs.size());
      auto& methodBC = bytecode->methodBCs[idx++];
      assertx(closure->methods.size() == 1);
      always_assert(methodBC.name == closure->methods[0]->name);
      always_assert(!closure->methods[0]->rawBlocks);
      closure->methods[0]->rawBlocks = std::move(methodBC.bc);
    }
    assertx(idx == bytecode->methodBCs.size());
    program.classes.emplace_back(std::move(cls));
  }

  for (auto& [func, bytecode] : chunk.funcs) {
    always_assert(bytecode->name == func->name);
    always_assert(!func->rawBlocks);
    func->rawBlocks = std::move(bytecode->bc);
    program.funcs.emplace_back(std::move(func));
  }

  program.units.insert(
    end(program.units),
    std::make_move_iterator(begin(chunk.units)),
    std::make_move_iterator(end(chunk.units))
  );
}

folly::coro::movable_task<php::Program> materialize_index_input_impl(
    Index::Input input,
    TicketExecutor& executor,
    Client& client,
    StructuredLogEntry* sample) {
  trace_time tracer{"materialize index input", sample};
  tracer.ignore_client_stats();

  auto chunks = make_materialize_chunks(std::move(input));

  Optional<php::FuncBytecode::Reuser> reuser;
  reuser.emplace();
  php::FuncBytecode::s_reuser = reuser.get_pointer();
  SCOPE_EXIT { php::FuncBytecode::s_reuser = nullptr; };

  php::Program program;

  std::vector<coro::movable_task_with_executor<LoadedMaterializeChunk>> tasks;
  tasks.reserve(chunks.size());
  for (auto& chunk : chunks) {
    tasks.emplace_back(
      co_withExecutor(
        executor.sticky(),
        load_materialize_chunk(client, std::move(chunk))
      )
    );
  }
  auto loaded = co_await coro::collectAllRange(std::move(tasks));
  for (auto& chunk : loaded) {
    add_materialize_chunk(program, std::move(chunk));
  }

  Logger::FInfo(
    "{}",
    client.getStats().toString(
      "hhbbc",
      fmt::format(
        "{} units, {} classes, {} funcs",
        program.units.size(),
        program.classes.size(),
        program.funcs.size()
      )
    )
  );
  if (sample) client.getStats().logSample("hhbbc", *sample);

  php::FuncBytecode::s_reuser = nullptr;
  reuser.reset();

  program.units.shrink_to_fit();
  program.classes.shrink_to_fit();
  program.funcs.shrink_to_fit();
  co_return std::move(program);
}

}

folly::coro::movable_task<php::Program> materialize_index_input(
    Index::Input input,
    std::unique_ptr<TicketExecutor> executor,
    std::unique_ptr<Client> client,
    DisposeCallback dispose,
    StructuredLogEntry* sample) {
  auto result = co_await coro::co_awaitTry(materialize_index_input_impl(
    std::move(input), *executor, *client, sample
  ));
  dispose(std::move(executor), std::move(client));
  co_yield coro::co_result(std::move(result));
}

//////////////////////////////////////////////////////////////////////

}
