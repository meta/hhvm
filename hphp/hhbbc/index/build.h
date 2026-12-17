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

#include "hphp/hhbbc/func-util.h"
#include "hphp/hhbbc/index/internal.h"
#include "hphp/hhbbc/parallel.h"

namespace HPHP::HHBBC {

//////////////////////////////////////////////////////////////////////

inline const StaticString s___Sealed("__Sealed");
inline const StaticString
  s___EnableMethodTraitDiamond("__EnableMethodTraitDiamond");
inline const StaticString s___ModuleLevelTrait("__ModuleLevelTrait");

//////////////////////////////////////////////////////////////////////

/*
 * Lists of interfaces that conflict with each other due to being
 * implemented by the same class.
 */

struct InterfaceConflicts {
  SString name{nullptr};
  // The number of classes which implements this interface (used to
  // prioritize lower slots for more heavily used interfaces).
  size_t usage{0};
  TSStringSet conflicts;
  template <typename SerDe> void serde(SerDe& sd) {
    sd(name)(usage)(conflicts, string_data_lt_type{});
  }
};

//////////////////////////////////////////////////////////////////////

/*
 * Split a group of buckets so that no bucket is larger (including its
 * dependencies) than the given max size. The given callable is used
 * to add to the dependencies of bucket item.
 *
 * Note: if a single item has dependencies larger than maxSize, you'll
 * get a bucket with just that and its dependencies (which will be
 * larger than maxSize). This is the only situation where a returned
 * bucket will be larger than maxSize.
 */
template <typename AddDeps>
std::vector<std::vector<SString>>
split_buckets(const std::vector<std::vector<SString>>& items,
              size_t maxSize,
              const AddDeps& addDeps) {
  // Split all of the buckets in parallel
  auto rebuckets = parallel::map(
    items,
    [&] (const std::vector<SString>& bucket) {
      // If there's only one thing in a bucket, there's no point in
      // splitting it.
      if (bucket.size() <= 1) return singleton_vec(bucket);

      // The splitting algorithm is simple. Iterate over each element
      // in the bucket. As long as all the dependencies are less than
      // the maximum size, we put it into a new bucket. If we exceed
      // the max size, create a new bucket.
      std::vector<std::vector<SString>> out;
      out.emplace_back();
      out.back().emplace_back(bucket[0]);

      TSStringSet deps;
      addDeps(bucket[0], deps);
      for (size_t i = 1, size = bucket.size(); i < size; ++i) {
        addDeps(bucket[i], deps);
        auto const newSize = deps.size() + out.back().size() + 1;

        if (newSize > maxSize) {
          deps.clear();
          addDeps(bucket[i], deps);
          out.emplace_back();
        }
        out.back().emplace_back(bucket[i]);
      }

      return out;
    }
  );

  // Flatten all of the new buckets into a single list of buckets.
  std::vector<std::vector<SString>> flattened;
  flattened.reserve(items.size());
  for (auto& r : rebuckets) {
    for (auto& b : r) flattened.emplace_back(std::move(b));
  }
  return flattened;
}

//////////////////////////////////////////////////////////////////////

/*
 * For efficiency reasons, we often want to process classes in as few
 * passes as possible. However, this is tricky because the algorithms
 * are usually naturally iterative. You start at the root classes
 * (which may be the top classes in the hierarchy, or leaf classes),
 * and flow data down to each of their parents or children. This
 * requires N passes, where N is the maximum depth of the class
 * hierarchy. N can get large.
 *
 * Instead when we process a class, we ensure that all of it's
 * dependencies (all the way up to the roots) are also present in the
 * job. Since we're doing this in one pass, none of the dependencies
 * will have any calculated information, and the job will have to do
 * this first.
 *
 * It is not, in general, possible to ensure that each dependency is
 * present in exactly one job (because the dependency may be shared by
 * lots of classes which are not bucketed together). So, any given
 * dependency may end up on multiple jobs and have the same
 * information calculated for it. This is fine, as it just results in
 * some wasted work.
 *
 * We perform flattening using the following approach:
 *
 * - First we Bucketize the root classes (using the standard
 *   consistent hashing algorithm) into N buckets.
 *
 * - We split any buckets which are larger than the specified maximum
 *   size. This prevents buckets from becoming pathologically large if
 *   there's many dependencies.
 *
 * - For each bucket, find all of the (transitive) dependencies of the
 *   leaves and add them to that bucket (as dependencies). As stated
 *   above, the same class may end up in multiple buckets as
 *   dependencies.
 *
 * - So far for each bucket (each bucket will map to one job), we have
 *   a set of input classes (the roots), and all of the dependencies
 *   for each roots.
 *
 * - We want results for every class, not just the roots, so the
 *   dependencies need to become inputs of the first kind in at least
 *   one bucket. So, for each dependency, in one of the buckets
 *   they're already present in, we "promote" it to a full input (and
 *   will receive output for it). This is done by hashing the bucket
 *   index and class name and picking the bucket that results in the
 *   lowest hash. In some situations we don't want a dependency to
 *   ever be promoted, so those will be skipped.
*/

// Single output bucket for assign_hierarchical_work. Each bucket
// contains classes which will be processed and returned as output,
// and a set of dependency classes which will just be used as inputs.
struct HierarchicalWorkBucket {
  std::vector<SString> classes;
  std::vector<SString> deps;
  std::vector<SString> uninstantiable;
};

/*
 * Assign work for a set of root classes (using the above
 * algorithm). The function is named because it's meant for situations
 * where we're processing classes in a "hierarchical" manner (either
 * from parent class to children, or from leaf class to parents).
 *
 * The dependencies for each class is provided by the addDeps
 * callable. For the purposes of promoting a class to a full output
 * (see above algorithm description), each class must be assigned an
 * index. The (optional) index for a class is provided by the getIdx
 * callable. If getIdx returns std::nullopt, then that class won't be
 * considered for promotion. The given "numClasses" parameter is an
 * upper bound on the possible returned indices.
 */
template <typename AddDeps, typename IsInstan, typename GetIdx>
std::vector<HierarchicalWorkBucket>
build_hierarchical_work(std::vector<std::vector<SString>>& buckets,
                        size_t numClasses,
                        const AddDeps& addDeps,
                        const IsInstan& isInstan,
                        const GetIdx& getIdx) {
  struct DepHashState {
    std::mutex lock;
    size_t lowestHash{std::numeric_limits<size_t>::max()};
    size_t lowestBucket{std::numeric_limits<size_t>::max()};
  };
  std::vector<DepHashState> depHashState{numClasses};

  // For each bucket (which right now just contains the root classes),
  // find all the transitive dependencies those root classes need. A
  // dependency might end up in multiple buckets (because multiple
  // roots in different buckets depend on it). We only want to
  // actually perform the flattening for those dependencies in one of
  // the buckets. So, we need a tie-breaker. We hash the name of the
  // dependency along with the bucket number. The bucket that the
  // dependency is present in with the lowest hash is what "wins".
  auto const bucketDeps = parallel::gen(
    buckets.size(),
    [&] (size_t bucketIdx) {
      assertx(bucketIdx < buckets.size());
      auto& bucket = buckets[bucketIdx];
      const TSStringSet roots{begin(bucket), end(bucket)};

      // Gather up all dependencies for this bucket
      TSStringSet deps;
      for (auto const cls : bucket) addDeps(cls, deps);

      // Make sure dependencies and roots are disjoint.
      for (auto const c : bucket) deps.erase(c);

      // For each dependency, store the bucket with the lowest hash.
      for (auto const d : deps) {
        auto const idx = getIdx(roots, bucketIdx, d);
        if (!idx.has_value()) continue;
        assertx(*idx < depHashState.size());
        auto& s = depHashState[*idx];
        auto const hash = hash_int64_pair(
          d->hashStatic(),
          bucketIdx
        );
        std::lock_guard<std::mutex> _{s.lock};
        if (hash < s.lowestHash) {
          s.lowestHash = hash;
          s.lowestBucket = bucketIdx;
        } else if (hash == s.lowestHash) {
          s.lowestBucket = std::min(s.lowestBucket, bucketIdx);
        }
      }

      return deps;
    }
  );

  // Now for each bucket, "promote" dependencies into a full input
  // class. The dependency is promoted in the bucket with the lowest
  // hash, which we've already calculated.
  assertx(buckets.size() == bucketDeps.size());
  return parallel::gen(
    buckets.size(),
    [&] (size_t bucketIdx) {
      auto& bucket = buckets[bucketIdx];
      auto const& deps = bucketDeps[bucketIdx];
      const TSStringSet roots{begin(bucket), end(bucket)};

      std::vector<SString> depOut;
      depOut.reserve(deps.size());

      for (auto const d : deps) {
        // Calculate the hash for the dependency for this bucket. If
        // the hash equals the already calculated lowest hash, promote
        // this dependency.
        auto const idx = getIdx(roots, bucketIdx, d);
        if (!idx.has_value()) {
          depOut.emplace_back(d);
          continue;
        }
        assertx(*idx < depHashState.size());
        auto const& s = depHashState[*idx];
        auto const hash = hash_int64_pair(
          d->hashStatic(),
          bucketIdx
        );
        if (hash == s.lowestHash && bucketIdx == s.lowestBucket) {
          bucket.emplace_back(d);
        } else if (isInstan(d)) {
          // Otherwise keep it as a dependency, but only if it's
          // actually instantiable.
          depOut.emplace_back(d);
        }
      }

      // Split off any uninstantiable classes in the bucket.
      auto const bucketEnd = std::partition(
        begin(bucket),
        end(bucket),
        [&] (SString cls) { return isInstan(cls); }
      );
      std::vector<SString> uninstantiable{bucketEnd, end(bucket)};
      bucket.erase(bucketEnd, end(bucket));

      // Keep deterministic ordering. Make sure there's no duplicates.
      std::sort(bucket.begin(), bucket.end(), string_data_lt_type{});
      std::sort(depOut.begin(), depOut.end(), string_data_lt_type{});
      std::sort(uninstantiable.begin(), uninstantiable.end(),
                string_data_lt_type{});
      assertx(std::adjacent_find(bucket.begin(), bucket.end()) == bucket.end());
      assertx(std::adjacent_find(depOut.begin(), depOut.end()) == depOut.end());
      assertx(
        std::adjacent_find(uninstantiable.begin(), uninstantiable.end()) ==
        uninstantiable.end()
      );

      bucket.shrink_to_fit();
      depOut.shrink_to_fit();
      uninstantiable.shrink_to_fit();

      return HierarchicalWorkBucket{
        std::move(bucket),
        std::move(depOut),
        std::move(uninstantiable)
      };
    }
  );
}

template <typename AddDeps, typename IsInstan, typename GetIdx>
std::vector<HierarchicalWorkBucket>
assign_hierarchical_work(std::vector<SString> roots,
                         size_t numClasses,
                         size_t bucketSize,
                         size_t maxSize,
                         const AddDeps& addDeps,
                         const IsInstan& isInstan,
                         const GetIdx& getIdx) {
  // First turn roots into buckets, and split if any exceed the
  // maximum size.
  auto buckets = split_buckets(
    consistently_bucketize(roots, bucketSize),
    maxSize,
    addDeps
  );
  return build_hierarchical_work(
    buckets,
    numClasses,
    addDeps,
    isInstan,
    getIdx
  );
}

/*
 * Create a FuncFamilyEntry for the give method. This
 * FuncFamilyEntry assumes that the method is AttrNoOverride, and
 * hence reflects just this method. The method isn't necessarily
 * actually AttrNoOverride, but if not, it will be updated in
 * BuildSubclassListJob (that job needs the initial entries).
 */
inline FuncFamilyEntry make_initial_func_family_entry(
  const php::Class& cls,
  const php::Func& meth,
  const MethTabEntry& mte
) {
  FuncFamilyEntry entry;
  entry.m_allIncomplete = false;
  entry.m_regularIncomplete = false;
  entry.m_privateAncestor = is_regular_class(cls) && mte.hasPrivateAncestor();

  FuncFamilyEntry::MethMetadata meta;

  for (size_t i = 0; i < meth.params.size(); ++i) {
    meta.m_prepKinds.emplace_back(func_param_prep(&meth, i));
  }
  // Any param beyond the size of m_paramPreps is implicitly
  // TriBool::No, so we can drop trailing entries which are
  // TriBool::No.
  while (!meta.m_prepKinds.empty()) {
    auto& back = meta.m_prepKinds.back();
    if (back.inOut != TriBool::No || back.readonly != TriBool::No) break;
    meta.m_prepKinds.pop_back();
  }
  meta.m_numInOut = func_num_inout(&meth);
  meta.m_nonVariadicParams = numNVArgs(meth);
  meta.m_coeffectRules = meth.coeffectRules;
  meta.m_requiredCoeffects = meth.requiredCoeffects;
  meta.m_isReadonlyReturn = meth.isReadonlyReturn;
  meta.m_isReadonlyThis = meth.isReadonlyThis;
  meta.m_supportsAER = func_supports_AER(&meth);
  meta.m_isReified = meth.isReified;
  meta.m_caresAboutDyncalls = (dyn_call_error_level(&meth) > 0);
  meta.m_builtin = meth.attrs & AttrBuiltin;
  meta.m_hasNamedParams = meth.hasNamedParams;

  if (is_regular_class(cls)) {
    entry.m_meths =
      FuncFamilyEntry::BothSingle{mte.meth(), std::move(meta), false};
  } else if (bool(mte.attrs & AttrPrivate) && mte.topLevel()) {
    entry.m_meths =
      FuncFamilyEntry::BothSingle{mte.meth(), std::move(meta), true};
  } else {
    entry.m_meths =
      FuncFamilyEntry::SingleAndNone{mte.meth(), std::move(meta)};
  }

  return entry;
}

//////////////////////////////////////////////////////////////////////

// Input class metadata to be turned into work buckets.
struct IndexFlattenMetadata {
  struct ClassMeta {
    TSStringSet deps;
    // All types mentioned in type-constraints in this class.
    std::vector<SString> unresolvedTypes;
    size_t idx; // Index into allCls vector
    bool isClosure{false};
    bool uninstantiable{false};
  };
  TSStringToOneT<ClassMeta> cls;
  // All classes to be flattened
  std::vector<SString> allCls;
  // Mapping of units to classes which should be deleted from that
  // unit. This is typically from duplicate meth callers. This is
  // performed as part of "fixing up" the unit after flattening
  // because it's convenient to do so there.
  SStringToOneT<std::vector<SString>> unitDeletions;
  struct FuncMeta {
    // All types mentioned in type-constraints in this func.
    std::vector<SString> unresolvedTypes;
  };
  FSStringToOneT<FuncMeta> func;
  std::vector<SString> allFuncs;
  TSStringToOneT<TypeMapping> typeMappings;
};

//////////////////////////////////////////////////////////////////////

// Metadata used to assign work buckets for building subclasses. This
// is produced from flattening classes. We don't put closures (or
// Closure base class) into here. There's a lot of them, but we can
// predict their results without running build subclass pass on them.
struct SubclassMetadata {
  // Immediate children and parents of class (not transitive!).
  struct Meta {
    std::vector<SString> children;
    std::vector<SString> parents;
    size_t idx; // Index into all classes vector.
  };
  TSStringToOneT<Meta> meta;
  // All classes to be processed
  std::vector<SString> all;
};

// Metadata used to drive the init-types pass. This is produced from
// flattening classes and added to when building subclasses.
struct InitTypesMetadata {
  struct ClsMeta {
    // Dependencies of the class. A dependency is a class in a
    // property/param/return type-hint.
    TSStringSet deps;
    TSStringSet candidateRegOnlyEquivs;
  };
  struct FuncMeta {
    // Same as ClsMeta, but for the func
    TSStringSet deps;
  };
  // Modifications to make to an unit
  struct Fixup {
    std::vector<SString> addClass;
    std::vector<SString> removeFunc;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(addClass)(removeFunc);
    }
  };
  TSStringToOneT<ClsMeta> classes;
  FSStringToOneT<FuncMeta> funcs;
  SStringToOneT<Fixup> fixups;
  SStringToOneT<std::vector<FuncFamilyEntry>> nameOnlyFF;
};

//////////////////////////////////////////////////////////////////////

void flatten_type_mappings(Index::IndexData& index,
                           IndexFlattenMetadata& meta);

std::tuple<SubclassMetadata, InitTypesMetadata, std::vector<InterfaceConflicts>>
flatten_classes(Index::IndexData& index, IndexFlattenMetadata meta);

LocalFlattenOutput flatten_classes_local(Index::IndexData& index);

// Lazily builds the FuncFamily for a FuncFamily2, with and without its
// non-regular methods. Doesn't own the FuncFamily2.
struct FFState {
  explicit FFState(const FuncFamily2& ff) : m_ff{&ff} {}
  const FuncFamily2* m_ff;
  LockFreeLazyPtrNoDelete<FuncFamily> m_notExpanded;
  LockFreeLazyPtrNoDelete<FuncFamily> m_expanded;

  FuncFamily* notExpanded(Index::IndexData& index) {
    return const_cast<FuncFamily*>(
      &m_notExpanded.get([&] { return make(index, false); })
    );
  }
  FuncFamily* expanded(Index::IndexData& index) {
    return const_cast<FuncFamily*>(
      &m_expanded.get([&] { return make(index, true); })
    );
  }

  FuncFamily* make(Index::IndexData& index, bool expanded) const {
    FuncFamily::PFuncVec funcs;
    funcs.reserve(
      m_ff->m_regular.size() +
      (expanded
       ? 0
       : (m_ff->m_nonRegularPrivate.size() + m_ff->m_nonRegular.size())
      )
    );

    for (auto const& m : m_ff->m_regular) {
      funcs.emplace_back(func_from_meth_ref(index, m), true);
    }
    for (auto const& m : m_ff->m_nonRegularPrivate) {
      funcs.emplace_back(func_from_meth_ref(index, m), true);
    }
    if (!expanded) {
      for (auto const& m : m_ff->m_nonRegular) {
        funcs.emplace_back(func_from_meth_ref(index, m), false);
      }
    }

    auto const extra = !expanded && !m_ff->m_nonRegular.empty() &&
      (m_ff->m_regular.size() + m_ff->m_nonRegularPrivate.size()) > 1;

    std::sort(
      begin(funcs), end(funcs),
      [] (FuncFamily::PossibleFunc a, const FuncFamily::PossibleFunc b) {
        if (a.inRegular() && !b.inRegular()) return true;
        if (!a.inRegular() && b.inRegular()) return false;
        return string_data_lt_type{}(a.ptr()->cls->name, b.ptr()->cls->name);
      }
    );
    funcs.shrink_to_fit();

    assertx(funcs.size() > 1);

    auto const convert = [&] (const FuncFamily2::StaticInfo& in) {
      FuncFamily::StaticInfo out;
      out.m_numInOut = in.m_numInOut;
      out.m_requiredCoeffects = in.m_requiredCoeffects;
      out.m_coeffectRules = in.m_coeffectRules;
      out.m_paramPreps = in.m_paramPreps;
      out.m_minNonVariadicParams = in.m_minNonVariadicParams;
      out.m_maxNonVariadicParams = in.m_maxNonVariadicParams;
      out.m_isReadonlyReturn = in.m_isReadonlyReturn;
      out.m_isReadonlyThis = in.m_isReadonlyThis;
      out.m_supportsAER = in.m_supportsAER;
      out.m_maybeReified = in.m_maybeReified;
      out.m_maybeCaresAboutDynCalls = in.m_maybeCaresAboutDynCalls;
      out.m_maybeBuiltin = in.m_maybeBuiltin;
      out.m_mayHaveNamedParams = in.m_mayHaveNamedParams;

      auto const it = index.funcFamilyStaticInfos.find(out);
      if (it != end(index.funcFamilyStaticInfos)) return it->first.get();
      return index.funcFamilyStaticInfos.insert(
        std::make_unique<FuncFamily::StaticInfo>(std::move(out)),
        false
      ).first->first.get();
    };

    auto newFuncFamily =
      std::make_unique<FuncFamily>(std::move(funcs), extra);

    always_assert(m_ff->m_allStatic);
    if (m_ff->m_regularStatic) {
      const FuncFamily::StaticInfo* reg = nullptr;
      if (expanded || extra) reg = convert(*m_ff->m_regularStatic);
      newFuncFamily->m_all.m_static =
        expanded ? reg : convert(*m_ff->m_allStatic);
      if (extra) {
        newFuncFamily->m_regular = std::make_unique<FuncFamily::Info>();
        newFuncFamily->m_regular->m_static = reg;
      }
    } else {
      newFuncFamily->m_all.m_static = convert(*m_ff->m_allStatic);
    }

    return index.funcFamilies.insert(
      std::move(newFuncFamily),
      false
    ).first->first.get();
  }
};

using FFStateMap = hphp_fast_map<FuncFamily2::Id, std::unique_ptr<FFState>>;

void clear_overridden_methods(Index::IndexData&, const ClassInfo&);
void convert_method_families(Index::IndexData&,
                             ClassInfo&,
                             const SStringToOneT<FuncFamilyEntry>&,
                             const FFStateMap&);
void add_name_only_method_family(Index::IndexData&,
                                 SString,
                                 const FuncFamilyEntry&,
                                 const FFStateMap&);
void link_func_families(Index::IndexData&);
Index::IndexData::MethodFamilyEntry
make_name_only_method_family(Index::IndexData&,
                             const FuncFamilyEntry&,
                             const FFStateMap&);

//////////////////////////////////////////////////////////////////////

IndexFlattenMetadata make_remote(Index::IndexData& index,
                                 Config config,
                                 Index::Input input,
                                 std::unique_ptr<TicketExecutor> executor,
                                 std::unique_ptr<extern_worker::Client> client,
                                 DisposeCallback dispose);
void make_local(Index::IndexData& index);

void add_system_constants_to_index(Index::IndexData& index);
void add_program_to_index(Index::IndexData& index,
                          bool initializeFuncInfos = true);
void initialize_method_no_override_attrs(php::Program& program);

//////////////////////////////////////////////////////////////////////

void build_subclass_lists(Index::IndexData& index,
                          SubclassMetadata meta,
                          InitTypesMetadata& initTypesMeta);
void build_subclass_lists_local(
  Index::IndexData& index,
  TSStringToOneT<SStringSet> missingMethods
);

void init_types(Index::IndexData& index, InitTypesMetadata meta);
void init_types_local(Index::IndexData& index);

void bundle_classes(Index::IndexData& index);

void check_invariants(const Index::IndexData& index);
void check_local_invariants(const Index::IndexData& index);
//////////////////////////////////////////////////////////////////////

}
