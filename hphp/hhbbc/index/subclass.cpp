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

#include <folly/executors/task_queue/PriorityUnboundedBlockingQueue.h>

#include "hphp/hhbbc/analyze.h"
#include "hphp/hhbbc/unit-util.h"

#include "hphp/zend/zend-string.h"

namespace HPHP::HHBBC {

TRACE_SET_MOD(hhbbc_index)

//////////////////////////////////////////////////////////////////////

using namespace extern_worker;
namespace coro = folly::coro;

//////////////////////////////////////////////////////////////////////

namespace {

//////////////////////////////////////////////////////////////////////

const StaticString s_AsyncGenerator("HH\\AsyncGenerator");
const StaticString s_Generator("Generator");

//////////////////////////////////////////////////////////////////////

using IndexData = Index::IndexData;

//////////////////////////////////////////////////////////////////////
// Subclass list

/*
 * Subclass lists are built in a similar manner as flattening classes,
 * except the order is reversed.
 *
 * However, there is one complication: the transitive children of each
 * class can be huge. In fact, for large hierarchies, they can easily
 * be too large to (efficiently) handle in a single job.
 *
 * Rather than (always) processing everything in a single pass, we
 * might need to use multiple passes to keep the fan-in down. When
 * calculating the work buckets, we keep the size of each bucket into
 * account and don't allow any bucket to grow too large. If it does,
 * we'll just process that bucket, and process any dependencies in the
 * next pass.
 *
 * This isn't sufficient. A single class have (far) more direct
 * children than we want in a single bucket. Multiple passes don't
 * help here because there's no intermediate classes to use as an
 * output. To fix this, we insert "splits", which serve to "summarize"
 * some subset of a class' direct children.
 *
 * For example, suppose a class has 10k direct children, and our
 * maximum bucket size is 1k. On the first pass we'll process all of
 * the children in ~10 different jobs, each one processing 1k of the
 * children, and producing a single split node. The second pass will
 * actually process the class and take all of the splits as inputs
 * (not the actual children). The inputs to the job has been reduced
 * from 10k to 10. This is a simplification. In reality a job can
 * produce multiple splits, and inputs can be a mix of splits and
 * actual classes. In extreme cases, you might need multiple rounds of
 * splits before processing the class.
 *
 * There is one other difference between this and the flatten classes
 * pass. Unlike in flatten classes, every class (except leafs) are
 * "roots" here. We do not promote any dependencies. This causes more
 * work overall, but it lets us process more classes in parallel.
 */

/*
 * Extern-worker job to build ClassInfo2 subclass lists, and calculate
 * various properties on the ClassInfo2 from it.
 */
struct BuildSubclassListJob {
  static std::string name() { return "hhbbc-build-subclass"; }
  static void init(const Config& config) {
    process_init(config.o, config.gd, false);
    ClassGraph::init();
  }
  static void fini() { ClassGraph::destroy(); }

  static SString cinfo_name(const ClassInfo2& c) { return c.name; }
  static SString cinfo_name(const ClassInfo& c) {return c.cls->name; }

  // The remote job reads these from the fields flatten stored on
  // ClassInfo2. ClassInfo lacks them, so local build subclass lists
  // computes them from the class.
  static bool cinfo_is_regular_class(const ClassInfo2& c,
                                     const php::Class&) {
    return c.isRegularClass;
  }
  static bool cinfo_is_regular_class(const ClassInfo&,
                                     const php::Class& cls) {
    return is_regular_class(cls);
  }
  static bool cinfo_is_mock_class(const ClassInfo2& c, const php::Class&) {
    return c.isMockClass;
  }
  static bool cinfo_is_mock_class(const ClassInfo&, const php::Class& cls) {
    return is_mock_class(&cls);
  }
  static bool cinfo_initial_no_reified_init(const ClassInfo2& c,
                                            const php::Class&) {
    return c.initialNoReifiedInit;
  }
  static bool cinfo_initial_no_reified_init(const ClassInfo&,
                                            const php::Class& cls) {
    return initial_no_reified_init(cls);
  }
  static bool cinfo_has_parent(const ClassInfo2& c, const php::Class&) {
    return c.parent != nullptr;
  }
  static bool cinfo_has_parent(const ClassInfo&, const php::Class& cls) {
    return cls.parentName != nullptr;
  }

  // Aggregated data for some group of classes. The data can either
  // come from a split node, or inferred from a group of classes.
  struct Data {
    // Information about all of the methods with a particular name
    // between all of the classes in this Data.
    struct MethInfo {
      // Methods which are present on at least one regular class.
      MethRefSet regularMeths;
      // Methods which are only present on non-regular classes, but is
      // private on at least one class. These are sometimes treated
      // like a regular class.
      MethRefSet nonRegularPrivateMeths;
      // Methods which are only present on non-regular classes (and
      // never private). These three sets are always disjoint.
      MethRefSet nonRegularMeths;

      Optional<FuncFamily2::StaticInfo> allStatic;
      Optional<FuncFamily2::StaticInfo> regularStatic;

      // Whether all classes in this Data have a method with this
      // name.
      bool complete{true};
      // Whether all regular classes in this Data have a method with
      // this name.
      bool regularComplete{true};
      // Whether any of the methods has a private ancestor.
      bool privateAncestor{false};

      // "Promote" each of o's MethRefs if it's in a superior status
      // there, and combine the StaticInfos. The flags are left to the
      // caller.
      void merge(MethInfo&& o) {
        for (auto const& meth : o.regularMeths) {
          if (regularMeths.contains(meth)) continue;
          regularMeths.emplace(meth);
          nonRegularPrivateMeths.erase(meth);
          nonRegularMeths.erase(meth);
        }
        for (auto const& meth : o.nonRegularPrivateMeths) {
          if (regularMeths.contains(meth) ||
              nonRegularPrivateMeths.contains(meth)) {
            continue;
          }
          nonRegularPrivateMeths.emplace(meth);
          nonRegularMeths.erase(meth);
        }
        for (auto const& meth : o.nonRegularMeths) {
          if (regularMeths.contains(meth) ||
              nonRegularPrivateMeths.contains(meth) ||
              nonRegularMeths.contains(meth)) {
            continue;
          }
          nonRegularMeths.emplace(meth);
        }

        auto const mergeStatic = [] (Optional<FuncFamily2::StaticInfo>& dst,
                                     Optional<FuncFamily2::StaticInfo>& src) {
          if (!src) return;
          if (!dst) {
            dst = std::move(*src);
          } else {
            *dst |= *src;
          }
        };
        mergeStatic(allStatic, o.allStatic);
        mergeStatic(regularStatic, o.regularStatic);
      }

      template <typename SerDe> void serde(SerDe& sd) {
        sd(regularMeths, std::less<MethRef>{})
          (nonRegularPrivateMeths, std::less<MethRef>{})
          (nonRegularMeths, std::less<MethRef>{})
          (allStatic)
          (regularStatic)
          (complete)
          (regularComplete)
          (privateAncestor)
          ;
      }
    };
    SStringToOneT<MethInfo> methods;

    // The name of properties which might have null values even if the
    // type-constraint doesn't allow it (due to system provided
    // initial values).
    SStringSet propsWithImplicitNullable;

    // For a given property name, all subclasses which have a
    // declaration for the item. If an entry is present, but the set
    // is empty, it means the property is declared in a subclass, but
    // there's no declaration in this class or parents. We don't track
    // the subclasses precisely in that case because the amount of
    // properties can be huge.
    SStringToOneT<TSStringSet> propDeclInfo;

    SStringToOneT<ClsCnsSubInfo> cnsSubInfo;

    // The classes for whom isMocked would be true due to one of the
    // classes making up this Data. The classes in this set may not
    // necessarily be also part of this Data.
    TSStringSet mockedClasses;

    bool hasConstProp{false};
    bool hasReifiedGeneric{false};

    bool isSubMocked{false};

    // The meaning of these differ depending on whether the ClassInfo
    // contains just it's info, or all of it's subclass info.
    bool hasRegularClass{false};
    bool hasRegularClassFull{false};

    template <typename SerDe> void serde(SerDe& sd) {
      sd(methods, string_data_lt{})
        (propsWithImplicitNullable, string_data_lt{})
        (propDeclInfo, string_data_lt{}, string_data_lt_type{})
        (cnsSubInfo, string_data_lt{})
        (mockedClasses, string_data_lt_type{})
        (hasConstProp)
        (hasReifiedGeneric)
        (isSubMocked)
        (hasRegularClass)
        (hasRegularClassFull)
        ;
    }
  };

  // Split node. Used to wrap a Data when summarizing some subset of a
  // class' children.
  struct Split {
    Split() = default;
    Split(SString name, SString cls) : name{name}, cls{cls} {}

    SString name;
    SString cls;
    CompactVector<SString> children;
    CompactVector<ClassGraph> classGraphs;
    Data data;

    template <typename SerDe> void serde(SerDe& sd) {
      ScopedStringDataIndexer _;
      ClassGraph::ScopedSerdeState _2;
      sd(name)
        (cls)
        (children)
        (classGraphs, nullptr)
        (data)
        ;
    }
  };

  // Mark a dependency on a class to a split node. Since the splits
  // are not actually part of the hierarchy, the relationship between
  // classes and splits cannot be inferred otherwise.
  struct EdgeToSplit {
    SString cls;
    SString split;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(cls)
        (split)
        ;
    }
  };

  // Job output meant to be downloaded and drive the next round.
  struct OutputMeta {
    // For every input ClassInfo, the set of func families present in
    // that ClassInfo's method family table. If the ClassInfo is used
    // as a dep later, these func families need to be provided as
    // well.
    std::vector<hphp_fast_set<FuncFamily2::Id>> funcFamilyDeps;
    // The ids of new (not provided as an input) func families
    // produced. The ids are grouped together to become
    // FuncFamilyGroups.
    std::vector<std::vector<FuncFamily2::Id>> newFuncFamilyIds;
    // Func family entries corresponding to all methods with a
    // particular name encountered in this job. Multiple jobs will
    // generally produce func family entries for the same name, so
    // they must be aggregated together afterwards.
    std::vector<std::pair<SString, FuncFamilyEntry>> nameOnly;
    std::vector<std::vector<SString>> regOnlyEquivCandidates;

    // For every output class, the set of classes which that class has
    // inherited class constants from.
    TSStringToOneT<TSStringSet> cnsBases;

    template <typename SerDe> void serde(SerDe& sd) {
      ScopedStringDataIndexer _;
      sd(funcFamilyDeps, std::less<FuncFamily2::Id>{})
        (newFuncFamilyIds)
        (nameOnly)
        (regOnlyEquivCandidates)
        (cnsBases, string_data_lt_type{}, string_data_lt_type{})
        ;
    }
  };
  using Output = Multi<
    Variadic<std::unique_ptr<ClassInfo2>>,
    Variadic<std::unique_ptr<Split>>,
    Variadic<std::unique_ptr<php::Class>>,
    Variadic<FuncFamilyGroup>,
    Variadic<std::unique_ptr<ClassInfo2>>,
    OutputMeta
  >;

  // Each job takes the list of classes and splits which should be
  // produced, dependency classes and splits (which are not updated),
  // edges between classes and splits, and func families (needed by
  // dependency classes). Leafs are like deps, except they'll be
  // considered as part of calculating the name-only func families
  // because its possible for them to be disjoint from classes.
  // (normal deps are not considered as their data is guaranteed to
  // be included by a class).
  static Output
  run(Variadic<std::unique_ptr<ClassInfo2>> classes,
      Variadic<std::unique_ptr<ClassInfo2>> deps,
      Variadic<std::unique_ptr<ClassInfo2>> leafs,
      Variadic<std::unique_ptr<Split>> splits,
      Variadic<std::unique_ptr<Split>> splitDeps,
      Variadic<std::unique_ptr<php::Class>> phpClasses,
      Variadic<EdgeToSplit> edges,
      Variadic<FuncFamilyGroup> funcFamilies) {
    // Store mappings of names to classes and edges.
    LocalIndex index;

    if constexpr (debug) {
      for (auto const& cinfo : classes.vals) {
        always_assert(!cinfo->classGraph.isMissing());
        always_assert(!cinfo->classGraph.hasCompleteChildren());
        always_assert(!cinfo->classGraph.isConservative());
      }
      for (auto const& cinfo : leafs.vals) {
        always_assert(!cinfo->classGraph.isMissing());
        always_assert(!cinfo->classGraph.hasCompleteChildren());
        always_assert(!cinfo->classGraph.isConservative());
      }
      for (auto const& cinfo : deps.vals) {
        always_assert(!cinfo->classGraph.isMissing());
      }
      for (auto const& split : splits.vals) {
        for (auto const child : split->classGraphs) {
          always_assert(!child.isMissing());
          always_assert(!child.hasCompleteChildren());
          always_assert(!child.isConservative());
        }
      }
      for (auto const& split : splitDeps.vals) {
        for (auto const child : split->classGraphs) {
          always_assert(!child.isMissing());
          always_assert(child.hasCompleteChildren() ||
                        child.isConservative());
        }
      }
    }

    for (auto& cinfo : classes.vals) {
      assertx(!is_closure_name(cinfo->name));
      always_assert(
        index.classInfos.emplace(cinfo->name, cinfo.get()).second
      );
      index.top.emplace(cinfo->name);
    }
    for (auto& cinfo : deps.vals) {
      assertx(!is_closure_name(cinfo->name));
      always_assert(
        index.classInfos.emplace(cinfo->name, cinfo.get()).second
      );
    }
    for (auto& cinfo : leafs.vals) {
      assertx(!is_closure_name(cinfo->name));
      always_assert(
        index.classInfos.emplace(cinfo->name, cinfo.get()).second
      );
    }
    for (auto& split : splits.vals) {
      always_assert(
        index.splits.emplace(split->name, split.get()).second
      );
      index.top.emplace(split->name);
    }
    for (auto& split : splitDeps.vals) {
      assertx(split->children.empty());
      always_assert(
        index.splits.emplace(split->name, split.get()).second
      );
    }
    for (auto& cls : phpClasses.vals) {
      assertx(!is_closure(*cls));
      always_assert(
        index.classes.emplace(cls->name, cls.get()).second
      );
    }
    for (auto& group : funcFamilies.vals) {
      for (auto& ff : group.m_ffs) {
        auto const id = ff->m_id;
        // We could have multiple groups which contain the same
        // FuncFamily, so don't assert uniqueness here. We'll just
        // take the first one we see (they should all be equivalent).
        index.funcFamilies.emplace(id, std::move(ff));
      }
    }

    index.aggregateData.reserve(index.top.size());

    OutputMeta meta;

    // Mark all of the classes (including leafs) as being complete
    // since their subclass lists are correct.
    for (auto& cinfo : leafs.vals) {
      if (cinfo->classGraph.hasCompleteChildren()) continue;
      cinfo->classGraph.setComplete();
    }
    for (auto& cinfo : classes.vals) {
      if (cinfo->classGraph.hasCompleteChildren() ||
          cinfo->classGraph.isConservative()) {
        continue;
      }
      cinfo->classGraph.setComplete();
    }
    for (auto& cinfo : deps.vals) {
      if (cinfo->classGraph.hasCompleteChildren() ||
          cinfo->classGraph.isConservative()) {
        continue;
      }
      cinfo->classGraph.setComplete();
    }
    for (auto& split : splits.vals) {
      for (auto child : split->classGraphs) {
        if (child.hasCompleteChildren() ||
            child.isConservative()) {
          continue;
        }
        child.setComplete();
      }
    }

    // Store the regular-only equivalent classes in the output
    // metadata. This will be used in the init-types pass.
    meta.regOnlyEquivCandidates.reserve(classes.vals.size());
    for (auto& cinfo : classes.vals) {
      meta.regOnlyEquivCandidates.emplace_back();
      auto& candidates = meta.regOnlyEquivCandidates.back();
      for (auto const g : cinfo->classGraph.candidateRegOnlyEquivs()) {
        candidates.emplace_back(g.name());
      }
    }

    // If there's no classes or splits, this job is doing nothing but
    // calculating name only func family entries (so should have at
    // least one leaf).
    if (!index.top.empty()) {
      build_children(index, edges.vals);
      process_roots(index, classes.vals, splits.vals);
    } else {
      assertx(classes.vals.empty());
      assertx(splits.vals.empty());
      assertx(index.splits.empty());
      assertx(index.funcFamilies.empty());
      assertx(!leafs.vals.empty());
      assertx(!index.classInfos.empty());
    }

    meta.nameOnly =
      make_name_only_method_entries(index, classes.vals, leafs.vals);

    // Record dependencies for each input class. A func family is a
    // dependency of the class if it appears in the method families
    // table.
    meta.funcFamilyDeps.reserve(classes.vals.size());
    for (auto const& cinfo : classes.vals) {
      meta.funcFamilyDeps.emplace_back();
      auto& deps = meta.funcFamilyDeps.back();
      for (auto const& [_, entry] : cinfo->methodFamilies) {
        match(
          entry.m_meths,
          [&] (const FuncFamilyEntry::BothFF& e)      { deps.emplace(e.m_ff); },
          [&] (const FuncFamilyEntry::FFAndSingle& e) { deps.emplace(e.m_ff); },
          [&] (const FuncFamilyEntry::FFAndNone& e)   { deps.emplace(e.m_ff); },
          [&] (const FuncFamilyEntry::BothSingle&)    {},
          [&] (const FuncFamilyEntry::SingleAndNone&) {},
          [&] (const FuncFamilyEntry::None&)          {}
        );
      }
    }

    Variadic<FuncFamilyGroup> funcFamilyGroups;
    group_func_families(index, funcFamilyGroups.vals, meta.newFuncFamilyIds);

    auto const addCnsBase = [&] (const ClassInfo2& cinfo) {
      auto& bases = meta.cnsBases[cinfo.name];
      for (auto const& [_, idx] : cinfo.clsConstants) {
        if (!cinfo.name->tsame(idx.idx.cls)) bases.emplace(idx.idx.cls);
      }
    };
    for (auto const& cinfo : classes.vals) addCnsBase(*cinfo);
    for (auto const& cinfo : leafs.vals)   addCnsBase(*cinfo);

    // We only need to provide php::Class which correspond to a class
    // which wasn't a dep.
    phpClasses.vals.erase(
      std::remove_if(
        begin(phpClasses.vals),
        end(phpClasses.vals),
        [&] (const std::unique_ptr<php::Class>& c) {
          return !index.top.contains(c->name);
        }
      ),
      end(phpClasses.vals)
    );

    return std::make_tuple(
      std::move(classes),
      std::move(splits),
      std::move(phpClasses),
      std::move(funcFamilyGroups),
      std::move(leafs),
      std::move(meta)
    );
  }

protected:

  /*
   * MethInfo caching
   *
   * When building a func family, MethRefSets must be sorted, then
   * hashed in order to generate the unique id. Once we do so, we can
   * then check if that func family already exists. For large func
   * families, this can very expensive and we might have to do this
   * (wasted) work multiple times.
   *
   * To avoid this, we add a cache before the sorting/hashing
   * step. Instead of using a func family id (which is the expensive
   * thing to generate), the cache is keyed by the set of methods
   * directly. A commutative hash is used so that we don't actually
   * have to sort the MethRefSets, and equality is just equality of
   * the MethRefSets. Moreover, we make use of hetereogenous lookup to
   * avoid having to copy any MethRefSets (again they can be large)
   * when doing the lookup.
   */

  // What is actually stored in the cache. Keeps a copy of the
  // MethRefSets.
  struct MethInfoTuple {
    MethRefSet regular;
    MethRefSet nonRegularPrivate;
    MethRefSet nonRegular;
  };
  // Used for lookups. Just has pointers to the MethRefSets, so we
  // don't have to do any copying for the lookup.
  struct MethInfoTupleProxy {
    const MethRefSet* regular;
    const MethRefSet* nonRegularPrivate;
    const MethRefSet* nonRegular;
  };

  struct MethInfoTupleHasher {
    using is_transparent = void;

    size_t operator()(const MethInfoTuple& t) const {
      auto const h1 = folly::hash::commutative_hash_combine_range_generic(
        0, MethRef::Hash{}, begin(t.regular), end(t.regular)
      );
      auto const h2 = folly::hash::commutative_hash_combine_range_generic(
        0, MethRef::Hash{}, begin(t.nonRegularPrivate), end(t.nonRegularPrivate)
      );
      auto const h3 = folly::hash::commutative_hash_combine_range_generic(
        0, MethRef::Hash{}, begin(t.nonRegular), end(t.nonRegular)
      );
      return folly::hash::hash_combine(h1, h2, h3);
    }
    size_t operator()(const MethInfoTupleProxy& t) const {
      auto const h1 = folly::hash::commutative_hash_combine_range_generic(
        0, MethRef::Hash{}, begin(*t.regular), end(*t.regular)
      );
      auto const h2 = folly::hash::commutative_hash_combine_range_generic(
        0, MethRef::Hash{}, begin(*t.nonRegularPrivate), end(*t.nonRegularPrivate)
      );
      auto const h3 = folly::hash::commutative_hash_combine_range_generic(
        0, MethRef::Hash{}, begin(*t.nonRegular), end(*t.nonRegular)
      );
      return folly::hash::hash_combine(h1, h2, h3);
    }
  };
  struct MethInfoTupleEquals {
    using is_transparent = void;

    bool operator()(const MethInfoTuple& t1, const MethInfoTuple& t2) const {
      return
        t1.regular == t2.regular &&
        t1.nonRegularPrivate == t2.nonRegularPrivate &&
        t1.nonRegular == t2.nonRegular;
    }
    bool operator()(const MethInfoTupleProxy& t1,
                    const MethInfoTuple& t2) const {
      return
        *t1.regular == t2.regular &&
        *t1.nonRegularPrivate == t2.nonRegularPrivate &&
        *t1.nonRegular == t2.nonRegular;
    }
  };

  struct LocalIndex {
    // All ClassInfos, whether inputs or dependencies.
    TSStringToOneT<ClassInfo2*> classInfos;
    // All splits, whether inputs or dependencies.
    TSStringToOneT<Split*> splits;
    // All php::Class, whether inputs or dependencies.
    TSStringToOneT<php::Class*> classes;

    // ClassInfos and splits which are inputs (IE, we want to
    // calculate data for).
    TSStringSet top;

    // Aggregated data for an input
    TSStringToOneT<Data> aggregateData;

    // Mapping of input ClassInfos/splits to all of their subclasses
    // present in this Job. Some of the children may be splits, which
    // means some subset of the children were processed in another
    // Job.
    TSStringToOneT<std::vector<SString>> children;

    // The leafs in this job. This isn't necessarily an actual leaf,
    // but one whose children haven't been provided in this job
    // (because they've already been processed). Classes which are
    // leafs have information in their ClassInfo2 which reflect all of
    // their subclasses, otherwise just their own information.
    TSStringSet leafs;

    // All func families available in this Job, either from inputs, or
    // created during processing.
    hphp_fast_map<FuncFamily2::Id, std::unique_ptr<FuncFamily2>> funcFamilies;

    // Above mentioned func family cache. If an entry is present here,
    // we know the func family already exists and don't need to do
    // expensive sorting/hashing.
    hphp_fast_map<
      MethInfoTuple,
      FuncFamily2::Id,
      MethInfoTupleHasher,
      MethInfoTupleEquals
    > funcFamilyCache;

    // funcFamilies contains all func families. If a func family is
    // created during processing, it will be inserted here (used to
    // determine outputs).
    std::vector<FuncFamily2::Id> newFuncFamilies;

    php::Class& cls(SString name) {
      auto const it = classes.find(name);
      always_assert(it != end(classes));
      return *it->second;
    }
  };

public:

  // Index for the in-process ("local HHBBC") bottom-up walk. Unlike
  // LocalIndex above, which covers a single bucket and is used by one
  // worker, this holds every class in the program and is written
  // concurrently.
  struct LocalWalkIndex {
    // All ClassInfos, not owned.
    std::vector<ClassInfo*> classInfos;
    // All Classes, in the same order, not owned.
    std::vector<php::Class*> classes;
    // All func families
    folly::ConcurrentHashMap<
      FuncFamily2::Id,
      std::unique_ptr<FuncFamily2>
    > funcFamilies;
    // Cache of the above mentioned func families
    folly::ConcurrentHashMap<
      MethInfoTuple,
      FuncFamily2::Id,
      MethInfoTupleHasher,
      MethInfoTupleEquals
    > funcFamilyCache;
    // Each class' method families, indexed like classInfos.
    std::vector<SStringToOneT<FuncFamilyEntry>> methodFamilies;

    ClassInfo* classInfo(uint32_t pos) {
      always_assert(pos < classInfos.size());
      auto const c = classInfos[pos];
      always_assert(c);
      return c;
    }

    php::Class* cls(uint32_t pos) {
      always_assert(pos < classes.size());
      auto const c = classes[pos];
      always_assert(c);
      return c;
    }
  };

protected:

  // The state of a class whose remaining children were split into slices. The
  // owner fills in this partial state before queueing the slices.
  struct ClassState {
    struct Slice {
      // Positions of the child classes in childEdges adjacency list
      uint32_t begin;
      uint32_t end;
      // Result of the slice's children folded together
      Data data;
    };
    explicit ClassState(uint32_t idx) : idx{idx} {}
    // The class whose children are represented by slices.
    const uint32_t idx;
    // Slices that are remaining to be folded.
    std::atomic<uint32_t> pendingSlices{0};
    // Created once, before any slice is queued and never resized. So each
    // slice's thread can write its own entry without a lock.
    std::vector<Slice> slices;
    // The class's own Data which could contain child data that was folded in
    // before slicing.
    Data data;
  };

  struct ProcessClass {
    uint32_t idx;
  };

  struct ProcessSlice {
    std::shared_ptr<ClassState> state;
    uint32_t sliceIdx;
  };

  struct Stop {};

  using WorkItem = std::variant<ProcessClass, ProcessSlice, Stop>;

public:

  // One name-only func family entry per method name, sorted by name.
  using NameOnlyFamilies = std::vector<std::pair<SString, FuncFamilyEntry>>;

  // Walk every class bottom-up, folding each one's children into it and
  // publishing the result. localIndex must hold every class in subclassMeta.all,
  // in that order, and the class graph they belong to must be live and out of
  // concurrent mode.
  static void process_classes(LocalWalkIndex& localIndex,
                              const SubclassMetadata& subclassMeta,
                              const std::vector<SStringSet>& missingMethods,
                              StructuredLogEntry* sample) {
    trace_time tracer{"build subclass lists local process classes", sample};
    always_assert(subclassMeta.all.size() == subclassMeta.meta.size());
    always_assert(localIndex.classInfos.size() == subclassMeta.all.size());
    always_assert(localIndex.classes.size() == subclassMeta.all.size());
    always_assert(missingMethods.size() == subclassMeta.all.size());

    {
      trace_time t{"build subclass lists local set complete", sample};
      for (auto const& cinfo : localIndex.classInfos) {
        if (cinfo->classGraph.hasCompleteChildren() ||
            cinfo->classGraph.isConservative()) {
          continue;
        }
        cinfo->classGraph.setComplete();
      }
    }

    for (auto const& cinfo : localIndex.classInfos) {
      always_assert(cinfo->classGraph.hasCompleteChildren() ||
                    cinfo->classGraph.isConservative());
    }

    size_t total = subclassMeta.all.size();
    size_t totalEdges = [&]() {
      size_t count = 0;
      for (auto const& name : subclassMeta.all) {
        count += subclassMeta.meta.at(name).parents.size();
      }
      return count;
    }();
    always_assert(total <= std::numeric_limits<uint32_t>::max());
    always_assert(totalEdges <= std::numeric_limits<uint32_t>::max());

    // Build the adjacency lists for both child and parent edges. This avoids
    // looking up subclassMeta by name when we do the graph walk to populate
    // subclass information. childEdges contains the list of child edges for
    // each class in subclassMeta. The children of a class with index idx are
    // present in childEdges in the range [childOff[idx], childOff[idx + 1]).
    // Similarly for parentEdges.
    std::vector<uint32_t> childOff(total + 1);
    std::vector<uint32_t> parentOff(total + 1);
    std::vector<uint32_t> childEdges;
    std::vector<uint32_t> parentEdges;
    {
      trace_time t{"build subclass lists local adjacency list", sample};
      childEdges.reserve(totalEdges);
      parentEdges.reserve(totalEdges);

      for (size_t idx = 0; idx < subclassMeta.all.size(); ++idx) {
        childOff[idx] = childEdges.size();
        parentOff[idx] = parentEdges.size();
        auto const name = subclassMeta.all[idx];
        auto const& meta = subclassMeta.meta.at(name);
        for (auto const child : meta.children) {
          childEdges.emplace_back(subclassMeta.meta.at(child).idx);
        }
        for (auto const parent : meta.parents) {
          parentEdges.emplace_back(subclassMeta.meta.at(parent).idx);
        }
      }
      childOff[total] = childEdges.size();
      parentOff[total] = parentEdges.size();

      always_assert(childEdges.size() == parentEdges.size());
    }

    // Count the children each class is waiting on. Also settle the leafs
    // here without publishing them (they have no subclasses).
    std::vector<std::atomic<uint32_t>> unprocessedChildren(subclassMeta.all.size());
    // For every class, record property names that are declared without
    // AttrNoImplicitNullable anywhere in the subtree.
    std::vector<SStringSet> subPropsWithImplicitNullable(total);
    size_t leafCount = 0;
    for(size_t idx = 0; idx < total; ++idx) {
      unprocessedChildren[idx] = childOff[idx + 1] - childOff[idx];
      if (!unprocessedChildren[idx]) ++leafCount;
    }

    std::vector<uint8_t> subHasReifiedGeneric(total);
    for(size_t idx = 0; idx < total; ++idx) {
      subHasReifiedGeneric[idx] = localIndex.cls(idx)->userAttributes.contains(
        s___Reified.get()
      );
    }

    // Each class starts with a single-method family per method, assuming it
    // isn't overridden; publish widens them as the subtrees fold in. Remote
    // flatten seeds ClassInfo2::methodFamilies the same way.
    localIndex.methodFamilies = parallel::gen(
      total,
      [&] (size_t idx) {
        SStringToOneT<FuncFamilyEntry> families;
        auto const& cls = *localIndex.cls(idx);
        for (auto const& [name, mte] : localIndex.classInfo(idx)->methods) {
          if (is_special_method_name(name)) continue;
          // The method may be inherited, so find the class that defines it.
          auto const ref = mte.meth();
          auto const it = subclassMeta.meta.find(ref.cls);
          always_assert(it != end(subclassMeta.meta));
          auto const& defCls = *localIndex.cls(it->second.idx);
          assertx(ref.idx < defCls.methods.size());
          auto const& meth = *defCls.methods[ref.idx];
          always_assert(
            families.emplace(
              name, make_initial_func_family_entry(cls, meth, mte)
            ).second
          );
        }
        return families;
      }
    );

    // Only classes with children get published, so if there are none there
    // is nothing to walk.
    if (leafCount == total) return;

    // Queue of work items that are ready to be processed - classes that are
    // ready to be processed (all children in its subtree are processed),
    // slices of an expensive class' children, or Stop. Since slices are
    // required to complete the processing of a class, they are ranked higher
    // in priority. Stop is used to stop the processing if we encounter any
    // exception so it is the highest priority.
    folly::PriorityUnboundedBlockingQueue<WorkItem> queue{3};
    folly::Synchronized<std::exception_ptr> firstException;

    size_t seeded = 0;
    for (size_t idx = 0; idx < total; ++idx) {
      if (childOff[idx + 1] != childOff[idx]) continue;
      for (auto k = parentOff[idx]; k < parentOff[idx + 1]; ++k) {
        auto const parentIdx = parentEdges[k];
        auto const prev = unprocessedChildren[parentIdx].fetch_sub(1);
        always_assert(prev > 0);
        if (prev != 1) continue;
        queue.addWithPriority(ProcessClass{parentIdx}, folly::Executor::LO_PRI);
        ++seeded;
      }
    }
    if (Trace::moduleEnabledRelease(Trace::hhbbc_time, 1)) {
      Trace::ftraceRelease(
        "build_subclass_lists_local: {} classes, {} leafs skipped, {} seeded\n",
        total, leafCount, seeded
      );
    }

    // Leafs are settled during seeding and never reach processClass, so
    // they are not part of what the walk has left to do.
    std::atomic<size_t> remaining{total - leafCount};
    auto const workers = parallel::num_threads;

    auto const shouldDistributeChildClasses = [](size_t perChildNs,
                                                 uint32_t remaining) {
      return perChildNs * remaining > 250*1000*1000;  // More than 250 ms remaining
    };

    // Compute the size of a slice heuristically, balancing two guidelines:
    // 1. Don't split the children into more slices than there are threads.
    //    The extra slices can't run in parallel anyway, and cost locking and
    //    thrash to publish and claim.
    // 2. Minimize the total time to process all slices. More slices means
    //    more serial aggregation work; fewer slices means each slice takes
    //    longer. The two balance out when the size of the slice is
    //    sqrt(remaining).
    auto const sliceSize = [](uint32_t remaining) {
      return std::max<uint32_t>(
        std::lround(std::sqrt(double(remaining))),
        (remaining + parallel::num_threads - 1) / parallel::num_threads
      );
    };

    auto const completeClass = [&](uint32_t idx, Data data) {
      subPropsWithImplicitNullable[idx] = data.propsWithImplicitNullable;
      subHasReifiedGeneric[idx] = data.hasReifiedGeneric;
      publish(localIndex, localIndex.classInfo(idx), *localIndex.cls(idx),
              std::move(data), localIndex.methodFamilies[idx]);
      // Add ready parents to the queue
      for (auto k = parentOff[idx]; k < parentOff[idx + 1]; ++k) {
        auto parentIdx = parentEdges[k];
        auto const prev = unprocessedChildren[parentIdx].fetch_sub(1);
        always_assert(prev > 0);
        if (prev == 1) {
          queue.addWithPriority(ProcessClass{parentIdx}, folly::Executor::LO_PRI);
        }
      }
      if (remaining.fetch_sub(1) == 1) {
        for (size_t i = 0; i < workers; ++i) {
          queue.addWithPriority(Stop{}, folly::Executor::HI_PRI);
        }
      }
    };

    auto const foldSlices = [&](ClassState& state) {
      for (auto& slice : state.slices) {
        update_data(state.data, std::move(slice.data));
      }
      completeClass(state.idx, std::move(state.data));
    };

    auto const processSlice = [&](ProcessSlice item) {
      auto& slice = item.state->slices[item.sliceIdx];
      for (auto c = slice.begin; c < slice.end; ++c) {
        auto const childIdx = childEdges[c];
        auto childData = build_data(localIndex, childIdx, true,
                                    subPropsWithImplicitNullable[childIdx],
                                    subHasReifiedGeneric[childIdx],
                                    localIndex.methodFamilies[childIdx],
                                    missingMethods[childIdx]);
        if (c == slice.begin) {
          // Don't merge with a default Data as this can be destructive for
          // boolean fields.
          slice.data = std::move(childData);
        } else {
          update_data(slice.data, std::move(childData));
        }
      }
      if (item.state->pendingSlices.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        // All pending slices have been processed. Fold the slice results
        // into the class result.
        foldSlices(*item.state);
      }
    };

    auto processClass = [&](uint32_t idx) {
      auto data = build_data(localIndex, idx, false,
                             subPropsWithImplicitNullable[idx],
                             subHasReifiedGeneric[idx],
                             localIndex.methodFamilies[idx],
                             missingMethods[idx]);
      always_assert(childOff[idx + 1] > childOff[idx]);

      auto const processChild = [&](uint32_t c) {
        auto const childIdx = childEdges[c];
        auto childData = build_data(localIndex, childIdx, true,
                                    subPropsWithImplicitNullable[childIdx],
                                    subHasReifiedGeneric[childIdx],
                                    localIndex.methodFamilies[childIdx],
                                    missingMethods[childIdx]);
        update_data(data, std::move(childData));
      };

      auto const childBegin = childOff[idx];
      auto const childEnd = childOff[idx+1];
      auto k = childBegin;
      uint32_t nextCheck = 1;
      uint32_t sizeOfSlice = 0;
      auto const childStartTime = std::chrono::steady_clock::now();
      for (; k < childEnd; ++k) {
        auto const done = k - childBegin;
        if (done == nextCheck) {
          // Exponentially increase the interval at which we check if we need
          // to distribute the children
          nextCheck = nextCheck  < 64 ? nextCheck * 2 : nextCheck + 64;
          auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - childStartTime
          ).count();
          auto avgChildBuildNs = elapsedNs/done;
          if (shouldDistributeChildClasses(avgChildBuildNs, childEnd - k)) {
            sizeOfSlice = sliceSize(childEnd - k);
            break;
          }
        }
        processChild(k);
      }

      if (k == childEnd) {
        completeClass(idx, std::move(data));
        return;
      }

      always_assert(sizeOfSlice > 0);
      auto state = std::make_shared<ClassState>(idx);
      state->data = std::move(data);
      state->slices.reserve((childEnd - k + sizeOfSlice - 1)/ sizeOfSlice);
      for (auto i = k; i < childEnd; i += sizeOfSlice) {
        state->slices.push_back(
          {i, std::min<uint32_t>(i + sizeOfSlice, childEnd)}
        );
      }
      auto const count = state->slices.size();
      // Cast to uint32_t is okay since we should never have more slices than
      // the number of threads.
      state->pendingSlices.store(static_cast<uint32_t>(count), std::memory_order_relaxed);
      for (uint32_t s = 0; s < count; ++s) {
        queue.addWithPriority(ProcessSlice{state, s}, folly::Executor::MID_PRI);
      }
    };

    // Walk the graph
    {
      trace_time t{"build subclass lists local aggregate and publish", sample};
      parallel::thread_pool pool;

      pool.run(
        workers,
        [&](size_t) {
          try {
            while(true) {
              auto item = queue.take(); // Blocks if the queue is empty
              auto const stop = match<bool>(
                item,
                [&] (ProcessClass& c) { processClass(c.idx); return false; },
                [&] (ProcessSlice& s) { processSlice(std::move(s)); return false; },
                [&] (Stop&) {return true;}
              );
              if (stop) break;
            }
          } catch (...) {
            // All exceptions are caught here, set the firstException variable
            // and queue work items to stop the threads.
            auto const first = [&] {
              auto locked = firstException.wlock();
              if (*locked) return false;
              *locked = std::current_exception();
              return true;
            }();
            if (first) {
              for (size_t i = 0; i < workers; ++i) {
                queue.addWithPriority(Stop{}, folly::Executor::HI_PRI);
              }
            }
          }
        }
      );

      if (auto locked = firstException.rlock(); *locked) {
        std::rethrow_exception(*locked);
      }

      always_assert_flog(remaining.load() == 0, "Failed to process {}\n", remaining.load());
    }
  }

protected:

  // Take all of the func families produced by this job and group them
  // together into FuncFamilyGroups. We produce both the
  // FuncFamilyGroups themselves, but also the associated ids in each
  // group (which will be output as metadata).
  static void group_func_families(
    LocalIndex& index,
    std::vector<FuncFamilyGroup>& groups,
    std::vector<std::vector<FuncFamily2::Id>>& ids
  ) {
    constexpr size_t kGroupSize = 5000;

    // The grouping algorithm is very simple. First we sort all of the
    // func families by size. We then just group adjacent families
    // until their total size exceeds some threshold. Once it does, we
    // start a new group.
    std::sort(
      begin(index.newFuncFamilies),
      end(index.newFuncFamilies),
      [&] (const FuncFamily2::Id& id1, const FuncFamily2::Id& id2) {
        auto const& ff1 = index.funcFamilies.at(id1);
        auto const& ff2 = index.funcFamilies.at(id2);
        auto const size1 =
          ff1->m_regular.size() +
          ff1->m_nonRegularPrivate.size() +
          ff1->m_nonRegular.size();
        auto const size2 =
          ff2->m_regular.size() +
          ff2->m_nonRegularPrivate.size() +
          ff2->m_nonRegular.size();
        if (size1 != size2) return size1 < size2;
        return id1 < id2;
      }
    );

    size_t current = 0;
    for (auto const& id : index.newFuncFamilies) {
      auto& ff = index.funcFamilies.at(id);
      auto const size =
        ff->m_regular.size() +
        ff->m_nonRegularPrivate.size() +
        ff->m_nonRegular.size();
      if (groups.empty() || current > kGroupSize) {
        groups.emplace_back();
        ids.emplace_back();
        current = 0;
      }
      groups.back().m_ffs.emplace_back(std::move(ff));
      ids.back().emplace_back(id);
      current += size;
    }
  }

  // Produce a set of name-only func families from the given set of
  // roots and leafs. It is assumed that any roots have already been
  // processed by process_roots, so that they'll have any appropriate
  // method families on them. Only entries which are "first name" are
  // processed.
  static std::vector<std::pair<SString, FuncFamilyEntry>>
  make_name_only_method_entries(
    LocalIndex& index,
    const std::vector<std::unique_ptr<ClassInfo2>>& roots,
    const std::vector<std::unique_ptr<ClassInfo2>>& leafs
  ) {
    SStringToOneT<Data::MethInfo> infos;

    // Use the already calculated method family and merge
    // it's contents into what we already have.
    auto const process = [&] (const ClassInfo2* cinfo,
                              SString name) {
      auto const it = cinfo->methodFamilies.find(name);
      always_assert(it != end(cinfo->methodFamilies));
      auto& info = infos[name];
      info.complete = false;
      info.regularComplete = false;
      info.merge(meth_info_from_func_family_entry(index, it->second));
    };

    // First process the roots. These methods might be overridden or
    // not.
    for (auto const& cinfo : roots) {
      for (auto const& [name, mte] : cinfo->methods) {
        if (!mte.firstName()) continue;
        if (!has_name_only_func_family(name)) continue;
        process(cinfo.get(), name);
      }
    }

    // Leafs are by definition always AttrNoOverride.
    for (auto const& cinfo : leafs) {
      for (auto const& [name, mte] : cinfo->methods) {
        if (!mte.firstName()) continue;
        if (!has_name_only_func_family(name)) continue;
        process(cinfo.get(), name);
      }
    }

    // Make the MethInfo order deterministic
    std::vector<SString> sorted;
    sorted.reserve(infos.size());
    for (auto const& [name, _] : infos) sorted.emplace_back(name);
    std::sort(begin(sorted), end(sorted), string_data_lt{});

    std::vector<std::pair<SString, FuncFamilyEntry>> entries;
    entries.reserve(infos.size());

    // Turn the MethInfos into FuncFamilyEntries
    for (auto const name : sorted) {
      auto& info = infos.at(name);
      entries.emplace_back(
        name,
        make_method_family_entry(index, name, std::move(info))
      );
    }
    return entries;
  }

public:

  // Like the remote version above, but over every class at once. Returns one
  // name-only func family entry per method name, sorted by name.
  static NameOnlyFamilies make_name_only_method_entries(LocalWalkIndex& index) {
    SStringToOneT<std::vector<uint32_t>> methodNameToClassIdxs;
    for (uint32_t idx = 0; idx < index.classInfos.size(); ++idx) {
      for (auto const& [name, mte] : index.classInfo(idx)->methods) {
        if (!mte.firstName()) continue;
        if (!has_name_only_func_family(name)) continue;
        methodNameToClassIdxs[name].emplace_back(idx);
      }
    }

    std::vector<SString> sorted;
    sorted.reserve(methodNameToClassIdxs.size());
    for (auto const& [name, _] : methodNameToClassIdxs) {
      sorted.emplace_back(name);
    }
    std::sort(begin(sorted), end(sorted), string_data_lt{});

    return parallel::map(
      sorted,
      [&] (SString name) {
        Data::MethInfo info;
        info.complete = false;
        info.regularComplete = false;
        for (auto const idx : methodNameToClassIdxs.at(name)) {
          auto const& families = index.methodFamilies[idx];
          auto const it = families.find(name);
          always_assert(it != end(families));
          info.merge(meth_info_from_func_family_entry(index, it->second));
        }
        return std::make_pair(
          name,
          make_method_family_entry(index, name, std::move(info))
        );
      }
    );
  }

protected:

  // From the information present in the inputs, calculate a mapping
  // of classes and splits to their children (which can be other
  // classes or split nodes). This is not just direct children, but
  // all transitive subclasses.
  static void build_children(LocalIndex& index,
                             const std::vector<EdgeToSplit>& edges) {
    TSStringToOneT<TSStringSet> children;
    // First record direct children. This can be inferred from the
    // parents of all present ClassInfos:

    // Everything starts out as a leaf.
    index.leafs.reserve(index.classInfos.size());
    for (auto const [name, _] : index.classInfos) {
      index.leafs.emplace(name);
    }

    auto const onParent = [&] (SString parent, const ClassInfo2* child) {
      // Due to how work is divided, a class might have parents not
      // present in this job. Ignore those.
      if (!index.classInfos.contains(parent)) return;
      children[parent].emplace(child->name);
      // If you're a parent, you're not a leaf.
      index.leafs.erase(parent);
    };

    for (auto const [name, cinfo] : index.classInfos) {
      if (cinfo->parent) onParent(cinfo->parent, cinfo);
      for (auto const iface : cinfo->classGraph.declInterfaces()) {
        onParent(iface.name(), cinfo);
      }
      for (auto const trait : cinfo->classGraph.usedTraits()) {
        onParent(trait.name(), cinfo);
      }
    }

    // Use the edges provided to the Job to know the mapping from
    // ClassInfo to split (it cannot be inferred otherwise).
    for (auto const& edge : edges) {
      SCOPE_ASSERT_DETAIL("Edge not present in job") {
        return fmt::format("{} -> {}", edge.cls->data(), edge.split->data());
      };
      assertx(index.classInfos.contains(edge.cls));
      assertx(index.splits.contains(edge.split));
      children[edge.cls].emplace(edge.split);
    }

    // Every "top" ClassInfo also has itself as a subclass (this
    // matches the semantics of the subclass list and simplifies the
    // processing).
    for (auto const name : index.top) {
      if (auto const split = folly::get_default(index.splits, name)) {
        // Copy the children list out of the split and add it to the
        // map.
        auto& c = children[name];
        for (auto const child : split->children) {
          assertx(index.classInfos.contains(child) ||
                  index.splits.contains(child));
          c.emplace(child);
        }
      }
    }

    // Calculate the indegree for all children. The indegree for a given node
    // differs depending on the top used, so these are calculated separately.
    auto const getIndegree = [&](SString root) {
      TSStringSet visited;
      TSStringSet toExplore{root};
      TSStringSet toExploreNext;
      TSStringToOneT<uint32_t> indegree;

      while (!toExplore.empty()) {
        toExploreNext.clear();
        for (auto const child : toExplore) {
          if (visited.contains(child)) continue;
          visited.emplace(child);
          auto const it = children.find(child);
          // May not exist in children if processed in earlier round.
          if (it == end(children)) continue;
          for (auto const c : it->second) {
            indegree[c]++;
            toExploreNext.emplace(c);
          }
        }
        std::swap(toExplore, toExploreNext);
      }
      return indegree;
    };

    // Topological sort the transitive children for each node.
    for (auto& [name, _] : children) {
      auto indegree = getIndegree(name);
      std::vector<SString> sorted{name};

      int sortedBegin = 0;
      int sortedEnd = sorted.size();

      while (sortedBegin != sortedEnd) {
        for (int i = sortedBegin; i < sortedEnd; i++) {
          auto const cls = sorted[i];
          auto const it = children.find(cls);
          if (it == end(children)) continue;
          std::vector<SString> clsChildren{begin(it->second), end(it->second)};
          std::sort(
            begin(clsChildren),
            end(clsChildren),
            string_data_lt_type{}
          );
          for (auto const c : clsChildren) {
            indegree[c]--;
            if (indegree[c] == 0) sorted.emplace_back(c);
          }
        }
        sortedBegin = sortedEnd;
        sortedEnd = sorted.size();
      }
      assertx(indegree.size() + 1 == sorted.size());
      index.children[name] = std::move(sorted);
    }
  }

  static FuncFamily2::StaticInfo static_info_from_meth_meta(
    const FuncFamilyEntry::MethMetadata& meta
  ) {
    FuncFamily2::StaticInfo info;
    info.m_numInOut = meta.m_numInOut;
    info.m_requiredCoeffects = meta.m_requiredCoeffects;
    info.m_coeffectRules = meta.m_coeffectRules;
    info.m_paramPreps = meta.m_prepKinds;
    info.m_minNonVariadicParams = info.m_maxNonVariadicParams =
      meta.m_nonVariadicParams;
    info.m_isReadonlyReturn = yesOrNo(meta.m_isReadonlyReturn);
    info.m_isReadonlyThis = yesOrNo(meta.m_isReadonlyThis);
    info.m_supportsAER = yesOrNo(meta.m_supportsAER);
    info.m_maybeReified = meta.m_isReified;
    info.m_maybeCaresAboutDynCalls = meta.m_caresAboutDyncalls;
    info.m_maybeBuiltin = meta.m_builtin;
    info.m_mayHaveNamedParams = meta.m_hasNamedParams;
    return info;
  }

  // Turn a FuncFamilyEntry into an equivalent Data::MethInfo.
  template <typename I>
  static Data::MethInfo
  meth_info_from_func_family_entry(I& index,
                                   const FuncFamilyEntry& entry) {
    Data::MethInfo info;
    info.complete = !entry.m_allIncomplete;
    info.regularComplete = !entry.m_regularIncomplete;
    info.privateAncestor = entry.m_privateAncestor;

    auto const getFF = [&] (const FuncFamily2::Id& id)
      -> const FuncFamily2& {
      auto const it = index.funcFamilies.find(id);
      always_assert_flog(
        it != end(index.funcFamilies),
        "Tried to access non-existent func-family '{}'",
        id.toString()
      );
      return *it->second;
    };

    match(
      entry.m_meths,
      [&] (const FuncFamilyEntry::BothFF& e) {
        auto const& ff = getFF(e.m_ff);
        info.regularMeths.insert(
          begin(ff.m_regular),
          end(ff.m_regular)
        );
        info.nonRegularPrivateMeths.insert(
          begin(ff.m_nonRegularPrivate),
          end(ff.m_nonRegularPrivate)
        );
        info.nonRegularMeths.insert(
          begin(ff.m_nonRegular),
          end(ff.m_nonRegular)
        );
        assertx(ff.m_allStatic);
        assertx(ff.m_regularStatic);
        info.allStatic = ff.m_allStatic;
        info.regularStatic = ff.m_regularStatic;
      },
      [&] (const FuncFamilyEntry::FFAndSingle& e) {
        auto const& ff = getFF(e.m_ff);
        info.nonRegularMeths.insert(
          begin(ff.m_nonRegular),
          end(ff.m_nonRegular)
        );
        if (e.m_nonRegularPrivate) {
          assertx(ff.m_nonRegularPrivate.size() == 1);
          assertx(ff.m_nonRegularPrivate[0] == e.m_regular);
          info.nonRegularPrivateMeths.emplace(e.m_regular);
        } else {
          assertx(ff.m_regular.size() == 1);
          assertx(ff.m_regular[0] == e.m_regular);
          info.regularMeths.emplace(e.m_regular);
        }
        assertx(ff.m_allStatic);
        assertx(ff.m_regularStatic);
        info.allStatic = ff.m_allStatic;
        info.regularStatic = ff.m_regularStatic;
      },
      [&] (const FuncFamilyEntry::FFAndNone& e) {
        auto const& ff = getFF(e.m_ff);
        assertx(ff.m_regular.empty());
        info.nonRegularMeths.insert(
          begin(ff.m_nonRegular),
          end(ff.m_nonRegular)
        );
        assertx(ff.m_allStatic);
        assertx(!ff.m_regularStatic);
        info.allStatic = ff.m_allStatic;
      },
      [&] (const FuncFamilyEntry::BothSingle& e) {
        if (e.m_nonRegularPrivate) {
          info.nonRegularPrivateMeths.emplace(e.m_all);
        } else {
          info.regularMeths.emplace(e.m_all);
        }
        info.allStatic = info.regularStatic =
          static_info_from_meth_meta(e.m_meta);
      },
      [&] (const FuncFamilyEntry::SingleAndNone& e) {
        info.nonRegularMeths.emplace(e.m_all);
        info.allStatic = static_info_from_meth_meta(e.m_meta);
      },
      [&] (const FuncFamilyEntry::None&) {
        assertx(!info.complete);
      }
    );

    return info;
  }

  // hackc sets AttrNoReifiedInit exactly when a class has no parent and
  // defines its own 86reifiedinit. Flatten overwrites the attr, but HHBBC
  // never adds or removes 86reifiedinit, so the original value can be
  // recovered from the class.
  static bool initial_no_reified_init(const php::Class& cls) {
    if (cls.parentName) return false;
    return std::any_of(
      begin(cls.methods),
      end(cls.methods),
      [] (const std::unique_ptr<php::Func>& f) {
        return f->name == s_86reifiedinit.get();
      }
    );
  }

  // Build the Data for a single class, to be folded into its parents. Shared
  // by the remote job and local build subclass lists.
  //
  // subtreeComplete: cinfo was already processed (e.g. a child from an earlier
  // round or iteration), so its subtree-wide fields, such as whether any
  // subclass is regular, can be trusted. If false, only the class's own
  // information is used.
  template <typename Index, typename CInfo>
  static Data build_data_for_class(Index& index,
                                   const CInfo* cinfo,
                                   const php::Class& cls,
                                   bool subtreeComplete,
                                   const SStringSet& subPropsWithImplicitNullable,
                                   bool subHasReifiedGeneric,
                                   const SStringToOneT<FuncFamilyEntry>& methodFamilies,
                                   const SStringSet& missingMethods) {
    // The remote job always works on ClassInfo2; the in-process walk takes
    // ClassInfo.
    static_assert(std::is_same_v<Index, LocalWalkIndex> ||
                  std::is_same_v<CInfo, ClassInfo2>);
    Data data;

    // Use the method family table to build initial MethInfos (if
    // the ClassInfo hasn't been processed this will be empty).
    for (auto const& [name, entry] : methodFamilies) {
      data.methods.emplace(
        name,
        meth_info_from_func_family_entry(index, entry)
      );
    }


    if constexpr (debug) {
      for (auto const& [name, mte] : cinfo->methods) {
        if (is_special_method_name(name)) continue;

        // Every method should have a methodFamilies entry. If this
        // method is AttrNoOverride, it shouldn't have a FuncFamily
        // associated with it.
        auto const it = methodFamilies.find(name);
        always_assert(it != end(methodFamilies));

        if (mte.attrs & AttrNoOverride) {
          always_assert(
            std::get_if<FuncFamilyEntry::BothSingle>(&it->second.m_meths) ||
            std::get_if<FuncFamilyEntry::SingleAndNone>(&it->second.m_meths)
          );
        }
      }
    }

    // Create a MethInfo for any missing methods as well.
    for (auto const name : missingMethods) {
      assertx(!cinfo->methods.contains(name));
      if (data.methods.contains(name)) continue;
      // The MethInfo will be empty, and be marked as incomplete.
      auto& info = data.methods[name];
      info.complete = false;
      if (cinfo_is_regular_class(*cinfo, cls)) info.regularComplete = false;
    }

    data.hasConstProp = cinfo->subHasConstProp;
    data.hasReifiedGeneric = subHasReifiedGeneric;

    // If this is a mock class, any direct parent of this class
    // should be marked as mocked.
    if (cinfo_is_mock_class(*cinfo, cls)) {
      for (auto const p : cinfo->classGraph.directParents()) {
        data.mockedClasses.emplace(p.name());
      }
    }
    data.isSubMocked = cinfo->isMocked || cinfo->isSubMocked;

    data.hasRegularClass = cinfo_is_regular_class(*cinfo, cls);
    data.hasRegularClassFull =
      data.hasRegularClass || cinfo->classGraph.mightHaveRegularSubclass();
    if (!data.hasRegularClass && subtreeComplete) {
      data.hasRegularClass = data.hasRegularClassFull;
    }

    for (auto const& prop : cls.properties) {
      if (!(prop.attrs & (AttrStatic|AttrPrivate|AttrNoImplicitNullable))) {
        data.propsWithImplicitNullable.emplace(prop.name);
      }
    }
    if (subtreeComplete) {
      // Add the implicitly nullable property names collected from this
      // class's subtree. publish uses them to clear AttrNoImplicitNullable on
      // ancestors that declare the same property.
      //
      // Local build subclass lists folds each class only into its direct
      // parents, so without this a redeclaration further down (C below) would
      // never reach an ancestor (A) when the classes in between (B) don't
      // redeclare the property. Remote passes an empty set, since each job
      // folds every descendant into its roots directly.
      //
      // Example:
      //   abstract class A { protected ?string $p = 'default'; }
      //   class B extends A {}
      //   final class C extends B {
      //     protected ?string $p;   // no initializer: starts as null
      //   }
      data.propsWithImplicitNullable.insert(
        begin(subPropsWithImplicitNullable),
        end(subPropsWithImplicitNullable)
      );
    }

    if constexpr (!std::is_same_v<Index, LocalWalkIndex>) {
      // Only AnalysisIndex reads cnsSubInfo and propDeclInfo, the in-process
      // BuildSubclassLists never builds one, so only aggregate this
      // information for the remote job.
      data.cnsSubInfo = cinfo->cnsSubInfo;
      // propDeclInfo's subDecls are only used by AnalysisIndex. The local
      // (in-process) path never uses them.
      for (auto const& [n, info] : cinfo->propDeclInfo) {
        auto& decls = data.propDeclInfo[n];
        decls = info.subDecls;
        if (info.decl) decls.emplace(info.decl);
      }
    }
    return data;
  }

  // Create a Data representing the single ClassInfo or split with the
  // name "clsname". Used by the remote build subclass lists job.
  static Data build_data(LocalIndex& index, SString clsname) {
    static const SStringSet kEmpty;
    // Does this name represent a class?
    if (auto const cinfo = folly::get_default(index.classInfos, clsname)) {
      return build_data_for_class(
        index,
        cinfo,
        index.cls(cinfo->name),
        index.leafs.contains(clsname),
        kEmpty,
        cinfo->subHasReifiedGeneric,
        cinfo->methodFamilies,
        cinfo->missingMethods
      );
    }

    // It doesn't represent a class. It should represent a
    // split.

    // A split cannot be both a root and a dependency due to how we
    // set up the buckets.
    assertx(!index.top.contains(clsname));
    auto const split = folly::get_default(index.splits, clsname);
    always_assert(split != nullptr);
    assertx(split->children.empty());
    // Split already contains the Data, so nothing to do but return
    // it.
    return split->data;
  }

  static Data build_data(LocalWalkIndex& index, uint32_t idx, bool isChild,
                         const SStringSet& subPropsWithImplicitNullable,
                         bool subHasReifiedGeneric,
                         const SStringToOneT<FuncFamilyEntry>& methodFamilies,
                         const SStringSet& missingMethods) {
    return build_data_for_class(
      index,
      index.classInfo(idx),
      *index.cls(idx),
      isChild,
      subPropsWithImplicitNullable,
      subHasReifiedGeneric,
      methodFamilies,
      missingMethods
    );
  }

  static void update_data(Data& data, Data childData) {
    // Combine MethInfos for each method name:
    folly::erase_if(
      data.methods,
      [&] (std::pair<const SString, Data::MethInfo>& p) {
        auto const name = p.first;
        auto& info = p.second;

        if (auto const childInfo =
            folly::get_ptr(childData.methods, name)) {
          // There's a MethInfo with that name in the child.
          info.complete &= childInfo->complete;
          if (childData.hasRegularClassFull) {
            info.regularComplete &= childInfo->regularComplete;
            info.privateAncestor |= childInfo->privateAncestor;
          } else {
            assertx(childInfo->regularComplete);
            assertx(!childInfo->privateAncestor);
          }
          info.merge(std::move(*childInfo));
          return false;
        }

        // There's no MethInfo with that name in the child. We might
        // still want to keep the MethInfo because it will be needed
        // for expanding abstract class/interface method
        // families. If the child has a regular class, we can remove
        // it (it won't be part of the expansion).
        return
          childData.hasRegularClass ||
          !info.regularComplete ||
          is_special_method_name(name) ||
          name == s_construct.get();
      }
    );

    // Since we drop non-matching method names only if the class has
    // a regular class, it introduces an ordering dependency. If the
    // first class we encounter has a regular class, everything
    // works fine. However, if the first class we encounter does not
    // have a regular class, the Data will have its methods. If we
    // eventually process a class which does have a regular class,
    // we'll never process it's non-matching methods (because we
    // iterate over data.methods). They won't end up in data.methods
    // whereas they would if a class with regular class was
    // processed first. Detect this condition and manually add such
    // methods to data.methods.
    if (!data.hasRegularClass) {
      for (auto& [name, info] : childData.methods) {
        if (!info.regularComplete) continue;
        if (is_special_method_name(name)) continue;
        if (name == s_construct.get()) continue;
        if (data.methods.contains(name)) continue;
        auto& newInfo = data.methods[name];
        newInfo.regularMeths = std::move(info.regularMeths);
        newInfo.nonRegularPrivateMeths =
          std::move(info.nonRegularPrivateMeths);
        newInfo.nonRegularMeths = std::move(info.nonRegularMeths);
        newInfo.allStatic = std::move(info.allStatic);
        newInfo.regularStatic = std::move(info.regularStatic);
        newInfo.complete = false;
        newInfo.regularComplete = true;
        newInfo.privateAncestor = info.privateAncestor;
      }
    }

    data.propsWithImplicitNullable.insert(
      begin(childData.propsWithImplicitNullable),
      end(childData.propsWithImplicitNullable)
    );

    for (auto const& [n, d] : childData.propDeclInfo) {
      data.propDeclInfo[n].insert(begin(d), end(d));
    }

    for (auto& [n, i] : data.cnsSubInfo) {
      if (childData.cnsSubInfo.contains(n)) continue;
      i |= ClsCnsSubInfo::missing();
    }
    for (auto& [n, i] : childData.cnsSubInfo) {
      if (auto old = folly::get_ptr(data.cnsSubInfo, n)) {
        *old |= i;
        if (old->dynamic.size() > options.preciseSubclassDynamicCNSLimit) {
          *old = ClsCnsSubInfo::conservative();
        }
      } else {
        i |= ClsCnsSubInfo::missing();
        data.cnsSubInfo.emplace(n, std::move(i));
      }
    }

    data.mockedClasses.insert(
      begin(childData.mockedClasses),
      end(childData.mockedClasses)
    );

    // The rest are booleans which can just be unioned together.
    data.hasConstProp |= childData.hasConstProp;
    data.hasReifiedGeneric |= childData.hasReifiedGeneric;
    data.isSubMocked |= childData.isSubMocked;
    data.hasRegularClass |= childData.hasRegularClass;
    data.hasRegularClassFull |= childData.hasRegularClassFull;
  }

  // Obtain a Data for the given class/split named "top".
  // @param calculatedAcc: an accumulator passed in to track nodes we process
  // while processing children recursively
  static Data aggregate_data(LocalIndex& index,
                             SString top,
                             TSStringSet& calculatedAcc) {
    assertx(index.top.contains(top));

    auto const& children = [&]() -> const std::vector<SString>& {
      auto const it = index.children.find(top);
      always_assert(it != end(index.children));
      assertx(!it->second.empty());
      return it->second;
    }();

    auto const it = index.aggregateData.find(top);
    if (it != end(index.aggregateData)) {
      for (auto const child : children) calculatedAcc.emplace(child);
      return it->second;
    }

    Data data;
    auto first = true;
    // Set of children calculated for current top to ensure we don't
    // duplicate work.
    TSStringSet calculatedForTop;

    // For each child of the class/split (for classes this includes
    // the top class itself), we create a Data, then union it together
    // with the rest.
    size_t childIdx = 0;
    while (calculatedForTop.size() < children.size()) {
      auto const child = children[childIdx++];
      if (calculatedForTop.contains(child)) continue;
      // Top Splits have no associated data yet.
      if (index.top.contains(child) && index.splits.contains(child)) {
        calculatedForTop.emplace(child);
        continue;
      }

      auto childData = [&]() {
        if (index.top.contains(child) && !child->tsame(top)) {
          return aggregate_data(index, child, calculatedForTop);
        } else {
          calculatedForTop.emplace(child);
          return build_data(index, child);
        }
      }();

      // The first Data has nothing to union with, so just use it as is.
      if (first) {
        data = std::move(childData);
        first = false;
        continue;
      }
      update_data(data, std::move(childData));
    }

    for (auto const cls : calculatedForTop) calculatedAcc.emplace(cls);
    always_assert(index.aggregateData.emplace(top, data).second);
    return data;
  }

   // Obtain a Data for the given class/split named "top".
  static Data aggregate_data(LocalIndex& index, SString top) {
    TSStringSet calculated;
    return aggregate_data(index, top, calculated);
  }

  // Create (or re-use an existing) FuncFamily for the given MethInfo.
  static FuncFamily2::Id make_func_family(
    LocalIndex& index,
    SString name,
    Data::MethInfo info
  ) {
    // We should have more than one method because otherwise we
    // shouldn't be trying to create a FuncFamily for it.
    assertx(
      info.regularMeths.size() +
      info.nonRegularPrivateMeths.size() +
      info.nonRegularMeths.size() > 1
    );

    // Before doing the expensive sorting and hashing, see if this
    // FuncFamily already exists. If so, just return the id.
    if (auto const id = folly::get_ptr(
        index.funcFamilyCache,
        MethInfoTupleProxy{
          &info.regularMeths,
          &info.nonRegularPrivateMeths,
          &info.nonRegularMeths
        }
      )) {
      return *id;
    }

    // Nothing in the cache. We need to do the expensive step of
    // actually creating the FuncFamily.

    // First sort the methods so they're in deterministic order.
    std::vector<MethRef> regular{
      begin(info.regularMeths), end(info.regularMeths)
    };
    std::vector<MethRef> nonRegularPrivate{
      begin(info.nonRegularPrivateMeths), end(info.nonRegularPrivateMeths)
    };
    std::vector<MethRef> nonRegular{
      begin(info.nonRegularMeths), end(info.nonRegularMeths)
    };
    std::sort(begin(regular), end(regular));
    std::sort(begin(nonRegularPrivate), end(nonRegularPrivate));
    std::sort(begin(nonRegular), end(nonRegular));

    // Create the id by hashing the methods:
    SHA1Hasher hasher;
    {
      auto const size1 = regular.size();
      auto const size2 = nonRegularPrivate.size();
      auto const size3 = nonRegular.size();
      hasher.update((const char*)&size1, sizeof(size1));
      hasher.update((const char*)&size2, sizeof(size2));
      hasher.update((const char*)&size3, sizeof(size3));
    }
    for (auto const& m : regular) {
      hasher.update(m.cls->data(), m.cls->size());
      hasher.update((const char*)&m.idx, sizeof(m.idx));
    }
    for (auto const& m : nonRegularPrivate) {
      hasher.update(m.cls->data(), m.cls->size());
      hasher.update((const char*)&m.idx, sizeof(m.idx));
    }
    for (auto const& m : nonRegular) {
      hasher.update(m.cls->data(), m.cls->size());
      hasher.update((const char*)&m.idx, sizeof(m.idx));
    }
    auto const id = hasher.finish();

    // See if this id exists already. If so, record it in the cache
    // and we're done.
    if (index.funcFamilies.contains(id)) {
      index.funcFamilyCache.emplace(
        MethInfoTuple{
          std::move(info.regularMeths),
          std::move(info.nonRegularPrivateMeths),
          std::move(info.nonRegularMeths)
        },
        id
      );
      return id;
    }

    // It's a new id. Create the actual FuncFamily:

    regular.shrink_to_fit();
    nonRegularPrivate.shrink_to_fit();
    nonRegular.shrink_to_fit();

    auto ff = std::make_unique<FuncFamily2>();
    ff->m_id = id;
    ff->m_name = name;
    ff->m_regular = std::move(regular);
    ff->m_nonRegularPrivate = std::move(nonRegularPrivate);
    ff->m_nonRegular = std::move(nonRegular);
    ff->m_allStatic = std::move(info.allStatic);
    ff->m_regularStatic = std::move(info.regularStatic);

    always_assert(
      index.funcFamilies.emplace(id, std::move(ff)).second
    );
    index.newFuncFamilies.emplace_back(id);
    index.funcFamilyCache.emplace(
      MethInfoTuple{
        std::move(info.regularMeths),
        std::move(info.nonRegularPrivateMeths),
        std::move(info.nonRegularMeths)
      },
      id
    );

    return id;
  }

  // As above, but for the concurrent walk. The two differ only in how
  // they reach the func-family tables: this one may race with other
  // threads creating the same family, so the insert is allowed to lose.
  static FuncFamily2::Id make_func_family(
    LocalWalkIndex& index,
    SString name,
    Data::MethInfo info
  ) {
    assertx(
      info.regularMeths.size() +
      info.nonRegularPrivateMeths.size() +
      info.nonRegularMeths.size() > 1
    );

    // Before doing the expensive sorting and hashing, see if this
    // FuncFamily already exists. If so, just return the id.
    {
      auto const it = index.funcFamilyCache.find(
        MethInfoTupleProxy{
          &info.regularMeths,
          &info.nonRegularPrivateMeths,
          &info.nonRegularMeths
        }
      );
      if (it != index.funcFamilyCache.end()) return it->second;
    }

    // TODO: The sort and SHA1 below compute FuncFamily2::Id, a content
    // address that lets separate extern-worker jobs agree on a family's
    // identity without communicating. Once every step that consumes func
    // families runs locally, a family could be identified by something much
    // cheaper, and both steps dropped.

    // First sort the methods so they're in deterministic order.
    std::vector<MethRef> regular{
      begin(info.regularMeths), end(info.regularMeths)
    };
    std::vector<MethRef> nonRegularPrivate{
      begin(info.nonRegularPrivateMeths), end(info.nonRegularPrivateMeths)
    };
    std::vector<MethRef> nonRegular{
      begin(info.nonRegularMeths), end(info.nonRegularMeths)
    };
    std::sort(begin(regular), end(regular));
    std::sort(begin(nonRegularPrivate), end(nonRegularPrivate));
    std::sort(begin(nonRegular), end(nonRegular));

    // Create the id by hashing the methods:
    SHA1Hasher hasher;
    {
      auto const size1 = regular.size();
      auto const size2 = nonRegularPrivate.size();
      auto const size3 = nonRegular.size();
      hasher.update((const char*)&size1, sizeof(size1));
      hasher.update((const char*)&size2, sizeof(size2));
      hasher.update((const char*)&size3, sizeof(size3));
    }
    for (auto const& m : regular) {
      hasher.update(m.cls->data(), m.cls->size());
      hasher.update((const char*)&m.idx, sizeof(m.idx));
    }
    for (auto const& m : nonRegularPrivate) {
      hasher.update(m.cls->data(), m.cls->size());
      hasher.update((const char*)&m.idx, sizeof(m.idx));
    }
    for (auto const& m : nonRegular) {
      hasher.update(m.cls->data(), m.cls->size());
      hasher.update((const char*)&m.idx, sizeof(m.idx));
    }
    auto const id = hasher.finish();

    // The cache lookup above can miss while another thread is partway
    // through creating the same family, so only build one if the id
    // really is absent.
    if (index.funcFamilies.find(id) == index.funcFamilies.end()) {
      regular.shrink_to_fit();
      nonRegularPrivate.shrink_to_fit();
      nonRegular.shrink_to_fit();

      auto ff = std::make_unique<FuncFamily2>();
      ff->m_id = id;
      ff->m_name = name;
      ff->m_regular = std::move(regular);
      ff->m_nonRegularPrivate = std::move(nonRegularPrivate);
      ff->m_nonRegular = std::move(nonRegular);
      ff->m_allStatic = std::move(info.allStatic);
      ff->m_regularStatic = std::move(info.regularStatic);

      // May lose to a thread that computed the same id first; insert()
      // does not overwrite, so ours is discarded. Winner always populates the
      // cache.
      if (index.funcFamilies.insert(id, std::move(ff)).second) {
        index.funcFamilyCache.emplace(
          MethInfoTuple{
            std::move(info.regularMeths),
            std::move(info.nonRegularPrivateMeths),
            std::move(info.nonRegularMeths)
          },
          id
        );
      }
    }

    return id;
  }


  // Turn a FuncFamily::StaticInfo into an equivalent
  // FuncFamilyEntry::MethMetadata. The StaticInfo must be valid for a
  // single method.
  static FuncFamilyEntry::MethMetadata single_meth_meta_from_static_info(
    const FuncFamily2::StaticInfo& info
  ) {
    assertx(info.m_numInOut);
    assertx(info.m_requiredCoeffects);
    assertx(info.m_coeffectRules);
    assertx(info.m_minNonVariadicParams == info.m_maxNonVariadicParams);
    assertx(info.m_isReadonlyReturn != TriBool::Maybe);
    assertx(info.m_isReadonlyThis != TriBool::Maybe);
    assertx(info.m_supportsAER != TriBool::Maybe);

    FuncFamilyEntry::MethMetadata meta;
    meta.m_prepKinds = info.m_paramPreps;
    meta.m_coeffectRules = *info.m_coeffectRules;
    meta.m_numInOut = *info.m_numInOut;
    meta.m_requiredCoeffects = *info.m_requiredCoeffects;
    meta.m_nonVariadicParams = info.m_minNonVariadicParams;
    meta.m_isReadonlyReturn = info.m_isReadonlyReturn == TriBool::Yes;
    meta.m_isReadonlyThis = info.m_isReadonlyThis == TriBool::Yes;
    meta.m_supportsAER = info.m_supportsAER == TriBool::Yes;
    meta.m_isReified = info.m_maybeReified;
    meta.m_caresAboutDyncalls = info.m_maybeCaresAboutDynCalls;
    meta.m_builtin = info.m_maybeBuiltin;
    meta.m_hasNamedParams = info.m_mayHaveNamedParams;
    return meta;
  }

  // Translate a MethInfo into the appropriate FuncFamilyEntry
  template <typename Index>
  static FuncFamilyEntry make_method_family_entry(
    Index& index,
    SString name,
    Data::MethInfo info
  ) {
    FuncFamilyEntry entry;
    entry.m_allIncomplete = !info.complete;
    entry.m_regularIncomplete = !info.regularComplete;
    entry.m_privateAncestor = info.privateAncestor;

    if (info.regularMeths.size() + info.nonRegularPrivateMeths.size() > 1) {
      // There's either multiple regularMeths, multiple
      // nonRegularPrivateMeths, or one of each (remember they are
      // disjoint). In either case, there's more than one method, so
      // we need a func family.
      assertx(info.allStatic);
      assertx(info.regularStatic);
      auto const ff = make_func_family(index, name, std::move(info));
      entry.m_meths = FuncFamilyEntry::BothFF{ff};
    } else if (!info.regularMeths.empty() ||
               !info.nonRegularPrivateMeths.empty()) {
      // We know their sum isn't greater than one, so only one of them
      // can be non-empty (and the one that is has only a single
      // method).
      assertx(info.allStatic);
      assertx(info.regularStatic);
      auto const r = !info.regularMeths.empty()
        ? *begin(info.regularMeths)
        : *begin(info.nonRegularPrivateMeths);
      if (info.nonRegularMeths.empty()) {
        // There's only one method and it covers both variants.
        entry.m_meths = FuncFamilyEntry::BothSingle{
          r,
          single_meth_meta_from_static_info(*info.allStatic),
          info.regularMeths.empty()
        };
      } else {
        // nonRegularMeths is non-empty. Since the MethRefSets are
        // disjoint, overall there's more than one method so need a
        // func family.
        auto const nonRegularPrivate = info.regularMeths.empty();
        auto const ff = make_func_family(index, name, std::move(info));
        entry.m_meths = FuncFamilyEntry::FFAndSingle{ff, r, nonRegularPrivate};
      }
    } else if (info.nonRegularMeths.size() > 1) {
      // Both regularMeths and nonRegularPrivateMeths is empty. If
      // there's multiple nonRegularMeths, we need a func family for
      // the non-regular variant, but the regular variant is empty.
      assertx(info.allStatic);
      assertx(!info.regularStatic);
      auto const ff = make_func_family(index, name, std::move(info));
      entry.m_meths = FuncFamilyEntry::FFAndNone{ff};
    } else if (!info.nonRegularMeths.empty()) {
      // There's exactly one nonRegularMeths method (and nothing for
      // the regular variant).
      assertx(info.allStatic);
      assertx(!info.regularStatic);
      entry.m_meths = FuncFamilyEntry::SingleAndNone{
        *begin(info.nonRegularMeths),
        single_meth_meta_from_static_info(*info.allStatic)
      };
    } else {
      // No methods at all
      assertx(!info.complete);
      assertx(!info.allStatic);
      assertx(!info.regularStatic);
      entry.m_meths = FuncFamilyEntry::None{};
    }

    return entry;
  }

  // Apply a class's aggregated Data to its ClassInfo and php::Class.
  template <typename Index, typename CInfo>
  static void publish(Index& index,
                      CInfo* cinfo,
                      php::Class& cls,
                      Data data,
                      SStringToOneT<FuncFamilyEntry>& methodFamilies) {
    // The remote job always works on ClassInfo2; the in-process walk takes
    // ClassInfo.
    static_assert(std::is_same_v<Index, LocalWalkIndex> ||
                  std::is_same_v<CInfo, ClassInfo2>);
    // These are just copied directly from Data.
    cinfo->subHasConstProp = data.hasConstProp;
    if constexpr (!std::is_same_v<Index, LocalWalkIndex>) {
      cinfo->subHasReifiedGeneric = data.hasReifiedGeneric;
    }
    // This class is mocked if its on the mocked classes list.
    cinfo->isMocked = (bool)data.mockedClasses.contains(cinfo_name(*cinfo));
    cinfo->isSubMocked = data.isSubMocked || cinfo->isMocked;
    attribute_setter(cls.attrs, !cinfo->isSubMocked, AttrNoMock);

    // We can use whether we saw regular/non-regular subclasses to
    // infer if this class is overridden.
    if (cinfo->classGraph.mightHaveRegularSubclass()) {
      attribute_setter(cls.attrs, false, AttrNoOverrideRegular);
      attribute_setter(cls.attrs, false, AttrNoOverride);
    } else if (cinfo->classGraph.mightHaveNonRegularSubclass()) {
      attribute_setter(cls.attrs, true, AttrNoOverrideRegular);
      attribute_setter(cls.attrs, false, AttrNoOverride);
    } else {
      attribute_setter(cls.attrs, true, AttrNoOverrideRegular);
      attribute_setter(cls.attrs, true, AttrNoOverride);
    }

    // Remote still carries these on ClassInfo2; check that computing them
    // from the class agrees.
    if constexpr (!std::is_same_v<Index, LocalWalkIndex>) {
      assertx(initial_no_reified_init(cls) == cinfo->initialNoReifiedInit);
      assertx(is_regular_class(cls) == cinfo->isRegularClass);
      assertx(is_mock_class(&cls) == cinfo->isMockClass);
      assertx((cls.parentName != nullptr) == (cinfo->parent != nullptr));
    }

    assertx(
      IMPLIES(
        cinfo_initial_no_reified_init(*cinfo, cls),
        cls.attrs & AttrNoReifiedInit
      )
    );

    attribute_setter(
      cls.attrs,
      [&] {
        if (cinfo_initial_no_reified_init(*cinfo, cls)) return true;
        if (cinfo_has_parent(*cinfo, cls)) return false;
        if (cls.attrs & AttrInterface) return true;
        return !data.hasReifiedGeneric;
      }(),
      AttrNoReifiedInit
    );

    if constexpr (!std::is_same_v<Index, LocalWalkIndex>) {
      for (auto const& [n, decls] : data.propDeclInfo) {
        auto& info = cinfo->propDeclInfo[n];
        assertx(info.subDecls.empty());
        // If there's no higher declaration, keep the entry (which we
        // might have just created), but don't track subclasses any
        // longer.
        if (!info.decl) continue;
        info.subDecls = decls;
        info.subDecls.erase(info.decl);
      }
    }

    if constexpr (!std::is_same_v<Index, LocalWalkIndex>) {
      // Only AnalysisIndex reads cnsSubInfo, and in-process BuildSubclassLists
      // never builds one, so only aggregate this information for the remote
      // job.
      cinfo->cnsSubInfo = std::move(data.cnsSubInfo);
    }

    for (auto& [name, mte] : cinfo->methods) {
      if (is_special_method_name(name)) continue;

      // Since this is the first time we're processing this class,
      // all of the methods should be marked as AttrNoOverride.
      assertx(mte.attrs & AttrNoOverride);
      assertx(mte.noOverrideRegular());

      auto& info = [&, name=name] () -> Data::MethInfo& {
        auto it = data.methods.find(name);
        always_assert(it != end(data.methods));
        return it->second;
      }();

      auto const meth = mte.meth();

      // Is this method overridden?
      auto const noOverride = [&] {
        // An incomplete method family is always overridden because
        // the call could fail.
        if (!info.complete) return false;
        // If more than one method then no.
        if (info.regularMeths.size() +
            info.nonRegularPrivateMeths.size() +
            info.nonRegularMeths.size() > 1) {
          return false;
        }
        // NB: All of the below checks all return true. The
        // different conditions are just for checking the right
        // invariants.
        if (info.regularMeths.empty()) {
          // The (single) method isn't on a regular class. This
          // class shouldn't have any regular classes (the set is
          // complete so if we did, the method would have been on
          // it). The (single) method must be on nonRegularMeths or
          // nonRegularPrivateMeths.
          assertx(!cinfo_is_regular_class(*cinfo, cls));
          if (info.nonRegularPrivateMeths.empty()) {
            assertx(info.nonRegularMeths.contains(meth));
            return true;
          }
          assertx(info.nonRegularMeths.empty());
          assertx(info.nonRegularPrivateMeths.contains(meth));
          return true;
        }
        assertx(info.nonRegularPrivateMeths.empty());
        assertx(info.nonRegularMeths.empty());
        assertx(info.regularMeths.contains(meth));
        return true;
      };

      // Is this method overridden in a regular class? (weaker
      // condition)
      auto const noOverrideRegular = [&] {
        // An incomplete method family is always overridden because
        // the call could fail.
        if (!info.regularComplete) return false;
        // If more than one method then no. For the purposes of this
        // check, non-regular but private methods are included.
        if (info.regularMeths.size() +
            info.nonRegularPrivateMeths.size() > 1) {
          return false;
        }
        if (info.regularMeths.empty()) {
          // The method isn't on a regular class. Like in
          // noOverride(), the class shouldn't have any regular
          // classes. If nonRegularPrivateMethos is empty, this
          // means any possible override is non-regular, so we're
          // good.
          assertx(!cinfo_is_regular_class(*cinfo, cls));
          if (info.nonRegularPrivateMeths.empty()) return true;
          return (bool)info.nonRegularPrivateMeths.contains(meth);
        }
        if (cinfo_is_regular_class(*cinfo, cls)) {
          // If this class is regular, the method on this class
          // should be marked as regular.
          assertx(info.regularMeths.contains(meth));
          return true;
        }
        // We know regularMeths is non-empty, and the size is at
        // most one. If this method is the (only) one in
        // regularMeths, it's not overridden by anything.
        return (bool)info.regularMeths.contains(meth);
      };

      if (!noOverrideRegular()) {
        mte.clearNoOverrideRegular();
        attribute_setter(mte.attrs, false, AttrNoOverride);
      } else if (!noOverride()) {
        attribute_setter(mte.attrs, false, AttrNoOverride);
      }

      // Keep func attrs in sync
      if (meth.cls->tsame(cinfo_name(*cinfo))) {
        assertx(meth.idx < cls.methods.size());
        auto& m = cls.methods[meth.idx];
        attribute_setter(
          m->attrs,
          (bool)(mte.attrs & AttrNoOverride),
          AttrNoOverride
        );
      }

      auto& entry = methodFamilies.at(name);
      assertx(
        std::get_if<FuncFamilyEntry::BothSingle>(&entry.m_meths) ||
        std::get_if<FuncFamilyEntry::SingleAndNone>(&entry.m_meths)
      );

      if constexpr (debug) {
        if (mte.attrs & AttrNoOverride) {
          always_assert(info.complete);
          always_assert(info.regularComplete);

          if (cinfo_is_regular_class(*cinfo, cls) ||
              cinfo->classGraph.mightHaveRegularSubclass()) {
            always_assert(info.regularMeths.size() == 1);
            always_assert(info.regularMeths.contains(meth));
            always_assert(info.nonRegularPrivateMeths.empty());
            always_assert(info.nonRegularMeths.empty());
          } else {
            // If this class isn't regular, it could still have a
            // regular method which it inherited from a (regular)
            // parent. There should only be one method across all the
            // sets though.
            always_assert(
              info.regularMeths.size() +
              info.nonRegularPrivateMeths.size() +
              info.nonRegularMeths.size() == 1
            );
            always_assert(
              info.regularMeths.contains(meth) ||
              info.nonRegularPrivateMeths.contains(meth) ||
              info.nonRegularMeths.contains(meth)
            );
          }

          if (mte.hasPrivateAncestor() &&
              (cinfo_is_regular_class(*cinfo, cls) ||
               cinfo->classGraph.mightHaveRegularSubclass())) {
            always_assert(info.privateAncestor);
          } else {
            always_assert(!info.privateAncestor);
          }
        } else {
          always_assert(!(cls.attrs & AttrNoOverride));
        }
      }

      // NB: Even if the method is AttrNoOverride, we might need to
      // change the FuncFamilyEntry. This class could be non-regular
      // and a child class could be regular. Even if the child class
      // doesn't override the method, it changes it from non-regular
      // to regular.
      entry = make_method_family_entry(index, name, std::move(info));

      if (mte.attrs & AttrNoOverride) {
        // However, even if the entry changes with AttrNoOverride,
        // it can only be these two cases.
        always_assert(
          std::get_if<FuncFamilyEntry::BothSingle>(&entry.m_meths) ||
          std::get_if<FuncFamilyEntry::SingleAndNone>(&entry.m_meths)
        );
      }
    }

    /*
     * Interfaces can cause monotonicity violations. Suppose we have two
     * interfaces: I2 and I2. I1 declares a method named Foo. Every
     * class which implements I2 also implements I1 (therefore I2
     * implies I1). During analysis, a type is initially Obj<=I1 and we
     * resolve a call to Foo using I1's func families. After further
     * optimization, we narrow the type to Obj<=I2. Now when we go to
     * resolve a call to Foo using I2's func families, we find
     * nothing. Foo is declared in I1, not in I2, and interface methods
     * are not inherited. We use the fall back name-only tables, which
     * might give us a worse type than before. This is a monotonicity
     * violation because refining the object type gave us worse
     * analysis.
     *
     * To avoid this, we expand an interface's (and abstract class'
     * which has similar issues) func families to include all methods
     * defined by *all* of it's (regular) implementations. So, in the
     * example above, we'd expand I2's func families to include Foo,
     * since all of I2's implements should define a Foo method (since
     * they also all implement I1).
     *
     * Any MethInfos which are part of the abstract class/interface
     * method table has already been processed above. Any ones which
     * haven't are candidates for the above expansion and must also
     * be placed in the method families table. Note: we do not just
     * restrict this to just abstract classes or interfaces. This
     * class may be a child of an abstract class or interfaces and
     * we need to propagate these "expanded" methods so they're
     * available in the dependency when we actually process the
     * abstract class/interface in a later round.
     */
    for (auto& [name, info] : data.methods) {
      if (cinfo->methods.contains(name)) continue;
      assertx(!is_special_method_name(name));
      auto entry = make_method_family_entry(index, name, std::move(info));
      always_assert(
        methodFamilies.emplace(name, std::move(entry)).second
      );
    }

    for (auto& prop : cls.properties) {
      if (bool(prop.attrs & AttrNoImplicitNullable) &&
          !(prop.attrs & (AttrStatic | AttrPrivate))) {
        attribute_setter(
          prop.attrs,
          !data.propsWithImplicitNullable.contains(prop.name),
          AttrNoImplicitNullable
        );
      }

      if (!(prop.attrs & AttrSystemInitialValue)) continue;
      if (prop.val.m_type == KindOfUninit) {
        assertx(prop.attrs & AttrLateInit);
        continue;
      }

      prop.val = [&] {
        if (!(prop.attrs & AttrNoImplicitNullable)) {
          return make_tv<KindOfNull>();
        }
        // Give the 86reified_prop a special default value to
        // avoid pessimizing the inferred type (we want it to
        // always be a vec of a specific size).
        if (prop.name == s_86reified_prop.get()) {
          return get_default_value_of_reified_list(cls.userAttributes);
        }
        auto dv = prop.typeConstraints.defaultValue();
        return dv ? dv.value() : make_tv<KindOfNull>();
      }();
    }
  }

  // Calculate the data for each root (those which will we'll provide
  // outputs for) and update the ClassInfo or Split as appropriate.
  static void process_roots(
    LocalIndex& index,
    const std::vector<std::unique_ptr<ClassInfo2>>& roots,
    const std::vector<std::unique_ptr<Split>>& splits
  ) {
    for (auto const& cinfo : roots) {
      assertx(index.top.contains(cinfo->name));
      // Process the children of this class and build a unified Data
      // for it.
      auto data = aggregate_data(index, cinfo->name);
      auto& cls = index.cls(cinfo->name);
      publish(index, cinfo.get(), cls, std::move(data), cinfo->methodFamilies);
    }

    // Splits just store the data directly. Since this split hasn't
    // been processed yet (and no other job should process it), all of
    // the fields should be their default settings.
    for (auto& split : splits) {
      assertx(index.top.contains(split->name));
      split->data = aggregate_data(index, split->name);
      // This split inherits all of the splits of their children.
      for (auto const child : split->children) {
        if (auto const c = folly::get_default(index.classInfos, child)) {
          split->classGraphs.emplace_back(c->classGraph);
          continue;
        }
        auto const s = folly::get_default(index.splits, child);
        always_assert(s);
        split->classGraphs.insert(
          end(split->classGraphs),
          begin(s->classGraphs),
          end(s->classGraphs)
        );
      }
      std::sort(begin(split->classGraphs), end(split->classGraphs));
      split->classGraphs.erase(
        std::unique(begin(split->classGraphs), end(split->classGraphs)),
        end(split->classGraphs)
      );
      split->children.clear();
    }
  }
};

Job<BuildSubclassListJob> s_buildSubclassJob;

struct SubclassWork {
  TSStringToOneT<std::unique_ptr<BuildSubclassListJob::Split>> allSplits;
  struct Bucket {
    std::vector<SString> classes;
    std::vector<SString> deps;
    std::vector<SString> splits;
    std::vector<SString> splitDeps;
    std::vector<SString> leafs;
    std::vector<BuildSubclassListJob::EdgeToSplit> edges;
    size_t cost{0};
  };
  std::vector<std::vector<Bucket>> buckets;
};

/*
 * Algorithm for assigning work for building subclass lists:
 *
 * - Keep track of which classes have been processed and which ones
 *   have not yet been.
 *
 * - Keep looping until all classes have been processed. Each round of
 *   the algorithm becomes a round of output.
 *
 * - Iterate over all classes which haven't been
 *   processed. Distinguish classes which are eligible for processing
 *   or not. A class is eligible for processing if its transitive
 *   dependencies are below the maximum size.
 *
 * - Non-eligible classes are ignored and will be processed again next
 *   round. However, if the class has more eligible direct children
 *   than the bucket size, the class' children will be turned into
 *   split nodes.
 *
 * - Create split nodes. For each class (who we're splitting), use the
 *   typical consistent hashing algorithm to assign each child to a
 *   split node. Change the class' child list to contain the split
 *   nodes instead of the children (this should shrink it
 *   considerably). Each new split becomes a root.
 *
 * - Assign each eligible class to a bucket. Use
 *   assign_hierachial_work to map each eligible class to a bucket.
 *
 * - Update the processed set. Any class which hasn't been processed
 *   that round should have their dependency set shrunken. Processing
 *   a class makes its dependency set be empty. So if a class wasn't
 *   eligible, it should have a dependency which was. Therefore the
 *   class' transitive dependencies should shrink. It should continue
 *   to shrink until its eventually becomes eligible. The same happens
 *   if the class' children are turned into split nodes. Each N
 *   children is replaced with a single split (with no other
 *   dependencies), so the class' dependencies should shrink. Thus,
 *   the algorithm eventually terminates.
*/

// Dependency information for a class or split node.
struct DepData {
  // Transitive dependencies (children) for this class.
  TSStringSet deps;
  // Any split nodes which are dependencies of this class.
  TSStringSet edges;
  // The number of direct children of this class which will be
  // processed this round.
  size_t processChildren{0};
};


// Given a set of roots, greedily add roots and their children to buckets
// via DFS traversal.
template <typename GetDeps>
std::vector<HierarchicalWorkBucket>
dfs_bucketize(SubclassMetadata& subclassMeta,
              std::vector<SString> roots,
              const TSStringToOneT<std::vector<SString>>& splitImmDeps,
              size_t kMaxBucketSize,
              size_t maxClassIdx,
              bool alwaysCreateNew,
              const TSStringSet& leafs,
              const TSStringSet& processed, // already processed
              const GetDeps& getDeps) {
  TSStringSet visited;
  std::vector<std::vector<SString>> rootsToProcess;
  rootsToProcess.emplace_back();
  std::vector<size_t> rootsCost;

  auto const depsSize = [&] (SString cls) {
    return getDeps(cls, getDeps).deps.size();
  };

  size_t cost = 0;

  auto const finishBucket = [&]() {
    if (!cost) return;
    rootsToProcess.emplace_back();
    rootsCost.emplace_back(cost);
    cost = 0;
  };

  auto const addRoot = [&](SString c) {
    rootsToProcess.back().emplace_back(c);
    cost += depsSize(c);
  };

  auto const processSubgraph = [&](SString cls) {
    assertx(!processed.contains(cls));

    addRoot(cls);
    for (auto const& child : getDeps(cls, getDeps).deps) {
      if (processed.contains(child)) continue;
      if (visited.contains(child)) continue;
      visited.insert(child);
      // Leaves use special leaf-promotion logic in assign_hierarchial_work
      if (leafs.contains(child)) continue;
      addRoot(child);
    }
    if (cost < kMaxBucketSize) return;
    finishBucket();
  };

  // Visit immediate children. Recurse until you find a node that has small
  // enough transitive deps.
  auto const visitSubgraph = [&](SString root, auto const& self) {
    if (processed.contains(root) || visited.contains(root)) return false;
    if (!depsSize(root)) return false;
    auto progress = false;
    visited.insert(root);

    assertx(IMPLIES(splitImmDeps.contains(root),
                    depsSize(root) <= kMaxBucketSize));
    if (depsSize(root) <= kMaxBucketSize) {
      processSubgraph(root);
      progress = true;
    } else {
      auto const immChildren = [&] {
        auto const it = subclassMeta.meta.find(root);
        assertx(it != end(subclassMeta.meta));
        return it->second.children;
      }();
      for (auto const& child : immChildren) progress |= self(child, self);
    }
    return progress;
  };

  // Sort the roots to keep it deterministic
  std::sort(
    begin(roots), end(roots),
    [&] (SString a, SString b) {
      auto const s1 = getDeps(a, getDeps).deps.size();
      auto const s2 = getDeps(b, getDeps).deps.size();
      if (s1 != s2) return s1 > s2;
      return string_data_lt_type{}(a, b);
    }
  );

  auto progress = false;
  for (auto const r : roots) {
    assertx(depsSize(r)); // Should never be processing one leaf
    progress |= visitSubgraph(r, visitSubgraph);
  }
  assertx(progress);
  finishBucket();

  if (rootsToProcess.back().empty()) rootsToProcess.pop_back();

  auto const buckets = parallel::gen(
    rootsToProcess.size(),
    [&] (size_t bucketIdx) {
      auto numBuckets =
        (rootsCost[bucketIdx] + (kMaxBucketSize/2)) / kMaxBucketSize;
      if (!numBuckets) numBuckets = 1;
      return consistently_bucketize_by_num_buckets(rootsToProcess[bucketIdx],
        alwaysCreateNew ? rootsToProcess[bucketIdx].size() : numBuckets);
    }
  );

  std::vector<std::vector<SString>> flattened;
  for (auto const& b : buckets) {
    flattened.insert(flattened.end(), b.begin(), b.end());
  }

  auto const work = build_hierarchical_work(
    flattened,
    maxClassIdx,
    [&] (SString c, TSStringSet& out) {
      auto const& deps = getDeps(c, getDeps).deps;
      out.insert(begin(deps), end(deps));
    },
    [] (SString) { return true; },
    [&] (const TSStringSet&, size_t, SString c) -> Optional<size_t> {
      if (!leafs.contains(c)) return std::nullopt;
      return subclassMeta.meta.at(c).idx;
    }
  );
  return work;
}

// For each round:
// While toProcess is not empty:
// 1. Find transitive dep counts
// 2. For each class, calculate splits, find roots, find rootLeafs
// 3. For rootLeafs, consistently hash to make buckets
// 4. For roots, assign subgraphs to buckets via greedy DFS. If buckets get too big,
//    split them via consistent hashing.
SubclassWork build_subclass_lists_assign(SubclassMetadata subclassMeta) {
  trace_time trace{"build subclass lists assign"};
  trace.ignore_client_stats();

  constexpr size_t kBucketSize = 2000;
  constexpr size_t kMaxBucketSize = 25000;

  SubclassWork out;

  auto const maxClassIdx = subclassMeta.all.size();

  // A processed class/split is considered processed once it's
  // assigned to a bucket in a round. Once considered processed, it
  // will have no dependencies.
  TSStringSet processed;

  TSStringToOneT<std::unique_ptr<DepData>> splitDeps;
  TSStringToOneT<std::unique_ptr<BuildSubclassListJob::Split>> splitPtrs;
  TSStringSet leafs;
  TSStringToOneT<std::vector<SString>> splitImmDeps;

  // Keep creating rounds until all of the classes are assigned to a
  // bucket in a round.
  auto toProcess = std::move(subclassMeta.all);
  TSStringSet tp;
  if constexpr (debug) tp.insert(toProcess.begin(), toProcess.end());

  for (size_t round = 0; !toProcess.empty(); ++round) {
    // If we have this many rounds, something has gone wrong, because
    // it should require an astronomical amount of classes.
    always_assert_flog(
      round < 10,
      "Worklist still has {} items after {} rounds. "
      "This almost certainly means it's stuck in an infinite loop",
      toProcess.size(),
      round
    );

    // The dependency information for every class, for just this
    // round. The information is calculated lazily and recursively by
    // findDeps.
    std::vector<LockFreeLazy<DepData>> deps{maxClassIdx};

    auto const findDeps = [&] (SString cls,
                               auto const& self) -> const DepData& {
      // If it's processed, there's implicitly no dependencies
      static DepData empty;
      if (processed.contains(cls)) return empty;

      // Look up the metadata for this class. If we don't find any,
      // assume that it's for a split.
      auto const it = subclassMeta.meta.find(cls);
      if (it == end(subclassMeta.meta)) {
        auto const it2 = splitDeps.find(cls);
        always_assert(it2 != end(splitDeps));
        return *it2->second;
      }
      auto const& meta = it->second;
      auto const idx = meta.idx;
      assertx(idx < deps.size());

      // Now that we have the index into the dependency vector, look
      // it up, calculating it if it hasn't been already.
      return deps[idx].get(
        [&] {
          DepData out;
          for (auto const c : meta.children) {
            // At a minimum, we need the immediate deps in order to
            // construct the subclass lists for the parent.
            out.deps.emplace(c);
            if (splitDeps.contains(c)) out.edges.emplace(c);
            auto const& childDeps = self(c, self);
            if (childDeps.deps.size() <= kMaxBucketSize) ++out.processChildren;
            out.deps.insert(begin(childDeps.deps), end(childDeps.deps));
          }
          return out;
        }
      );
    };

    auto const depsSize = [&] (SString cls) {
      return findDeps(cls, findDeps).deps.size();
    };
    // If this class' children needs to be split into split nodes this
    // round. This happens if the number of direct children of this
    // class which are eligible for processing exceeds the bucket
    // size.
    auto const willSplitChildren = [&] (SString cls) {
      return findDeps(cls, findDeps).processChildren > kBucketSize;
    };
    // If this class will be processed this round. A class will be
    // processed if it's dependencies are less than the maximum bucket
    // size.
    auto const willProcess = [&] (SString cls) {
      // NB: Not <=. When calculating splits, a class is included
      // among it's own dependencies so we need to leave space for one
      // more.
      return depsSize(cls) < kMaxBucketSize;
    };

    // Process every remaining class in parallel and assign an action
    // to each:

    // This class will be processed this round and is a root.
    struct Root { SString cls; };
    struct RootLeaf { SString cls; };
    struct Child { SString cls; };
    // This class' children should be split. The class' child list
    // will be replaced with the new child list and splits created.
    struct Split {
      SString cls;
      std::vector<SString> children;
      struct Data {
        SString name;
        std::unique_ptr<DepData> deps;
        std::unique_ptr<BuildSubclassListJob::Split> ptr;
        std::vector<SString> children;
      };
      std::vector<Data> splits;
    };
    using Action = std::variant<Root, Split, Child, RootLeaf>;

    auto const actions = parallel::map(
      toProcess,
      [&] (SString cls) {
        auto const& meta = subclassMeta.meta.at(cls);

        if (!willSplitChildren(cls)) {
          if (!meta.parents.empty()) return Action{ Child{cls} };
          if (meta.children.empty()) return Action{ RootLeaf{cls} };
          return Action{ Root{cls} };
        }

        // Otherwise we're going to split some/all of this class'
        // children. Once we process those in this round, this class'
        // dependencies should be smaller and be able to be processed.
        Split split;
        split.cls = cls;
        split.splits = [&] {
          // Group all of the eligible children into buckets, and
          // split the buckets to ensure they remain below the maximum
          // size.
          auto const buckets = split_buckets(
            [&] {
              auto const numChildren = findDeps(cls, findDeps).processChildren;
              auto const numBuckets =
                (numChildren + kMaxBucketSize - 1) / kMaxBucketSize;
              assertx(numBuckets > 0);

              std::vector<std::vector<SString>> buckets;
              buckets.resize(numBuckets);
              for (auto const child : meta.children) {
                if (!willProcess(child)) continue;
                auto const idx =
                  consistent_hash(child->hashStatic(), numBuckets);
                assertx(idx < numBuckets);
                buckets[idx].emplace_back(child);
              }

              buckets.erase(
                std::remove_if(
                  begin(buckets),
                  end(buckets),
                  [] (const std::vector<SString>& b) { return b.empty(); }
                ),
                end(buckets)
              );

              assertx(!buckets.empty());
              return buckets;
            }(),
            kMaxBucketSize,
            [&] (SString child, TSStringSet& deps) {
              auto const& d = findDeps(child, findDeps).deps;
              deps.insert(begin(d), end(d));
            }
          );
          // Each bucket corresponds to a new split node, which will
          // contain the results for the children in that bucket.
          auto const numSplits = buckets.size();

          // Actually make the splits and fill their children list.
          std::vector<Split::Data> splits;
          splits.reserve(numSplits);
          for (size_t i = 0; i < numSplits; ++i) {
            // The names of a split node are arbitrary, but must be
            // unique and not collide with any actual classes.
            auto const name = makeStaticString(
              fmt::format("{}_{}_split;{}", round, i, cls->data())
            );

            auto deps = std::make_unique<DepData>();
            auto split =
              std::make_unique<BuildSubclassListJob::Split>(name, cls);
            std::vector<SString> children;

            for (auto const child : buckets[i]) {
              split->children.emplace_back(child);
              children.emplace_back(child);
              auto const& childDeps = findDeps(child, findDeps).deps;
              deps->deps.insert(begin(childDeps), end(childDeps));
              deps->deps.emplace(child);
            }
            assertx(deps->deps.size() <= kMaxBucketSize);

            std::sort(
              begin(split->children),
              end(split->children),
              string_data_lt_type{}
            );

            splits.emplace_back(
              Split::Data{
                name,
                std::move(deps),
                std::move(split),
                std::move(children)
              }
            );
          }
          return splits;
        }();

        // Create the new children list for this class. The new
        // children list are any children which won't be processed,
        // and the new splits.
        for (auto const child : meta.children) {
          if (willProcess(child)) continue;
          split.children.emplace_back(child);
        }
        for (auto const& [name, _, _2, _3] : split.splits) {
          split.children.emplace_back(name);
        }

        return Action{ std::move(split) };
      }
    );

    assertx(actions.size() == toProcess.size());
    std::vector<SString> roots;
    roots.reserve(actions.size());
    std::vector<SString> rootLeafs;

    for (auto const& action : actions) {
      match(
        action,
        [&] (Root r) {
          assertx(!subclassMeta.meta.at(r.cls).children.empty());
          roots.emplace_back(r.cls);
        },
        [&] (RootLeaf r) {
          assertx(subclassMeta.meta.at(r.cls).children.empty());
          rootLeafs.emplace_back(r.cls);
          leafs.emplace(r.cls);
        },
        [&] (Child n) {
          auto const& meta = subclassMeta.meta.at(n.cls);
          if (meta.children.empty()) leafs.emplace(n.cls);
        },
        [&] (const Split& s) {
          auto& meta = subclassMeta.meta.at(s.cls);
          meta.children = s.children;
          if (meta.parents.empty()) {
            roots.emplace_back(s.cls);
          }
          auto& splits = const_cast<std::vector<Split::Data>&>(s.splits);
          for (auto& [name, deps, ptr, children] : splits) {
            splitImmDeps.emplace(name, children);
            roots.emplace_back(name);
            splitDeps.emplace(name, std::move(deps));
            splitPtrs.emplace(name, std::move(ptr));
          }
        }
      );
    }

    auto work = dfs_bucketize(
      subclassMeta,
      std::move(roots),
      splitImmDeps,
      kMaxBucketSize,
      maxClassIdx,
      round > 0,
      leafs,
      processed,
      findDeps
    );

    // Bucketize root leafs.
    // These are cheaper since we will only be calculating
    // name-only func family entries.
    for (auto& b : consistently_bucketize(rootLeafs, kMaxBucketSize)) {
      work.emplace_back(HierarchicalWorkBucket{ std::move(b) });
    }

    std::vector<SString> markProcessed;
    markProcessed.reserve(actions.size());

    // The output of assign_hierarchical_work is just buckets with the
    // names. We need to map those to classes or edge nodes and put
    // them in the correct data structure in the output. If there's a
    // class dependency on a split node, we also need to record an
    // edge between them.
    auto const add = [&] (SString cls, auto& clsList,
                          auto& splitList, auto& edgeList) {
      auto const it = splitPtrs.find(cls);
      if (it == end(splitPtrs)) {
        clsList.emplace_back(cls);
        for (auto const s : findDeps(cls, findDeps).edges) {
          edgeList.emplace_back(BuildSubclassListJob::EdgeToSplit{cls, s});
        }
      } else {
        splitList.emplace_back(it->second->name);
      }
    };

    out.buckets.emplace_back();
    for (auto const& w : work) {
      assertx(w.uninstantiable.empty());
      out.buckets.back().emplace_back();
      auto& bucket = out.buckets.back().back();
      // Separate out any of the "roots" which are actually leafs.
      for (auto const cls : w.classes) {
        bucket.cost += depsSize(cls);
        markProcessed.emplace_back(cls);
        if (leafs.contains(cls)) {
          leafs.erase(cls);
          bucket.leafs.emplace_back(cls);
        } else {
          add(cls, bucket.classes, bucket.splits, bucket.edges);
        }
      }
      for (auto const cls : w.deps) {
        add(cls, bucket.deps, bucket.splitDeps, bucket.edges);
      }

      std::sort(
        begin(bucket.edges), end(bucket.edges),
        [] (const BuildSubclassListJob::EdgeToSplit& a,
            const BuildSubclassListJob::EdgeToSplit& b) {
          if (string_data_lt_type{}(a.cls, b.cls)) return true;
          if (string_data_lt_type{}(b.cls, a.cls)) return false;
          return string_data_lt_type{}(a.split, b.split);
        }
      );
      std::sort(begin(bucket.leafs), end(bucket.leafs), string_data_lt_type{});
    }

    std::sort(
      begin(out.buckets.back()), end(out.buckets.back()),
      [] (const SubclassWork::Bucket& a,
          const SubclassWork::Bucket& b) {
        return a.cost > b.cost;
      }
    );

    // Update the processed set. We have to defer that until here
    // because we'd check it when building the buckets.
    processed.insert(begin(markProcessed), end(markProcessed));

    auto const before = toProcess.size();
    toProcess.erase(
      std::remove_if(
        begin(toProcess), end(toProcess),
        [&] (SString c) { return processed.contains(c); }
      ),
      end(toProcess)
    );
    always_assert(toProcess.size() < before);
  }

  // Keep all split nodes created in the output
  for (auto& [name, p] : splitPtrs) out.allSplits.emplace(name, std::move(p));

  // Ensure we create an output for everything exactly once
  if constexpr (debug) {
    for (size_t round = 0; round < out.buckets.size(); ++round) {
      auto const& r = out.buckets[round];
      for (size_t i = 0; i < r.size(); ++i) {
        auto const& bucket = r[i];
        for (auto const c : bucket.classes) always_assert(tp.erase(c));
        for (auto const l : bucket.leafs) always_assert(tp.erase(l));
      }
    }
    assertx(tp.empty());
  }

  if (Trace::moduleEnabled(Trace::hhbbc_index, 5)) {
    for (size_t round = 0; round < out.buckets.size(); ++round) {
      auto const& r = out.buckets[round];
      for (size_t i = 0; i < r.size(); ++i) {
        auto const& bucket = r[i];
        FTRACE(5, "build subclass lists round #{} work item #{}:\n", round, i);
        FTRACE(5, "  classes ({}):\n", bucket.classes.size());
        for (auto const DEBUG_ONLY c : bucket.classes) FTRACE(6, "    {}\n", c);
        FTRACE(5, "  splits ({}):\n", bucket.splits.size());
        for (auto const DEBUG_ONLY s : bucket.splits) FTRACE(6, "    {}\n", s);
        FTRACE(5, "  deps ({}):\n", bucket.deps.size());
        for (auto const DEBUG_ONLY d : bucket.deps) FTRACE(6, "    {}\n", d);
        FTRACE(5, "  split deps ({}):\n", bucket.splitDeps.size());
        for (auto const DEBUG_ONLY s : bucket.splitDeps) {
          FTRACE(6, "    {}\n", s);
        }
        FTRACE(5, "  leafs ({}):\n", bucket.leafs.size());
        for (auto const DEBUG_ONLY c : bucket.leafs) FTRACE(6, "    {}\n", c);
        FTRACE(5, "  edges ({}):\n", bucket.edges.size());
        for (DEBUG_ONLY auto const& e : bucket.edges) {
          FTRACE(6, "    {} -> {}\n", e.cls, e.split);
        }
      }
    }
  }

  return out;
}

//////////////////////////////////////////////////////////////////////

}

//////////////////////////////////////////////////////////////////////

void build_subclass_lists(Index::IndexData& index,
                          SubclassMetadata meta,
                          InitTypesMetadata& initTypesMeta) {
  trace_time tracer{"build subclass lists", index.sample};
  tracer.ignore_client_stats();

  using namespace folly::gen;

  // Mapping of splits to their Ref. We only upload a split when we're
  // going to run a job which it is part of the output.
  TSStringToOneT<UniquePtrRef<BuildSubclassListJob::Split>> splitsToRefs;

  FSStringToOneT<hphp_fast_set<FuncFamily2::Id>> funcFamilyDeps;

  // Use the metadata to assign to rounds and buckets.
  auto work = build_subclass_lists_assign(std::move(meta));

  // We need to defer updates to data structures until after all the
  // jobs in a round have completed. Otherwise we could update a ref
  // to a class at the same time another thread is reading it.
  struct Updates {
    std::vector<
      std::tuple<SString, UniquePtrRef<ClassInfo2>, UniquePtrRef<php::Class>>
    > classes;
    std::vector<
      std::pair<SString, UniquePtrRef<BuildSubclassListJob::Split>>
    > splits;
    std::vector<
      std::pair<FuncFamily2::Id, Ref<FuncFamilyGroup>>
    > funcFamilies;
    std::vector<
      std::pair<SString, hphp_fast_set<FuncFamily2::Id>>
    > funcFamilyDeps;
    std::vector<std::pair<SString, UniquePtrRef<ClassInfo2>>> leafs;
    std::vector<std::pair<SString, FuncFamilyEntry>> nameOnly;
    std::vector<std::pair<SString, SString>> candidateRegOnlyEquivs;
    TSStringToOneT<TSStringSet> cnsBases;
  };

  auto const run = [&] (SubclassWork::Bucket bucket, size_t round)
    -> coro::Task<Updates> {
    co_await coro::co_reschedule_on_current_executor;

    if (bucket.classes.empty() &&
        bucket.splits.empty() &&
        bucket.leafs.empty()) {
      assertx(bucket.splitDeps.empty());
      co_return Updates{};
    }

    // We shouldn't get closures or Closure in any of this.
    if constexpr (debug) {
      for (auto const c : bucket.classes) {
        always_assert(!c->tsame(s_Closure.get()));
        always_assert(!is_closure_name(c));
      }
      for (auto const c : bucket.deps) {
        always_assert(!c->tsame(s_Closure.get()));
        always_assert(!is_closure_name(c));
      }
    }

    auto classes = from(bucket.classes)
      | map([&] (SString c) { return index.classInfoRefs.at(c); })
      | as<std::vector>();
    auto deps = from(bucket.deps)
      | map([&] (SString c) { return index.classInfoRefs.at(c); })
      | as<std::vector>();
    auto leafs = from(bucket.leafs)
      | map([&] (SString c) { return index.classInfoRefs.at(c); })
      | as<std::vector>();
    auto splits = from(bucket.splits)
      | map([&] (SString s) {
          std::unique_ptr<BuildSubclassListJob::Split> split =
            std::move(work.allSplits.at(s));
          assertx(split);
          return split;
        })
      | as<std::vector>();
    auto splitDeps = from(bucket.splitDeps)
      | map([&] (SString s) { return splitsToRefs.at(s); })
      | as<std::vector>();
    auto phpClasses =
      (from(bucket.classes) + from(bucket.deps) + from(bucket.leafs))
      | map([&] (SString c) { return index.classRefs.at(c); })
      | as<std::vector>();

    std::vector<Ref<FuncFamilyGroup>> funcFamilies;
    if (round > 0) {
      // Provide the func families associated with any dependency
      // classes going into this job. We only need to do this after
      // the first round because in the first round all dependencies
      // are leafs and won't have any func families.
      for (auto const c : bucket.deps) {
        if (auto const deps = folly::get_ptr(funcFamilyDeps, c)) {
          for (auto const& d : *deps) {
            funcFamilies.emplace_back(index.funcFamilyRefs.at(d));
          }
        }
      }
      // Keep the func families in deterministic order and avoid
      // duplicates.
      std::sort(begin(funcFamilies), end(funcFamilies));
      funcFamilies.erase(
        std::unique(begin(funcFamilies), end(funcFamilies)),
        end(funcFamilies)
      );
    } else {
      assertx(funcFamilyDeps.empty());
      assertx(index.funcFamilyRefs.empty());
    }

    // ClassInfos and any dependency splits should already be
    // stored. Any splits as output of the job, or edges need to be
    // uploaded, however.
    auto [splitRefs, edges, config] = co_await coro::collectAll(
      index.client->storeMulti(std::move(splits)),
      index.client->storeMulti(std::move(bucket.edges)),
      index.configRef->getCopy()
    );

    auto metadata = make_exec_metadata(
      "build subclass list",
      round,
      [&] {
        if (!bucket.classes.empty()) return bucket.classes[0];
        if (!bucket.splits.empty()) return bucket.splits[0];
        assertx(!bucket.leafs.empty());
        return bucket.leafs[0];
      }()->toCppString()
    );

    auto results = co_await
      index.client->exec(
        s_buildSubclassJob,
        std::move(config),
        singleton_vec(
          std::make_tuple(
            std::move(classes),
            std::move(deps),
            std::move(leafs),
            std::move(splitRefs),
            std::move(splitDeps),
            std::move(phpClasses),
            std::move(edges),
            std::move(funcFamilies)
          )
        ),
        std::move(metadata)
      );
    // Every job is a single work-unit, so we should only ever get one
    // result for each one.
    assertx(results.size() == 1);
    auto& [cinfoRefs, outSplitRefs, clsRefs, ffRefs, leafRefs, outMetaRef]
      = results[0];
    assertx(cinfoRefs.size() == bucket.classes.size());
    assertx(outSplitRefs.size() == bucket.splits.size());
    assertx(clsRefs.size() == bucket.classes.size());
    assertx(leafRefs.size() == bucket.leafs.size());

    auto outMeta = co_await index.client->load(std::move(outMetaRef));
    assertx(outMeta.newFuncFamilyIds.size() == ffRefs.size());
    assertx(outMeta.funcFamilyDeps.size() == cinfoRefs.size());
    assertx(outMeta.regOnlyEquivCandidates.size() == cinfoRefs.size());

    Updates updates;
    updates.classes.reserve(bucket.classes.size());
    updates.splits.reserve(bucket.splits.size());
    updates.funcFamilies.reserve(outMeta.newFuncFamilyIds.size());
    updates.funcFamilyDeps.reserve(outMeta.funcFamilyDeps.size());
    updates.nameOnly.reserve(outMeta.nameOnly.size());
    updates.leafs.reserve(bucket.leafs.size());

    for (size_t i = 0, size = bucket.classes.size(); i < size; ++i) {
      updates.classes.emplace_back(bucket.classes[i], cinfoRefs[i], clsRefs[i]);
    }
    for (size_t i = 0, size = bucket.splits.size(); i < size; ++i) {
      updates.splits.emplace_back(bucket.splits[i], outSplitRefs[i]);
    }
    for (size_t i = 0, size = bucket.leafs.size(); i < size; ++i) {
      updates.leafs.emplace_back(bucket.leafs[i], leafRefs[i]);
    }
    for (size_t i = 0, size = outMeta.newFuncFamilyIds.size(); i < size; ++i) {
      auto const ref = ffRefs[i];
      for (auto const& id : outMeta.newFuncFamilyIds[i]) {
        updates.funcFamilies.emplace_back(id, ref);
      }
    }
    for (size_t i = 0, size = outMeta.funcFamilyDeps.size(); i < size; ++i) {
      updates.funcFamilyDeps.emplace_back(
        bucket.classes[i],
        std::move(outMeta.funcFamilyDeps[i])
      );
    }
    updates.nameOnly = std::move(outMeta.nameOnly);
    for (size_t i = 0, size = outMeta.regOnlyEquivCandidates.size();
         i < size; ++i) {
      auto const name = bucket.classes[i];
      for (auto const c : outMeta.regOnlyEquivCandidates[i]) {
        updates.candidateRegOnlyEquivs.emplace_back(name, c);
      }
    }
    updates.cnsBases = std::move(outMeta.cnsBases);

    co_return updates;
  };

  {
    trace_time tracer2{"build subclass lists work", index.sample};

    for (size_t roundNum = 0; roundNum < work.buckets.size(); ++roundNum) {
      auto& round = work.buckets[roundNum];
      // In each round, run all of the work for each bucket
      // simultaneously, gathering up updates from each job.
      auto const updates = coro::blockingWait(coro::collectAllRange(
        from(round)
          | move
          | map([&] (SubclassWork::Bucket&& b) {
              return co_withExecutor(index.executor->sticky(), run(std::move(b), roundNum)
                );
            })
          | as<std::vector>()
      ));

      // Apply the updates to ClassInfo refs. We can do this
      // concurrently because every ClassInfo is already in the map, so
      // we can update in place (without mutating the map).
      parallel::for_each(
        updates,
        [&] (const Updates& u) {
          for (auto const& [name, cinfo, cls] : u.classes) {
            index.classInfoRefs.at(name) = cinfo;
            index.classRefs.at(name) = cls;
          }
          for (auto const& [name, cinfo] : u.leafs) {
            index.classInfoRefs.at(name) = cinfo;
          }
        }
      );

      // However updating splitsToRefs cannot be, because we're mutating
      // the map by inserting into it. However there's a relatively
      // small number of splits, so this should be fine.
      parallel::parallel(
        [&] {
          for (auto const& u : updates) {
            for (auto const& [name, ref] : u.splits) {
              always_assert(splitsToRefs.emplace(name, ref).second);
            }
          }
        },
        [&] {
          for (auto const& u : updates) {
            for (auto const& [id, ref] : u.funcFamilies) {
              // The same FuncFamily can be grouped into multiple
              // different groups. Prefer the group that's smaller and
              // if they're the same size, use the one with the lowest
              // id to keep determinism.
              auto const& [existing, inserted] =
                index.funcFamilyRefs.emplace(id, ref);
              if (inserted) continue;
              if (existing->second.id().m_size < ref.id().m_size) continue;
              if (ref.id().m_size < existing->second.id().m_size) {
                existing->second = ref;
                continue;
              }
              if (existing->second.id() <= ref.id()) continue;
              existing->second = ref;
            }
          }
        },
        [&] {
          for (auto& u : updates) {
            for (auto& [name, ids] : u.funcFamilyDeps) {
              always_assert(
                funcFamilyDeps.emplace(name, std::move(ids)).second
              );
            }
          }
        },
        [&] {
          for (auto& u : updates) {
            for (auto& [name, entry] : u.nameOnly) {
              initTypesMeta.nameOnlyFF[name].emplace_back(std::move(entry));
            }
            for (auto [name, candidate] : u.candidateRegOnlyEquivs) {
              initTypesMeta.classes[name]
                .candidateRegOnlyEquivs.emplace(candidate);
            }
          }
        },
        [&] {
          for (auto& u : updates) {
            for (auto& [n, o] : u.cnsBases) {
              always_assert(
                index.classToCnsBases.emplace(n, std::move(o)).second
              );
            }
          }
        }
      );
    }
  }

  splitsToRefs.clear();
  funcFamilyDeps.clear();
  work.buckets.clear();
  work.allSplits.clear();
}

//////////////////////////////////////////////////////////////////////

namespace {

//////////////////////////////////////////////////////////////////////

/*
 * Initialize the return-types of functions and methods from their
 * type-hints. Also set AttrInitialSatisfiesTC on properties if
 * appropriate (which must be done after types are initialized).
 */
struct InitTypesJob {
  static std::string name() { return "hhbbc-init-types"; }
  static void init(const Config& config) {
    process_init(config.o, config.gd, false);
    ClassGraph::init();
  }
  static void fini() { ClassGraph::destroy(); }

  using Output = Multi<
    Variadic<std::unique_ptr<php::Class>>,
    Variadic<std::unique_ptr<ClassInfo2>>,
    Variadic<std::unique_ptr<php::Func>>,
    Variadic<std::unique_ptr<FuncInfo2>>
  >;
  static Output run(Variadic<std::unique_ptr<php::Class>> classes,
                    Variadic<std::unique_ptr<ClassInfo2>> cinfos,
                    Variadic<std::unique_ptr<php::Func>> funcs,
                    Variadic<std::unique_ptr<FuncInfo2>> finfos,
                    Variadic<std::unique_ptr<ClassInfo2>> cinfoDeps) {
    LocalIndex index;

    for (auto const& cls : classes.vals) {
      always_assert(index.classes.emplace(cls->name, cls.get()).second);
      for (auto const& clo : cls->closures) {
        always_assert(index.classes.emplace(clo->name, clo.get()).second);
      }
    }

    // All of the classes which might be a regular only equivalent
    // have been provided to the job. So, we can now definitely set
    // the regular only equivalent (if necessary). We need to do this
    // before setting the initial types because we need that
    // information to canonicalize.
    for (auto const& cinfo : cinfos.vals) {
      always_assert(index.classInfos.emplace(cinfo->name, cinfo.get()).second);
      cinfo->classGraph.setRegOnlyEquivs();
      // If this is a regular class, we don't need the "expanded"
      // method family information anymore, so clear it here to save
      // memory.
      if (cinfo->isRegularClass) {
        folly::erase_if(
          cinfo->methodFamilies,
          [&] (auto const& e) { return !cinfo->methods.contains(e.first); }
        );
      }

      for (auto const& clo : cinfo->closures) {
        always_assert(index.classInfos.emplace(clo->name, clo.get()).second);
        clo->classGraph.setRegOnlyEquivs();
      }
    }
    for (auto const& cinfo : cinfoDeps.vals) {
      always_assert(index.classInfos.emplace(cinfo->name, cinfo.get()).second);
      cinfo->classGraph.setRegOnlyEquivs();
      for (auto const& clo : cinfo->closures) {
        always_assert(index.classInfos.emplace(clo->name, clo.get()).second);
        clo->classGraph.setRegOnlyEquivs();
      }
    }

    for (auto const& finfo : finfos.vals) {
      always_assert(index.funcInfos.emplace(finfo->name, finfo.get()).second);
    }

    auto const onCls = [&] (php::Class& cls, ClassInfo2& cinfo) {
      assertx(cls.name->tsame(cinfo.name));
      assertx(cinfo.funcInfos.size() == cls.methods.size());

      unresolve_missing(index, cls);
      set_bad_initial_prop_values(index, cls, cinfo);
      for (size_t i = 0, size = cls.methods.size(); i < size; ++i) {
        auto const& func = cls.methods[i];
        auto& finfo = cinfo.funcInfos[i];
        assertx(func->name == finfo->name);
        assertx(finfo->inferred.returnTy.is(BInitCell));
        finfo->inferred.returnTy = initial_return_type(index, *func);
      }
    };

    assertx(classes.vals.size() == cinfos.vals.size());
    for (size_t i = 0, size = classes.vals.size(); i < size; ++i) {
      auto& cls = classes.vals[i];
      auto& cinfo = cinfos.vals[i];
      onCls(*cls, *cinfo);

      assertx(cls->closures.size() == cinfo->closures.size());
      for (size_t j = 0, size2 = cls->closures.size(); j < size2; ++j) {
        auto& clo = cls->closures[j];
        auto& cloinfo = cinfo->closures[j];
        onCls(*clo, *cloinfo);
      }
    }

    assertx(funcs.vals.size() == finfos.vals.size());
    for (size_t i = 0, size = funcs.vals.size(); i < size; ++i) {
      auto const& func = funcs.vals[i];
      auto& finfo = finfos.vals[i];
      assertx(func->name == finfo->name);
      assertx(finfo->inferred.returnTy.is(BInitCell));
      unresolve_missing(index, *func);
      finfo->inferred.returnTy = initial_return_type(index, *func);
    }

    return std::make_tuple(
      std::move(classes),
      std::move(cinfos),
      std::move(funcs),
      std::move(finfos)
    );
  }

  // Like run, but over every class and func of the local Index at once.
  // Regular classes need no pruning of their method families here, since
  // convert_method_families never gives them expansion entries.
  static void process_local(IndexData& index) {
    ClassGraph::setRegOnlyEquivs(index.allClassInfos);

    parallel::for_each(
      index.allClassInfos,
      [&] (std::unique_ptr<ClassInfo>& cinfo) {
        auto& cls = *index.classes.at(cinfo->cls->name);
        unresolve_missing(index, cls);
        set_bad_initial_prop_values(index, cls, *cinfo);
        for (auto const& func : cls.methods) {
          auto const finfo = func_info(index, func.get());
          assertx(finfo->returnTy.is(BInitCell));
          finfo->returnTy = initial_return_type(index, *func);
        }
      }
    );
    parallel::for_each(
      index.program->funcs,
      [&] (std::unique_ptr<php::Func>& func) {
        unresolve_missing(index, *func);
        auto const finfo = func_info(index, func.get());
        assertx(finfo->returnTy.is(BInitCell));
        finfo->returnTy = initial_return_type(index, *func);
      }
    );
  }

private:

  struct LocalIndex {
    TSStringToOneT<ClassInfo2*> classInfos;
    TSStringToOneT<php::Class*> classes;
    FSStringToOneT<FuncInfo2*> funcInfos;
  };

  static ClassInfo2* find_cinfo(const LocalIndex& index, SString name) {
    return folly::get_default(index.classInfos, name);
  }
  static ClassInfo* find_cinfo(const IndexData& index, SString name) {
    return folly::get_default(index.classInfo, name);
  }
  static php::Class* find_cls(const LocalIndex& index, SString name) {
    return folly::get_default(index.classes, name);
  }
  static php::Class* find_cls(const IndexData& index, SString name) {
    return folly::get_default(index.classes, name);
  }

  template <typename I>
  static void unresolve_missing(const I& index, TypeConstraint& tc) {
    if (!tc.isSubObject()) return;
    auto const name = tc.clsName();
    if (find_cinfo(index, name)) return;
    FTRACE(
      4, "Unresolving type-constraint for '{}' because it does not exist\n",
      name
    );
    tc.unresolve();
  }

  template <typename I>
  static void unresolve_missing(const I& index, php::Func& func) {
    auto const UNUSED bump = trace_bump(func, Trace::hhbbc_index);
    for (auto& p : func.params) {
      p.typeConstraints.forEachMutable([&](TypeConstraint& tc) {
        unresolve_missing(index, tc);
      });
    }

    func.retTypeConstraints.forEachMutable([&](TypeConstraint& tc) {
      unresolve_missing(index, tc);
    });
  }

  template <typename I>
  static void unresolve_missing(const I& index, php::Class& cls) {
    auto const UNUSED bump = trace_bump(cls, Trace::hhbbc_index);
    if (cls.attrs & AttrEnum) unresolve_missing(index, cls.enumBaseTy);
    for (auto& meth : cls.methods) unresolve_missing(index, *meth);
    for (auto& prop : cls.properties) {
      prop.typeConstraints.forEachMutable([&](TypeConstraint& tc) {
        unresolve_missing(index, tc);
      });
    }
  }

  // The jobs only have the class graphs they're given, so record the ones the
  // return type needs.
  static void ensure_aux_graph(const LocalIndex& index,
                               const php::Func& f,
                               res::Class c) {
    auto const onFunc = [&] (SString n) {
      auto const finfo = folly::get_default(index.funcInfos, n);
      always_assert(finfo);
      if (!finfo->auxClassGraphs) {
        finfo->auxClassGraphs = std::make_unique<AuxClassGraphs>();
      }
      finfo->auxClassGraphs->withChildren.emplace(c.graph());
    };

    auto const onCls = [&] (SString n) {
      auto const cinfo = folly::get_default(index.classInfos, n);
      always_assert(cinfo);
      if (cinfo->classGraph == c.graph()) return;
      cinfo->auxClassGraphs.withChildren.emplace(c.graph());
    };

    if (f.cls) {
      auto const cls = folly::get_default(index.classes, f.cls->name);
      always_assert(cls);
      if (cls->closureContextCls) {
        onCls(cls->closureContextCls);
      } else if (cls->closureDeclFunc) {
        onFunc(cls->closureDeclFunc);
      } else {
        onCls(f.cls->name);
      }
    } else {
      onFunc(f.name);
    }
  }

  template <typename I>
  static Type initial_return_type(const I& index, const php::Func& f) {
    auto const UNUSED bump = trace_bump(f, Trace::hhbbc_index);

    auto ty = return_type_from_constraints(
      f,
      [&] (SString name) -> Optional<res::Class> {
        if (auto const ci = find_cinfo(index, name)) {
          auto const c = res::Class::get(*ci);
          assertx(c.isComplete());
          if constexpr (std::is_same_v<I, LocalIndex>) {
            ensure_aux_graph(index, f, c);
          }
          return c;
        }
        return std::nullopt;
      },
      [&] () -> Optional<Type> {
        if (!f.cls) return std::nullopt;
        auto const& cls = [&] () -> const php::Class& {
          if (!f.cls->closureContextCls) return *f.cls;
          auto const c = find_cls(index, f.cls->closureContextCls);
          always_assert_flog(
            c,
            "When processing return-type for {}, "
            "tried to access missing class {}",
            func_fullname(f),
            f.cls->closureContextCls
          );
          return *c;
        }();
        if (cls.attrs & AttrTrait) return std::nullopt;
        auto const c = res::Class::get(cls.name);
        assertx(c.isComplete());
        return subCls(c, true);
      }
    );
    FTRACE(3, "Initial return type for {}: {}\n", func_fullname(f), show(ty));
    if constexpr (std::is_same_v<I, LocalIndex>) {
      return serialize_classes(std::move(ty));
    } else {
      return ty;
    }
  }

  template <typename I, typename CI>
  static void set_bad_initial_prop_values(const I& index,
                                          php::Class& cls,
                                          CI& cinfo) {
    Trace::Bump _{
      Trace::hhbbc_index, kSystemLibBump, is_systemlib_part(cls.unit)
    };

    assertx(cinfo.hasBadInitialPropValues);

    auto const isClosure = is_closure(cls);

    cinfo.hasBadInitialPropValues = false;
    for (auto& prop : cls.properties) {
      assertx(!(prop.attrs & AttrInitialSatisfiesTC));

      // Check whether the property's initial value satisfies it's
      // type-hint.
      auto const initialSatisfies = [&] {
        if (isClosure) return true;
        if (is_used_trait(cls)) return false;

        // Any property with an unresolved type-constraint here might
        // fatal when we initialize the class.
        for (auto const& tc : prop.typeConstraints.range()) {
          if (tc.isUnresolved()) return false;
        }

        if (prop.attrs & (AttrSystemInitialValue | AttrLateInit)) return true;

        auto const initial = from_cell(prop.val);
        if (initial.subtypeOf(BUninit)) return false;

        auto const make_type = [&] (const TypeConstraint& tc) {
          auto lookup = type_from_constraint(
            tc,
            initial,
            [&] (SString name) -> Optional<res::Class> {
              if (auto const ci = find_cinfo(index, name)) {
                auto const c = res::Class::get(*ci);
                assertx(c.isComplete());
                return c;
              }
              return std::nullopt;
            },
            [&] () -> Optional<Type> {
              auto const& ctx = [&] () -> const php::Class& {
                if (!cls.closureContextCls) return cls;
                auto const c = find_cls(index, cls.closureContextCls);
                always_assert_flog(
                  c,
                  "When processing bad initial prop values for {}, "
                  "tried to access missing class {}",
                  cls.name,
                  cls.closureContextCls
                );
                return *c;
              }();
              if (ctx.attrs & AttrTrait) return std::nullopt;
              auto const c = res::Class::get(ctx.name);
              assertx(c.isComplete());
              return subCls(c, true);
            }
          );
          return unctx(std::move(lookup.lower));
        };

        for (auto const& tc : prop.typeConstraints.range()) {
          if (!initial.subtypeOf(make_type(tc))) return false;
        }
        return true;
      }();

      if (initialSatisfies) {
        attribute_setter(prop.attrs, true, AttrInitialSatisfiesTC);
      } else {
        cinfo.hasBadInitialPropValues = true;
      }
    }
  }
};

/*
 * "Fixups" a php::Unit by removing specified funcs from it, and
 * adding specified classes. This is needed to add closures created
 * from trait flattening into their associated units. While we're
 * doing this, we also remove redundant meth caller funcs here
 * (because it's convenient).
 */
struct UnitFixupJob {
  static std::string name() { return "hhbbc-unit-fixup"; }
  static void init(const Config& config) {
    process_init(config.o, config.gd, false);
  }
  static void fini() {}

  static std::unique_ptr<php::Unit> run(std::unique_ptr<php::Unit> unit,
                                        const InitTypesMetadata::Fixup& fixup) {
    SCOPE_ASSERT_DETAIL("unit") { return unit->filename->toCppString(); };

    if (!fixup.removeFunc.empty()) {
      // If we want to remove a func, it should be in this unit.
      auto DEBUG_ONLY erased = false;
      unit->funcs.erase(
        std::remove_if(
          begin(unit->funcs),
          end(unit->funcs),
          [&] (SString func) {
            // This is a kinda dumb O(N^2) algorithm, but these lists
            // are typicaly size 1.
            auto const erase = std::any_of(
              begin(fixup.removeFunc),
              end(fixup.removeFunc),
              [&] (SString remove) { return remove == func; }
            );
            if (erase) erased = true;
            return erase;
          }
        ),
        end(unit->funcs)
      );
      assertx(erased);
    }

    auto const before = unit->classes.size();
    unit->classes.insert(
      end(unit->classes),
      begin(fixup.addClass),
      end(fixup.addClass)
    );
    // Only sort the newly added classes. The order of the existing
    // classes is visible to programs.
    std::sort(
      begin(unit->classes) + before,
      end(unit->classes),
      string_data_lt_type{}
    );
    always_assert(
      std::adjacent_find(
        begin(unit->classes), end(unit->classes),
        string_data_tsame{}) == end(unit->classes)
    );
    return unit;
  }
};

/*
 * BuildSubclassListJob produces name-only func family entries. This
 * job merges entries for the same name into one.
 */
struct AggregateNameOnlyJob: public BuildSubclassListJob {
  static std::string name() { return "hhbbc-aggregate-name-only"; }

  struct OutputMeta {
    std::vector<std::vector<FuncFamily2::Id>> newFuncFamilyIds;
    std::vector<FuncFamilyEntry> nameOnly;
    template <typename SerDe> void serde(SerDe& sd) {
      ScopedStringDataIndexer _;
      sd(newFuncFamilyIds)
        (nameOnly)
        ;
    }
  };
  using Output = Multi<
    Variadic<FuncFamilyGroup>,
    OutputMeta
  >;

  static Output
  run(std::vector<std::pair<SString, std::vector<FuncFamilyEntry>>> allEntries,
      Variadic<FuncFamilyGroup> funcFamilies) {
    LocalIndex index;

    for (auto& group : funcFamilies.vals) {
      for (auto& ff : group.m_ffs) {
        auto const id = ff->m_id;
        // We could have multiple groups which contain the same
        // FuncFamily, so don't assert uniqueness here. We'll just
        // take the first one we see (they should all be equivalent).
        index.funcFamilies.emplace(id, std::move(ff));
      }
    }

    OutputMeta meta;

    for (auto const& [name, entries] : allEntries) {
      Data::MethInfo info;
      info.complete = false;
      info.regularComplete = false;

      for (auto const& entry : entries) {
        info.merge(meth_info_from_func_family_entry(index, entry));
      }

      meta.nameOnly.emplace_back(
        make_method_family_entry(index, name, std::move(info))
      );
    }

    Variadic<FuncFamilyGroup> funcFamilyGroups;
    group_func_families(index, funcFamilyGroups.vals, meta.newFuncFamilyIds);

    return std::make_tuple(
      std::move(funcFamilyGroups),
      std::move(meta)
    );
  }
};

Job<InitTypesJob> s_initTypesJob;
Job<UnitFixupJob> s_unitFixupJob;
Job<AggregateNameOnlyJob> s_aggregateNameOnlyJob;

//////////////////////////////////////////////////////////////////////

}

//////////////////////////////////////////////////////////////////////

// Initialize return-types, fixup units, and aggregate name-only
// func-families all at once.
void init_types(Index::IndexData& index, InitTypesMetadata meta) {
  trace_time tracer{"init types", index.sample};

  constexpr size_t kTypesBucketSize = 2000;
  constexpr size_t kFixupsBucketSize = 3000;
  constexpr size_t kAggregateBucketSize = 3000;

  TSStringToOneT<std::vector<SString>> classAliases;

  auto typeBuckets = consistently_bucketize(
    [&] {
      // Temporarily suppress case collision logging
      auto oldLogLevel = Cfg::Eval::LogTsameCollisions;
      Cfg::Eval::LogTsameCollisions = 0;
      SCOPE_EXIT { Cfg::Eval::LogTsameCollisions = oldLogLevel; };

      std::vector<SString> roots;
      roots.reserve(meta.classes.size() + meta.funcs.size());
      for (auto const& [name, _] : meta.classes) {
        // Ignore closures, they'll be processed alongside their
        // owning class/func.
        if (is_closure_name(name)) continue;
        roots.emplace_back(name);
      }
      for (auto const& [name, _] : meta.funcs) {
        // A class and a func could have the same name. Avoid
        // duplicates. If we do have a name collision it just means
        // the func and class will be assigned to the same bucket. We
        // do, however, need to record the alias to disambiguate in a
        // few cases.
        if (meta.classes.contains(name)) {
          classAliases[name].emplace_back(name);
          continue;
        }
        roots.emplace_back(name);
      }
      return roots;
    }(),
    kTypesBucketSize
  );

  auto fixupBuckets = consistently_bucketize(
    [&] {
      std::vector<SString> sorted;
      sorted.reserve(meta.fixups.size());
      for (auto& [unit, _] : meta.fixups) sorted.emplace_back(unit);
      std::sort(sorted.begin(), sorted.end(), string_data_lt{});
      return sorted;
    }(),
    kFixupsBucketSize
  );

  auto aggregateBuckets = consistently_bucketize(
    [&] {
      std::vector<SString> sorted;
      sorted.reserve(meta.nameOnlyFF.size());
      for (auto const& [name, entries] : meta.nameOnlyFF) {
        if (entries.size() <= 1) {
          // If there's only one entry for a name, there's nothing to
          // aggregate, and can be inserted directly as the final
          // result.
          always_assert(
            index.nameOnlyMethodFamilies.emplace(name, entries[0]).second
          );
          continue;
        }
        // Otherwise insert a dummy entry. This will let us update the
        // entry later from multiple threads without having to mutate
        // the map.
        always_assert(
          index.nameOnlyMethodFamilies.emplace(name, FuncFamilyEntry{}).second
        );
        sorted.emplace_back(name);
      }
      std::sort(begin(sorted), end(sorted), string_data_lt{});
      return sorted;
    }(),
    kAggregateBucketSize
  );

  // We want to avoid updating any Index data-structures until after
  // all jobs have read their inputs. We use the latch to block tasks
  // until all tasks have passed the point of reading their inputs.
  CoroLatch typesLatch{typeBuckets.size()};

  auto const runTypes = [&] (std::vector<SString> work) -> coro::Task<void> {
    co_await coro::co_reschedule_on_current_executor;

    if (work.empty()) {
      typesLatch.count_down();
      co_return;
    }

    std::vector<UniquePtrRef<php::Class>> classes;
    std::vector<UniquePtrRef<ClassInfo2>> cinfos;
    std::vector<UniquePtrRef<php::Func>> funcs;
    std::vector<UniquePtrRef<FuncInfo2>> finfos;
    std::vector<UniquePtrRef<ClassInfo2>> cinfoDeps;

    TSStringSet roots;
    std::vector<SString> classNames;
    std::vector<SString> funcNames;

    // Closures are not part of the worklist. For classes this is fine
    // since they belong to the owning class and will be processed as
    // part of them. For funcs, however, they are stored
    // separately. So add any func closures to the worklist now (we do
    // this after bucketizing to ensure a func and it's closures
    // always end up on the same worker).
    auto const addClosures = [&] (SString f) {
      auto const clos = folly::get_ptr(index.funcToClosures, f);
      if (!clos) return;
      for (auto const n : *clos) work.emplace_back(n);
    };

    auto const beforeWorkSize = work.size();
    for (size_t i = 0, size = beforeWorkSize; i < size; ++i) {
      auto const w = work[i];
      if (meta.funcs.contains(w)) {
        addClosures(w);
      } else if (auto const aliases = folly::get_ptr(classAliases, w)) {
        for (auto const a : *aliases) addClosures(a);
      }
    }
    std::sort(
      begin(work) + beforeWorkSize,
      end(work),
      string_data_lt_type{}
    );

    roots.reserve(work.size());
    classNames.reserve(work.size());

    for (auto const w : work) {
      if (meta.classes.contains(w)) {
        always_assert(roots.emplace(w).second);
        classNames.emplace_back(w);
        if (auto const aliases = folly::get_ptr(classAliases, w)) {
          for (auto const a : *aliases) funcNames.emplace_back(a);
        }
      } else if (meta.funcs.contains(w)) {
        funcNames.emplace_back(w);
      }
    }

    // Add a dependency to the job. A class is a dependency if it
    // shows up in a class' type-hints, or if it's a potential
    // reg-only equivalent.
    auto const addDep = [&] (SString dep, bool addEquiv) {
      if (!meta.classes.contains(dep) || roots.contains(dep)) return;
      cinfoDeps.emplace_back(index.classInfoRefs.at(dep));
      if (!addEquiv) return;
      if (auto const cls = folly::get_ptr(meta.classes, dep)) {
        for (auto const d : cls->candidateRegOnlyEquivs) {
          if (!meta.classes.contains(d) || roots.contains(d)) continue;
          cinfoDeps.emplace_back(index.classInfoRefs.at(d));
        }
      }
    };

    auto const addFuncDeps = [&] (SString f) {
      auto const func = folly::get_ptr(meta.funcs, f);
      always_assert(func);
      funcs.emplace_back(index.funcRefs.at(f));
      finfos.emplace_back(index.funcInfoRefs.at(f));
      for (auto const d : func->deps) addDep(d, true);
    };

    for (auto const w : work) {
      if (auto const cls = folly::get_ptr(meta.classes, w)) {
        classes.emplace_back(index.classRefs.at(w));
        cinfos.emplace_back(index.classInfoRefs.at(w));
        for (auto const d : cls->deps) addDep(d, true);
        for (auto const d : cls->candidateRegOnlyEquivs) addDep(d, false);
        if (auto const aliases = folly::get_ptr(classAliases, w)) {
          for (auto const a : *aliases) addFuncDeps(a);
        }
      } else if (meta.funcs.contains(w)) {
        addFuncDeps(w);
      }
    }
    addDep(s_Awaitable.get(), true);
    addDep(s_AsyncGenerator.get(), true);
    addDep(s_Generator.get(), true);

    // Record that we've read our inputs
    typesLatch.count_down();

    std::sort(begin(cinfoDeps), end(cinfoDeps));
    cinfoDeps.erase(
      std::unique(begin(cinfoDeps), end(cinfoDeps)),
      end(cinfoDeps)
    );

    auto config = co_await index.configRef->getCopy();
    auto metadata = make_exec_metadata("init types", work[0]->toCppString());

    auto results = co_await
      index.client->exec(
        s_initTypesJob,
        std::move(config),
        singleton_vec(
          std::make_tuple(
            std::move(classes),
            std::move(cinfos),
            std::move(funcs),
            std::move(finfos),
            std::move(cinfoDeps)
          )
        ),
        std::move(metadata)
      );
    assertx(results.size() == 1);
    auto& [classRefs, cinfoRefs, funcRefs, finfoRefs] = results[0];
    assertx(classRefs.size() == classNames.size());
    assertx(cinfoRefs.size() == classNames.size());
    assertx(funcRefs.size() == funcNames.size());
    assertx(finfoRefs.size() == funcNames.size());

    // Wait for all tasks to finish reading from the Index ref tables
    // before starting to overwrite them.
    co_await typesLatch.wait();

    for (size_t i = 0, size = classNames.size(); i < size; ++i) {
      auto const name = classNames[i];
      index.classRefs.at(name) = std::move(classRefs[i]);
      index.classInfoRefs.at(name) = std::move(cinfoRefs[i]);
    }
    for (size_t i = 0, size = funcNames.size(); i < size; ++i) {
      auto const name = funcNames[i];
      index.funcRefs.at(name) = std::move(funcRefs[i]);
      index.funcInfoRefs.at(name) = std::move(finfoRefs[i]);
    }

    co_return;
  };

  auto const runFixups = [&] (std::vector<SString> units) -> coro::Task<void> {
    co_await coro::co_reschedule_on_current_executor;

    if (units.empty()) co_return;

    std::vector<InitTypesMetadata::Fixup> fixups;

    // Gather up the fixups and ensure a deterministic ordering.
    fixups.reserve(units.size());
    for (auto const unit : units) {
      auto f = std::move(meta.fixups.at(unit));
      assertx(!f.addClass.empty() || !f.removeFunc.empty());
      std::sort(f.addClass.begin(), f.addClass.end(), string_data_lt_type{});
      std::sort(f.removeFunc.begin(), f.removeFunc.end(), string_data_lt{});
      fixups.emplace_back(std::move(f));
    }
    auto fixupRefs = co_await index.client->storeMulti(std::move(fixups));
    assertx(fixupRefs.size() == units.size());

    std::vector<
      std::tuple<UniquePtrRef<php::Unit>, Ref<InitTypesMetadata::Fixup>>
    > inputs;
    inputs.reserve(units.size());

    for (size_t i = 0, size = units.size(); i < size; ++i) {
      inputs.emplace_back(
        index.unitRefs.at(units[i]),
        std::move(fixupRefs[i])
      );
    }

    auto metadata = make_exec_metadata("fixup units", units[0]->toCppString());
    auto config = co_await index.configRef->getCopy();
    auto outputs = co_await index.client->exec(
      s_unitFixupJob,
      std::move(config),
      std::move(inputs),
      std::move(metadata)
    );
    assertx(outputs.size() == units.size());

    // Every unit is already in the Index table, so we can overwrite
    // them without locking.
    for (size_t i = 0, size = units.size(); i < size; ++i) {
      index.unitRefs.at(units[i]) = std::move(outputs[i]);
    }

    co_return;
  };

  struct AggregateUpdates {
    std::vector<
      std::pair<FuncFamily2::Id, Ref<FuncFamilyGroup>>
    > funcFamilies;
  };

  auto const runAggregate = [&] (std::vector<SString> names)
    -> coro::Task<AggregateUpdates> {
    co_await coro::co_reschedule_on_current_executor;

    if (names.empty()) co_return AggregateUpdates{};

    std::vector<std::pair<SString, std::vector<FuncFamilyEntry>>> entries;
    std::vector<Ref<FuncFamilyGroup>> funcFamilies;

    entries.reserve(names.size());
    // Extract out any func families the entries refer to, so they can
    // be provided to the job.
    for (auto const n : names) {
      auto& e = meta.nameOnlyFF.at(n);
      entries.emplace_back(n, std::move(e));
      for (auto const& entry : entries.back().second) {
        match(
          entry.m_meths,
          [&] (const FuncFamilyEntry::BothFF& e) {
            funcFamilies.emplace_back(index.funcFamilyRefs.at(e.m_ff));
          },
          [&] (const FuncFamilyEntry::FFAndSingle& e) {
            funcFamilies.emplace_back(index.funcFamilyRefs.at(e.m_ff));
          },
          [&] (const FuncFamilyEntry::FFAndNone& e) {
            funcFamilies.emplace_back(index.funcFamilyRefs.at(e.m_ff));
          },
          [&] (const FuncFamilyEntry::BothSingle&)    {},
          [&] (const FuncFamilyEntry::SingleAndNone&) {},
          [&] (const FuncFamilyEntry::None&)          {}
        );
      }
    }

    std::sort(begin(funcFamilies), end(funcFamilies));
    funcFamilies.erase(
      std::unique(begin(funcFamilies), end(funcFamilies)),
      end(funcFamilies)
    );

    auto [entriesRef, config] = co_await coro::collectAll(
      index.client->store(std::move(entries)),
      index.configRef->getCopy()
    );

    auto metadata = make_exec_metadata(
      "aggregate name-only",
      names[0]->toCppString()
    );

    auto results = co_await
      index.client->exec(
        s_aggregateNameOnlyJob,
        std::move(config),
        singleton_vec(
          std::make_tuple(std::move(entriesRef), std::move(funcFamilies))
        ),
        std::move(metadata)
      );
    assertx(results.size() == 1);
    auto& [ffRefs, outMetaRef] = results[0];

    auto outMeta = co_await index.client->load(std::move(outMetaRef));
    assertx(outMeta.newFuncFamilyIds.size() == ffRefs.size());
    assertx(outMeta.nameOnly.size() == names.size());

    // Update the dummy entries with the actual result.
    for (size_t i = 0, size = names.size(); i < size; ++i) {
      auto& old = index.nameOnlyMethodFamilies.at(names[i]);
      assertx(std::get_if<FuncFamilyEntry::None>(&old.m_meths));
      old = std::move(outMeta.nameOnly[i]);
    }

    AggregateUpdates updates;
    updates.funcFamilies.reserve(outMeta.newFuncFamilyIds.size());
    for (size_t i = 0, size = outMeta.newFuncFamilyIds.size(); i < size; ++i) {
      auto const ref = ffRefs[i];
      for (auto const& id : outMeta.newFuncFamilyIds[i]) {
        updates.funcFamilies.emplace_back(id, ref);
      }
    }

    co_return updates;
  };

  auto const runAggregateCombine = [&] (auto tasks) -> coro::Task<void> {
    co_await coro::co_reschedule_on_current_executor;

    auto const updates = co_await coro::collectAllRange(std::move(tasks));

    for (auto const& u : updates) {
      for (auto const& [id, ref] : u.funcFamilies) {
        // The same FuncFamily can be grouped into multiple
        // different groups. Prefer the group that's smaller and
        // if they're the same size, use the one with the lowest
        // id to keep determinism.
        auto const& [existing, inserted] =
          index.funcFamilyRefs.emplace(id, ref);
        if (inserted) continue;
        if (existing->second.id().m_size < ref.id().m_size) continue;
        if (ref.id().m_size < existing->second.id().m_size) {
          existing->second = ref;
          continue;
        }
        if (existing->second.id() <= ref.id()) continue;
        existing->second = ref;
      }
    }

    co_return;
  };

  using namespace folly::gen;

  std::vector<coro::TaskWithExecutor<void>> tasks;
  tasks.reserve(typeBuckets.size() + fixupBuckets.size() + 1);

  // Temporarily suppress case collision logging
  auto oldTypeLogLevel = Cfg::Eval::LogTsameCollisions;
  Cfg::Eval::LogTsameCollisions = 0;
  SCOPE_EXIT {
    Cfg::Eval::LogTsameCollisions = oldTypeLogLevel;
  };

  for (auto& work : typeBuckets) {
    tasks.emplace_back(
      co_withExecutor(index.executor->sticky(), runTypes(std::move(work)))
    );
  }
  for (auto& work : fixupBuckets) {
    tasks.emplace_back(
      co_withExecutor(index.executor->sticky(), runFixups(std::move(work)))
    );
  }
  auto subTasks = from(aggregateBuckets)
    | move
    | map([&] (std::vector<SString>&& work) {
        return co_withExecutor(index.executor->sticky(), runAggregate(
          std::move(work)
        ));
      })
    | as<std::vector>();
  tasks.emplace_back(
    co_withExecutor(index.executor->sticky(), runAggregateCombine(
      std::move(subTasks)
    ))
  );

  coro::blockingWait(coro::collectAllRange(std::move(tasks)));
}

//////////////////////////////////////////////////////////////////////

// The local Index's init_types. Flattening already did the unit fixups, and
// building subclass lists already made the name-only func families.
void init_types_local(Index::IndexData& index) {
  trace_time tracer{"init types local", index.sample};
  tracer.ignore_client_stats();

  auto oldLogLevel = Cfg::Eval::LogTsameCollisions;
  Cfg::Eval::LogTsameCollisions = 0;
  SCOPE_EXIT { Cfg::Eval::LogTsameCollisions = oldLogLevel; };

  InitTypesJob::process_local(index);
}

//////////////////////////////////////////////////////////////////////

namespace {

// The direct parents build subclass lists folds a class into: the declared
// base and interfaces, plus each used trait, or that trait's parents if it
// was flattened into the class.
std::vector<SString>
local_subclass_parents(const Index::IndexData& index, const ClassInfo& cinfo) {
  auto const& cls = *cinfo.cls;

  std::vector<SString> parents;
  if (cls.parentName) parents.emplace_back(cls.parentName);
  for (auto const i : cls.interfaceNames) parents.emplace_back(i);

  auto const flattened = cinfo.classGraph.usedTraits().empty();
  for (auto const t : cls.usedTraitNames) {
    if (!flattened) {
      parents.emplace_back(t);
      continue;
    }
    for (auto const p : index.classInfo.at(t)->classGraph.directParents()) {
      parents.emplace_back(p.name());
    }
  }

  std::sort(begin(parents), end(parents), string_data_lt_type{});
  parents.erase(
    std::unique(begin(parents), end(parents), string_data_tsame{}),
    end(parents)
  );
  return parents;
}

}

//////////////////////////////////////////////////////////////////////

// In-process build subclass lists over the ClassInfos built by
// flatten_classes_local.
void build_subclass_lists_local(
  Index::IndexData& index,
  TSStringToOneT<SStringSet> missingMethods
) {
  trace_time tracer{"build subclass lists local", index.sample};

  SubclassMetadata subclassMeta;
  for (auto const& [name, _] : index.classInfo) {
    if (is_closure_name(name) || is_closure_base(name)) continue;
    subclassMeta.all.emplace_back(name);
  }
  std::sort(begin(subclassMeta.all), end(subclassMeta.all),
            string_data_lt_type{});

  auto parents = parallel::map(
    subclassMeta.all,
    [&] (SString name) {
      return local_subclass_parents(index, *index.classInfo.at(name));
    }
  );
  subclassMeta.meta.reserve(subclassMeta.all.size());
  for (size_t i = 0; i < subclassMeta.all.size(); ++i) {
    auto const name = subclassMeta.all[i];
    for (auto const p : parents[i]) {
      subclassMeta.meta[p].children.emplace_back(name);
    }
    auto& meta = subclassMeta.meta[name];
    meta.idx = i;
    meta.parents = std::move(parents[i]);
  }
  always_assert(subclassMeta.meta.size() == subclassMeta.all.size());

  auto const n = subclassMeta.all.size();
  BuildSubclassListJob::LocalWalkIndex localIndex;
  localIndex.classInfos = parallel::gen(
    n,
    [&] (size_t i) -> ClassInfo* {
      return index.classInfo.at(subclassMeta.all[i]);
    }
  );
  localIndex.classes = parallel::gen(
    n,
    [&] (size_t i) -> php::Class* {
      return index.classes.at(subclassMeta.all[i]);
    }
  );
  auto walkMissingMethods = parallel::gen(
    n,
    [&] (size_t i) {
      auto const it = missingMethods.find(subclassMeta.all[i]);
      if (it == end(missingMethods)) return SStringSet{};
      return std::move(it->second);
    }
  );

  BuildSubclassListJob::process_classes(
    localIndex, subclassMeta, walkMissingMethods, index.sample
  );
  auto const nameOnly =
    BuildSubclassListJob::make_name_only_method_entries(localIndex);

  // Convert the FuncFamily2s in localIndex.funcFamilies into FuncFamilys and
  // set them in each ClassInfo's methodFamilies.
  FFStateMap ffState;
  for (auto const& [id, ff] : localIndex.funcFamilies) {
    always_assert(ffState.emplace(id, std::make_unique<FFState>(*ff)).second);
  }

  parallel::for_each(
    index.allClassInfos,
    [&] (std::unique_ptr<ClassInfo>& cinfo) {
      clear_overridden_methods(index, *cinfo);
      cinfo->classGraph.setCInfo(*cinfo);
      // Closures aren't in the walk.
      auto const meta = folly::get_ptr(subclassMeta.meta, cinfo->cls->name);
      if (!meta) return;
      auto& families = localIndex.methodFamilies[meta->idx];
      convert_method_families(index, *cinfo, families, ffState);
      SStringToOneT<FuncFamilyEntry>{}.swap(families);
      decltype(meta->children){}.swap(meta->children);
      decltype(meta->parents){}.swap(meta->parents);
    }
  );

  auto families = parallel::map(
    nameOnly,
    [&] (const std::pair<SString, FuncFamilyEntry>& p) {
      return make_name_only_method_family(index, p.second, ffState);
    }
  );
  always_assert(index.methodFamilies.empty());
  index.methodFamilies.reserve(nameOnly.size());
  for (size_t i = 0; i < nameOnly.size(); ++i) {
    index.methodFamilies.emplace(nameOnly[i].first, std::move(families[i]));
  }
  ffState.clear();

  // Add each FuncFamily to the FuncInfo::families of its funcs.
  link_func_families(index);
}

//////////////////////////////////////////////////////////////////////

}
