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

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <tbb/concurrent_hash_map.h>

#include <folly/hash/Hash.h>

#include "hphp/hhbbc/class-util.h"
#include "hphp/hhbbc/index.h"
#include "hphp/hhbbc/index/class-graph.h"
#include "hphp/hhbbc/representation.h"
#include "hphp/hhbbc/type-system.h"

#include "hphp/util/compact-tagged-ptrs.h"
#include "hphp/util/extern-worker.h"
#include "hphp/util/hash-map.h"

namespace HPHP::HHBBC {

//////////////////////////////////////////////////////////////////////

struct ClassInfo;
struct ClassInfo2;

struct ClassBundle;

//////////////////////////////////////////////////////////////////////

inline const StaticString s_construct("__construct");
inline const StaticString s_toBoolean("__toBoolean");
inline const StaticString s_invoke("__invoke");
inline const StaticString s_Closure("Closure");
inline const StaticString s_Awaitable("HH\\Awaitable");

//////////////////////////////////////////////////////////////////////

inline Dep operator|(Dep a, Dep b) {
  return static_cast<Dep>(
    static_cast<uintptr_t>(a) | static_cast<uintptr_t>(b)
  );
}

//////////////////////////////////////////////////////////////////////

/*
 * Maps functions to contexts that depend on information about that
 * function, with information about the type of dependency.
 */
using DepMap =
  tbb::concurrent_hash_map<
    DependencyContext,
    hphp_fast_map<
      DependencyContext,
      Dep,
      DependencyContextHash,
      DependencyContextEquals
    >,
    DependencyContextHashCompare
  >;

/*
 * Dependencies recorded by one thread during a parallel analysis
 * step, waiting to be merged into the DepMap. Keyed by (source,
 * dependent), and split into shards by source so that each shard can
 * be merged by a different thread without contention.
 */
struct PendingDeps {
  static constexpr size_t kNumShards = 64;

  using Key = std::pair<DependencyContext, DependencyContext>;

  struct KeyHash {
    size_t operator()(const Key& k) const {
      return folly::hash::hash_combine(
        DependencyContextHash{}(k.first),
        DependencyContextHash{}(k.second)
      );
    }
  };

  struct KeyEquals {
    bool operator()(const Key& a, const Key& b) const {
      return a.first.getOpaque() == b.first.getOpaque() &&
             a.second.getOpaque() == b.second.getOpaque();
    }
  };

  static size_t shardFor(DependencyContext src) {
    return folly::hash::twang_mix64(DependencyContextHash{}(src)) % kNumShards;
  }

  std::array<hphp_fast_map<Key, Dep, KeyHash, KeyEquals>, kNumShards> shards;
};

//////////////////////////////////////////////////////////////////////

using ContextRetTyMap = tbb::concurrent_hash_map<
  CallContext,
  Index::ReturnType,
  CallContextHashCompare
>;

//////////////////////////////////////////////////////////////////////

/*
 * Inferred information about a function, computed by whole-program analysis.
 *
 * This structure contains the results of analysis passes that refine our
 * knowledge about a function's behavior. These values are computed iteratively
 * and can only become more specific (never less specific) across analysis
 * rounds until reaching a fixed point.
 */
struct InferredFuncInfo {
  /*
   * The best-known return type of the function, if we have any
   * information.  May be TBottom if the function is known to never
   * return (e.g. always throws).
   */
  Type returnTy = TInitCell;

  /*
   * If the function always returns the same parameter, this will be
   * set to its id; otherwise it will be NoLocalId.
   */
  LocalId retParam{NoLocalId};

  /*
   * The number of times we've refined returnTy.
   */
  uint32_t returnRefinements{0};

  /*
   * Whether the function is free of side-effects.
   */
  bool effectFree{false};

  /*
   * Whether an async invocation can suspend before producing its result.
   */
  bool canSuspend{true};

  /*
   * Bitset representing which parameters definitely don't affect the
   * result of the function, assuming it produces one. Note that the
   * parameter type verification does not count as a use in this
   * context.
   */
  std::bitset<64> unusedParams;

  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * Inferred information about a class, computed by whole-program analysis.
 *
 * This structure contains the results of analysis passes that refine our
 * knowledge about a class's properties and constants. Like InferredFuncInfo,
 * these values are computed iteratively and can only become more specific
 * (never less specific) across analysis rounds.
 */
struct InferredClassInfo {
  /*
   * Inferred information about a class constant declared on this
   * class (not flattened).
   */
  SStringToOneT<ClsConstInfo> clsConstantInfo;

  // If this is a closure, the best known types of its use-vars.
  CompactVector<Type> useVars;

  // Inferred information about this class' private properties and
  // statics.
  PropState privateProps;
  PropState privateStatics;

  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * Monotonicity requires that when you use some analysis results from
 * a func or class, that information must never become more general
 * (i.e., it can only shrink). Violating monotonicity can cause
 * analysis to oscillate indefinitely or produce incorrect
 * optimization decisions. Distributed analysis, however, can break
 * monotonicity. A given class or function might be analyzed on
 * multiple jobs simultaneously (i.e., if it's part of another class
 * or func's dependency trace). Since each job will generally have a
 * different set of available entities, it's quite possible for the
 * analysis of the same entity to produce different results in
 * different jobs.  This isn't a problem by itself, since the only
 * analysis that truly "counts" is the one which is authoritative
 * (i.e., the one job which actually reports the analysis results back
 * to the main process).
 *
 * Suppose we have entities A, B, and C. Entity A is analyzed and
 * reported on job #1, and entity B is analyzed and reported on job
 * #2. Because B depends on A, entity A is also present on job #2 (but
 * not reported from there). Entity C is actually a dep of entity A,
 * but this isn't known yet, so it's not present on job #1 (but it
 * happens to be on job #2 by chance).
 *
 * Round 1: In one round, we analyze everything. Entity A is analyzed
 * in job #1 and reports its results. We did not know that entity C is
 * a dep, so it is not present and the analysis cannot make use of
 * it. However, after analysis, we now know entity C is a dep for next
 * round. Likewise, entity B is processed and reported from job
 * #2. Since A is a known dep of B, A is also present on job #2 and
 * will be analyzed (but not reported). In the process of analyzing A,
 * we learn the dependency on C and since C happens to be present on
 * the job, we take it into account while analyzing A. This means the
 * analysis of A on job #2 might actually infer better types than on
 * job #1. This better analysis is ephemeral because it is not
 * reported back (that is job #1's job). When B is analyzed on job #2,
 * it uses the analysis of A. The analysis of B is reported back to
 * the main process.
 *
 * Round 2: So far nothing is amiss. When we perform the next round,
 * we know that C is a dependency of A, so job #1 includes both A and
 * C. We analyze A, which now has C's information. This analysis
 * should come to the same result as previously calculated in job #2
 * (or perhaps better), so it (eventually) will produce the most
 * specific types. B is analyzed on job #2 again, and A is present
 * there as well. A has the results from the first round analysis in
 * job #1. This analysis is less specific than we had computed in
 * round 1 job #2 (which then fed into B's analysis). We analyze B
 * again, using the less specific A information, and boom, we get a
 * monotonicity violation.
 *
 * There are a variety of ways to solve this. At first I attempted to
 * solve this by enforcing that jobs don't take advantage of
 * information that isn't present on all other connected jobs. However
 * this is clumsy, causes more rounds unnecessarily, and doesn't
 * always work with long chains of dependencies.
 *
 * Instead solve it with the notion of retained info. Whenever an
 * entity uses some information from another entity, it "retains" that
 * info inside itself. On subsequent rounds, if the information
 * obtained from another entity is less specific than in the retained
 * info, the retained info is used instead. This ensures a "ratchet"
 * where information doesn't ever get less specific. RetainedInfo is
 * double buffered. It contains the retained info from the last round,
 * while also recording the retained info for next round. These are
 * separate because the two can be very different (if we optimize away
 * a dependency we don't need its retained info anymore). Also we
 * avoid recording retained info for cases where it's unnecessary
 * (i.e., we know we have the authoritative information for an
 * entity).
 */
struct RetainedInfo {
  // Obtain the information about a given func or class, returning
  // nullptr if there is none.
  const InferredFuncInfo* get(const FuncInfo2&) const;
  const InferredClassInfo* get(const ClassInfo2&) const;

  // Record information about the given func or class.
  InferredFuncInfo& retain(const FuncInfo2&);
  InferredClassInfo& retain(const ClassInfo2&);

  // Drop the old retained info, and make the info from retain() calls
  // be the current state. This must be called before the information
  // is serialized.
  void flip();

  bool empty() const { return !state; }

  template <typename SerDe> void serde(SerDe&);
private:
  struct FKey {
    SString cls;
    SString func;

    bool operator<(const FKey& o) const {
      assertx(func);
      assertx(o.func);
      if (!cls) {
        return o.cls || string_data_lt_func{}(func, o.func);
      } else if (!o.cls) {
        return false;
      } else if (string_data_lt_type{}(cls, o.cls)) {
        return true;
      } else if (string_data_lt_type{}(o.cls, cls)) {
        return false;
      } else {
        return string_data_lt_func{}(func, o.func);
      }
    }

    template <typename SerDe> void serde(SerDe& sd) { sd(cls)(func); }
  };

  struct Hasher {
    size_t operator()(const FKey& k) const {
      return folly::hash::hash_combine(
        k.cls ? k.cls->hash() : 0,
        pointer_hash<StringData>{}(k.func)
      );
    }
  };

  struct Equals {
    bool operator()(const FKey& k1, const FKey& k2) const {
      assertx(k1.func);
      assertx(k2.func);
      if (!k1.cls) {
        return !k2.cls && (k1.func == k2.func);
      } else if (!k2.cls) {
        return false;
      } else if (!k1.cls->tsame(k2.cls)) {
        return false;
      } else {
        return k1.func == k2.func;
      }
    }
  };

  using FMap = hphp_fast_map<FKey, InferredFuncInfo, Hasher, Equals>;
  using CMap = TSStringToOneT<InferredClassInfo>;

  static FKey makeKey(const FuncInfo2&);

  struct State {
    FMap funcCurrent;
    FMap funcNext;
    CMap clsCurrent;
    CMap clsNext;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(funcCurrent, std::less<>{})
        (clsCurrent, std::less<>{})
        ; // Next intentionally not serialized
    }
  };
  std::unique_ptr<State> state;
};

//////////////////////////////////////////////////////////////////////

/*
 * Currently inferred information about a PHP function.
 *
 * Nothing in this structure can ever be untrue.  The way the
 * algorithm works, whatever is in here must be factual (even if it is
 * not complete information), because we may deduce other facts based
 * on it.
 */
struct res::Func::FuncInfo {
  const php::Func* func = nullptr;
  /*
   * The best-known return type of the function, if we have any
   * information.  May be TBottom if the function is known to never
   * return (e.g. always throws).
   */
  Type returnTy = TInitCell;

  /*
   * If the function always returns the same parameter, this will be
   * set to its id; otherwise it will be NoLocalId.
   */
  LocalId retParam{NoLocalId};

  /*
   * The number of times we've refined returnTy.
   */
  uint32_t returnRefinements{0};

  /*
   * Whether the function is effectFree.
   */
  bool effectFree{false};

  /*
   * Whether an async invocation can suspend before producing its result.
   */
  bool canSuspend{true};

  /*
   * Bitset representing which parameters definitely don't affect the
   * result of the function, assuming it produces one. Note that
   * the parameter type verification does not count as a use in this context.
   */
  std::bitset<64> unusedParams;

  /*
   * List of all func families this function belongs to.
   */
  CompactVector<FuncFamily*> families;
};

/*
 * Currently inferred information about a Hack function.
 *
 * Nothing in this structure can ever be untrue. The way the algorithm
 * works, whatever is in here must be factual (even if it is not
 * complete information), because we may deduce other facts based on
 * it.
 *
 * This class mirrors the FuncInfo struct, but is produced and used by
 * remote workers. As needed, this struct will gain more and more of
 * FuncInfo's fields (but stored in a more remote worker friendly
 * way). Local calculations will continue to use FuncInfo. Once
 * everything is converted to use remote workers, this struct will
 * subsume FuncInfo entirely (and be renamed).
 */
struct FuncInfo2 {
  /*
   * Name of this function. If this is a top level function, this will
   * be an unique identifier. For methods, it will just be the method
   * name.
   */
  SString name;

  /*
   * The php::Func representing this function. This field is not
   * serialized. If you wish to make use of it, it must be fixed up
   * manually after deserialization.
   */
  const php::Func* func = nullptr;

  /*
   * Inferred information about this func
   */
  InferredFuncInfo inferred;

  /*
   * Retained information about other entities which have contributed
   * to this func's inferred information.
   */
  RetainedInfo retained;

  /*
   * If we utilize a ClassGraph while resolving types, we store it
   * here. This ensures that that ClassGraph will always be available
   * again. This is only used for top-level functions. If this
   * function is a method, it will instead be stored in the
   * ClassInfo2.
   *
   * This is wrapped in a std::unique_ptr because needing this for a
   * function is very rare and we want to avoid making FuncInfo2 any
   * larger than necessary. It also helps solve a circular dependency
   * between the types (since std::unique_ptr does not require a
   * complete type at declaration).
   */
  std::unique_ptr<AuxClassGraphs> auxClassGraphs;

  template <typename SerDe> void serde(SerDe&);
};

//////////////////////////////////////////////////////////////////////

/*
 * FuncInfos2 for the methods of a class which does not have a
 * ClassInfo2 (because it's uninstantiable). Even if a class doesn't
 * have a ClassInfo2, we might still need FuncInfo2 for it's
 * methods. These are stored in here.
 */
struct MethodsWithoutCInfo {
  SString cls;
  // Same order as the methods vector on the associated php::Class.
  CompactVector<std::unique_ptr<FuncInfo2>> finfos;
  // __invoke methods on any closures declared in this class. Same
  // order as closures vector on the associated php::Class.
  CompactVector<std::unique_ptr<FuncInfo2>> closureInvokes;
  template <typename SerDe> void serde(SerDe& sd) {
    sd(cls)
      (finfos)
      (closureInvokes)
      ;
  }
};

//////////////////////////////////////////////////////////////////////

template <typename SerDe> void InferredFuncInfo::serde(SerDe& sd) {
  ScopedStringDataIndexer _;
  sd(returnTy)
    (retParam)
    (returnRefinements)
    (effectFree)
    (canSuspend)
    (unusedParams)
    ;
}

//////////////////////////////////////////////////////////////////////

template <typename SerDe> void InferredClassInfo::serde(SerDe& sd) {
  ScopedStringDataIndexer _;
  sd(clsConstantInfo, string_data_lt{})
    (useVars)
    (privateProps)
    (privateStatics)
    ;
}

//////////////////////////////////////////////////////////////////////

using FuncFamily       = res::Func::FuncFamily;
using FuncInfo         = res::Func::FuncInfo;

//////////////////////////////////////////////////////////////////////

/*
 * Sometimes function resolution can't determine which function
 * something will call, but can restrict it to a family of functions.
 *
 * For example, if you want to call an abstract function on a base
 * class with all unique derived classes, we will resolve the function
 * to a FuncFamily that contains references to all the possible
 * overriding-functions.
 *
 * In general, a FuncFamily can contain functions which are used by a
 * regular class or not. In some contexts, we only care about the
 * subset which are used by a regular class, and in some contexts we
 * care about them all. To save memory, we use a single FuncFamily for
 * both cases. The users of the FuncFamily must skip over which funcs
 * it does not care about.
 *
 * Since we cache information related to the func list, if the "all"
 * case and the "regular-only" case are potentially different, we
 * allocated space for both possibilities. If we determine they'll
 * always be the same, we do not. For example, if the possible func
 * list only contains methods on regular classes, the distinction is
 * irrelevant.
 */
struct res::Func::FuncFamily {
  // A PossibleFunc is a php::Func* with an additional bit that
  // indicates whether that func is present on a regular class or
  // not. This lets us skip over that func if we only care about the
  // regular subset of the list.
  struct PossibleFunc {
    PossibleFunc(const php::Func* f, bool r) : m_func{r, f} {}
    const php::Func* ptr() const { return m_func.ptr(); }
    bool inRegular() const { return (bool)m_func.tag(); }
    bool operator==(const PossibleFunc& o) const { return m_func == o.m_func; }
  private:
    CompactTaggedPtr<const php::Func, uint8_t> m_func;
  };
  using PFuncVec = CompactVector<PossibleFunc>;

  // We have a lot of FuncFamilies, and most of them have the same
  // "static" information (doesn't change as a result of
  // analysis). So, we store unique groups of static info separately
  // and FuncFamilies point to the same ones.
  struct StaticInfo {
    Optional<uint32_t> m_numInOut;
    Optional<RuntimeCoeffects> m_requiredCoeffects;
    Optional<CompactVector<CoeffectRule>> m_coeffectRules;
    PrepKindVec m_paramPreps;
    uint32_t m_minNonVariadicParams;
    uint32_t m_maxNonVariadicParams;
    TriBool m_isReadonlyReturn;
    TriBool m_isReadonlyThis;
    TriBool m_supportsAER;
    bool m_maybeReified : 1;
    bool m_maybeCaresAboutDynCalls : 1;
    bool m_maybeBuiltin : 1;
    bool m_mayHaveNamedParams : 1;

    bool operator==(const StaticInfo& o) const;
    size_t hash() const;
  };

  // State in the FuncFamily which might vary depending on whether
  // we're considering the regular subset or not.
  struct Info {
    LockFreeLazy<Index::ReturnType> m_returnTy;
    const StaticInfo* m_static{nullptr};
  };

  FuncFamily(PFuncVec&& v, bool add) : m_v{std::move(v)}
  { if (add) m_regular = std::make_unique<Info>(); }

  FuncFamily(FuncFamily&&) = delete;
  FuncFamily(const FuncFamily&) = delete;
  FuncFamily& operator=(FuncFamily&&) = delete;
  FuncFamily& operator=(const FuncFamily&) = delete;

  const PFuncVec& possibleFuncs() const {
    return m_v;
  }

  Info& infoFor(bool regularOnly) {
    if (regularOnly && m_regular) return *m_regular;
    return m_all;
  }
  const Info& infoFor(bool regularOnly) const {
    if (regularOnly && m_regular) return *m_regular;
    return m_all;
  }

  Info m_all;
  // Only allocated if we determined the distinction is relevant. If
  // this is nullptr, m_all can be used for both cases.
  std::unique_ptr<Info> m_regular;
  PFuncVec m_v;
};
//////////////////////////////////////////////////////////////////////

struct PFuncVecHasher {
  size_t operator()(const FuncFamily::PFuncVec& v) const {
    return folly::hash::hash_range(
      v.begin(),
      v.end(),
      0,
      [] (FuncFamily::PossibleFunc pf) {
        return hash_int64_pair(
          pointer_hash<const php::Func>{}(pf.ptr()),
          pf.inRegular()
        );
      }
    );
  }
};
struct FuncFamilyPtrHasher {
  using is_transparent = void;
  size_t operator()(const std::unique_ptr<FuncFamily>& ff) const {
    return PFuncVecHasher{}(ff->possibleFuncs());
  }
  size_t operator()(const FuncFamily::PFuncVec& pf) const {
    return PFuncVecHasher{}(pf);
  }
};
struct FuncFamilyPtrEquals {
  using is_transparent = void;
  bool operator()(const std::unique_ptr<FuncFamily>& a,
                  const std::unique_ptr<FuncFamily>& b) const {
    return a->possibleFuncs() == b->possibleFuncs();
  }
  bool operator()(const FuncFamily::PFuncVec& pf,
                  const std::unique_ptr<FuncFamily>& ff) const {
    return pf == ff->possibleFuncs();
  }
};

struct FFStaticInfoPtrHasher {
  using is_transparent = void;
  size_t operator()(const std::unique_ptr<FuncFamily::StaticInfo>& i) const {
    return i->hash();
  }
  size_t operator()(const FuncFamily::StaticInfo& i) const {
    return i.hash();
  }
};
struct FFStaticInfoPtrEquals {
  using is_transparent = void;
  bool operator()(const std::unique_ptr<FuncFamily::StaticInfo>& a,
                  const std::unique_ptr<FuncFamily::StaticInfo>& b) const {
    return *a == *b;
  }
  bool operator()(const FuncFamily::StaticInfo& a,
                  const std::unique_ptr<FuncFamily::StaticInfo>& b) const {
    return a == *b;
  }
};

//////////////////////////////////////////////////////////////////////

/*
 * Sometimes function resolution can't determine which exact function
 * something will call, but can restrict it to a family of functions.
 *
 * For example, if you want to call a function on a base class, we
 * will resolve the function to a func family that contains references
 * to all the possible overriding-functions.
 *
 * In general, a func family can contain functions which are used by a
 * regular class or not. In some contexts, we only care about the
 * subset which are used by a regular class, and in some contexts we
 * care about them all. To save memory, we use a single func family
 * for both cases. The users of the func family should only consult
 * the subset they care about.
 *
 * Besides the possible functions themselves, information in common
 * about the functions is cached. For example, return type. This
 * avoids having to iterate over potentially very large sets of
 * functions.
 *
 * This class mirrors the FuncFamily struct but is produced and used
 * by remote workers. Once everything is converted to use remote
 * workers, this struct will replace FuncFamily entirely (and be
 * renamed).
 */
struct FuncFamily2 {
  // Func families don't have any inherent name, but it's convenient
  // to have an unique id to refer to each one. We produce a SHA1 hash
  // of all of the methods in the func family.
  using Id = SHA1;

  Id m_id;
  // All methods in a func family should have the same name. However,
  // multiple func families may have the same name (so this is not an
  // unique identifier).
  SString m_name;
  // Methods used by a regular classes
  std::vector<MethRef> m_regular;
  // Methods used exclusively by non-regular classes, but as a private
  // method. In some situations, these are treated as if it was on
  // m_regular.
  std::vector<MethRef> m_nonRegularPrivate;
  // Methods used exclusively by non-regular classes
  std::vector<MethRef> m_nonRegular;

  // Information about the group of methods relevant to analysis which
  // doesn't change (hence "static").
  struct StaticInfo {
    Optional<uint32_t> m_numInOut;
    Optional<RuntimeCoeffects> m_requiredCoeffects;
    Optional<CompactVector<CoeffectRule>> m_coeffectRules;
    PrepKindVec m_paramPreps;
    uint32_t m_minNonVariadicParams;
    uint32_t m_maxNonVariadicParams;
    TriBool m_isReadonlyReturn;
    TriBool m_isReadonlyThis;
    TriBool m_supportsAER;
    bool m_maybeReified;
    bool m_maybeCaresAboutDynCalls;
    bool m_maybeBuiltin;
    bool m_mayHaveNamedParams;

    StaticInfo& operator|=(const StaticInfo& o) {
      if (m_numInOut != o.m_numInOut) {
        m_numInOut.reset();
      }
      if (m_requiredCoeffects != o.m_requiredCoeffects) {
        m_requiredCoeffects.reset();
      }
      if (m_coeffectRules != o.m_coeffectRules) {
        m_coeffectRules.reset();
      }

      if (o.m_paramPreps.size() > m_paramPreps.size()) {
        m_paramPreps.resize(
          o.m_paramPreps.size(),
          PrepKind{TriBool::No, TriBool::No}
        );
      }
      for (size_t i = 0; i < o.m_paramPreps.size(); ++i) {
        m_paramPreps[i].inOut |= o.m_paramPreps[i].inOut;
        m_paramPreps[i].readonly |= o.m_paramPreps[i].readonly;
      }
      for (size_t i = o.m_paramPreps.size(); i < m_paramPreps.size(); ++i) {
        m_paramPreps[i].inOut |= TriBool::No;
        m_paramPreps[i].readonly |= TriBool::No;
      }

      m_minNonVariadicParams =
        std::min(m_minNonVariadicParams, o.m_minNonVariadicParams);
      m_maxNonVariadicParams =
        std::max(m_maxNonVariadicParams, o.m_maxNonVariadicParams);
      m_isReadonlyReturn |= o.m_isReadonlyReturn;
      m_isReadonlyThis |= o.m_isReadonlyThis;
      m_supportsAER |= o.m_supportsAER;
      m_maybeReified |= o.m_maybeReified;
      m_maybeCaresAboutDynCalls |= o.m_maybeCaresAboutDynCalls;
      m_maybeBuiltin |= o.m_maybeBuiltin;
      m_mayHaveNamedParams |= o.m_mayHaveNamedParams;

      return *this;
    }

    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_numInOut)
        (m_requiredCoeffects)
        (m_coeffectRules)
        (m_paramPreps)
        (m_minNonVariadicParams)
        (m_maxNonVariadicParams)
        (m_isReadonlyReturn)
        (m_isReadonlyThis)
        (m_supportsAER)
        (m_maybeReified)
        (m_maybeCaresAboutDynCalls)
        (m_maybeBuiltin)
        (m_mayHaveNamedParams)
        ;
    }
  };
  Optional<StaticInfo> m_allStatic;
  Optional<StaticInfo> m_regularStatic;

  const StaticInfo& infoFor(bool regular) const {
    if (regular) {
      assertx(m_regularStatic.has_value());
      return *m_regularStatic;
    }
    return *m_allStatic;
  }

  template <typename SerDe> void serde(SerDe& sd) {
    sd(m_id)
      (m_name)
      (m_regular)
      (m_nonRegularPrivate)
      (m_nonRegular)
      (m_allStatic)
      (m_regularStatic)
      ;
  }
};

// Func families are (usually) very small, but we have a lot of
// them. To reduce remote worker overhead, we bundle func families
// together into one blob.
struct FuncFamilyGroup {
  std::vector<std::unique_ptr<FuncFamily2>> m_ffs;
  template <typename SerDe> void serde(SerDe& sd) {
    // Multiple func families may reuse the same class name, so we
    // want to de-dup strings.
    ScopedStringDataIndexer _;
    sd(m_ffs);
  }
};

//////////////////////////////////////////////////////////////////////

/*
 * A method family table entry in a compact format. Can represent a
 * FuncFamily, a single php::Func, or emptiness. This represents the
 * possible resolutions of a call to a method with same name. It also
 * stores whether the entry is "complete" or "incomplete". An
 * incomplete entry means the possible resolutions includes the
 * possibility of the method not existing. A complete entry guarantees
 * it has to be one of the methods. This is (right now) irrelevant for
 * FuncFamily, but matters for php::Func, as it determines whether you
 * can fold away the call (if it's incomplete, the call might fatal).
 *
 * We create a lot of these, so we use some trickery to keep it
 * pointer sized.
 */
struct FuncFamilyOrSingle {
  FuncFamilyOrSingle() : m_ptr{Type::Empty, nullptr} {}
  explicit FuncFamilyOrSingle(FuncFamily* ff, bool incomplete)
    : m_ptr{incomplete ? Type::FuncFamilyIncomplete : Type::FuncFamily, ff} {}
  FuncFamilyOrSingle(const php::Func* f, bool incomplete)
    : m_ptr{incomplete ? Type::SingleIncomplete : Type::Single, (void*)f} {}

  // If this represents a FuncFamily, return it (or nullptr
  // otherwise).
  FuncFamily* funcFamily() const {
    return
      (m_ptr.tag() == Type::FuncFamily ||
       m_ptr.tag() == Type::FuncFamilyIncomplete)
        ? (FuncFamily*)m_ptr.ptr()
        : nullptr;
  }

  // If this represents a single php::Func, return it (or nullptr
  // otherwise).
  const php::Func* func() const {
    return
      (m_ptr.tag() == Type::Single || m_ptr.tag() == Type::SingleIncomplete)
        ? (const php::Func*)m_ptr.ptr()
        : nullptr;
  }

  // Return true if this entry represents nothing at all (for example,
  // if the method is guaranteed to not exist).
  bool isEmpty() const { return m_ptr.tag() == Type::Empty; }

  // NB: empty entries are neither incomplete nor complete. Check
  // isEmpty() first if that matters.

  // Return true if this resolution includes the possibility of no
  // method.
  bool isIncomplete() const {
    return
      m_ptr.tag() == Type::FuncFamilyIncomplete ||
      m_ptr.tag() == Type::SingleIncomplete;
  }
  // Return true if the method would resolve to exactly one of the
  // possibilities.
  bool isComplete() const {
    return
      m_ptr.tag() == Type::FuncFamily ||
      m_ptr.tag() == Type::Single;
  }

private:
  enum class Type : uint8_t {
    Empty,
    FuncFamily,
    FuncFamilyIncomplete,
    Single,
    SingleIncomplete
  };
  CompactTaggedPtr<void, Type> m_ptr;
};

inline std::string show(const FuncFamilyOrSingle& fam) {
  if (auto const ff = fam.funcFamily()) {
    auto const f = ff->possibleFuncs().front().ptr();
    return fmt::format(
      "func-family {}::{}{}",
      f->cls->name->data(), f->name->data(),
      fam.isIncomplete() ? " (incomplete)" : ""
    );
  }
  if (auto const f = fam.func()) {
    return fmt::format(
      "func {}::{}{}",
      f->cls->name->data(), f->name->data(),
      fam.isIncomplete() ? " (incomplete)" : ""
    );
  }
  return "empty";
}

/*
 * A method family table entry. Each entry encodes the possible
 * resolutions of a method call on a particular class. The reason why
 * this isn't just a func family is because we don't want to create a
 * func family when there's only one possible method involved (this is
 * common and if we did we'd create way more func
 * families). Furthermore, we really want information for two
 * different resolutions. One resolution is when we're only
 * considering regular classes, and the other is when considering all
 * classes. One of these resolutions can correspond to a func family
 * and the other may not. This struct encodes all the possible cases
 * that can occur.
 */
struct FuncFamilyEntry {
  // The equivalent of FuncFamily::StaticInfo, but only relevant for a
  // single method (so doesn't have a FuncFamily where the StaticInfo
  // can live). This can be derived from the method directly, but by
  // storing it here, we don't need to send the actual methods to the
  // workers.
  struct MethMetadata {
    MethMetadata() : m_requiredCoeffects{RuntimeCoeffects::none()} {}

    PrepKindVec m_prepKinds;
    CompactVector<CoeffectRule> m_coeffectRules;
    uint32_t m_numInOut;
    uint32_t m_nonVariadicParams;
    RuntimeCoeffects m_requiredCoeffects;
    bool m_isReadonlyReturn : 1;
    bool m_isReadonlyThis : 1;
    bool m_supportsAER : 1;
    bool m_isReified : 1;
    bool m_caresAboutDyncalls : 1;
    bool m_builtin : 1;
    bool m_hasNamedParams : 1;

    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_prepKinds)
        (m_coeffectRules)
        (m_numInOut)
        (m_nonVariadicParams)
        (m_requiredCoeffects)
        ;
      SERDE_BITFIELD(m_isReadonlyReturn, sd);
      SERDE_BITFIELD(m_isReadonlyThis, sd);
      SERDE_BITFIELD(m_supportsAER, sd);
      SERDE_BITFIELD(m_isReified, sd);
      SERDE_BITFIELD(m_caresAboutDyncalls, sd);
      SERDE_BITFIELD(m_builtin, sd);
      SERDE_BITFIELD(m_hasNamedParams, sd);
    }
  };

  // Both "regular" and "all" resolutions map to a func family. This
  // must always be the same func family because the func family
  // stores the information necessary for both cases.
  struct BothFF {
    FuncFamily2::Id m_ff;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_ff);
    }
  };
  // The "all" resolution maps to a func family but the "regular"
  // resolution maps to a single method.
  struct FFAndSingle {
    FuncFamily2::Id m_ff;
    MethRef m_regular;
    // If true, m_regular is actually non-regular, but a private
    // method (which is sometimes treated as regular).
    bool m_nonRegularPrivate;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_ff)(m_regular)(m_nonRegularPrivate);
    }
  };
  // The "all" resolution maps to a func family but the "regular"
  // resolution maps to nothing (for example, there's no regular
  // classes with that method).
  struct FFAndNone {
    FuncFamily2::Id m_ff;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_ff);
    }
  };
  // Both the "all" and "regular" resolutions map to (the same) single
  // method.
  struct BothSingle {
    MethRef m_all;
    MethMetadata m_meta;
    // If true, m_all is actually non-regular, but a private method
    // (which is sometimes treated as regular).
    bool m_nonRegularPrivate;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_all)(m_meta)(m_nonRegularPrivate);
    }
  };
  // The "all" resolution maps to a single method but the "regular"
  // resolution maps to nothing.
  struct SingleAndNone {
    MethRef m_all;
    MethMetadata m_meta;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_all)(m_meta);
    }
  };
  // No resolutions at all.
  struct None {
    template <typename SerDe> void serde(SerDe&) {}
  };

  std::variant<
    BothFF, FFAndSingle, FFAndNone, BothSingle, SingleAndNone, None
  > m_meths{None{}};
  // A resolution is "incomplete" if there's a subclass which does not
  // contain any method with that name (not even inheriting it). If a
  // resolution is incomplete, it means besides the set of resolved
  // methods, the call might also error due to missing method. This
  // distinction is only important in a few limited circumstances.
  bool m_allIncomplete{true};
  bool m_regularIncomplete{true};
  // Whether any method in the resolution overrides a private
  // method. This is only of interest when building func families.
  bool m_privateAncestor{false};

  template <typename SerDe> void serde(SerDe& sd) {
    if constexpr (SerDe::deserializing) {
      m_meths = [&] () -> decltype(m_meths) {
        uint8_t tag;
        sd(tag);
        switch (tag) {
          case 0: return sd.template make<BothFF>();
          case 1: return sd.template make<FFAndSingle>();
          case 2: return sd.template make<FFAndNone>();
          case 3: return sd.template make<BothSingle>();
          case 4: return sd.template make<SingleAndNone>();
          case 5: return sd.template make<None>();
          default: always_assert(false);
        }
      }();
    } else {
      match(
        m_meths,
        [&] (const BothFF& e)        { sd(uint8_t(0))(e); },
        [&] (const FFAndSingle& e)   { sd(uint8_t(1))(e); },
        [&] (const FFAndNone& e)     { sd(uint8_t(2))(e); },
        [&] (const BothSingle& e)    { sd(uint8_t(3))(e); },
        [&] (const SingleAndNone& e) { sd(uint8_t(4))(e); },
        [&] (const None& e)          { sd(uint8_t(5))(e); }
      );
    }

    sd(m_allIncomplete)
       (m_regularIncomplete)
       (m_privateAncestor)
      ;
  }
};

//////////////////////////////////////////////////////////////////////

struct Index::IndexData {
  explicit IndexData(Index* index);
  IndexData(const IndexData&) = delete;
  IndexData& operator=(const IndexData&) = delete;

  Index* m_index;

  bool frozen{false};
  bool ever_frozen{false};

  // If non-nullptr, log information about each pass into it.
  StructuredLogEntry* sample;

  // Async state:
  std::unique_ptr<TicketExecutor> executor;
  std::unique_ptr<extern_worker::Client> client;
  DisposeCallback disposeClient;

  // Global configeration, stored in extern-worker.
  std::unique_ptr<CoroAsyncValue<extern_worker::Ref<Config>>> configRef;

  // Maps unit/class/func name to the extern-worker ref representing
  // php::Program data for that. Any associated bytecode is stored
  // separately.
  SStringToOneT<UniquePtrRef<php::Unit>>   unitRefs;
  TSStringToOneT<UniquePtrRef<php::Class>> classRefs;
  FSStringToOneT<UniquePtrRef<php::Func>>  funcRefs;

  // Maps class name to the extern-worker ref representing the class's
  // associated ClassInfo2. Only has entries for instantiable classes.
  TSStringToOneT<UniquePtrRef<ClassInfo2>> classInfoRefs;

  // Maps func name (global functions, not methods) to the
  // extern-worked ref representing the func's associated
  // FuncInfo2. The FuncInfo2 for methods are stored in their parent
  // ClassInfo2.
  FSStringToOneT<UniquePtrRef<FuncInfo2>> funcInfoRefs;

  // Maps class/func names to the extern-worker ref representing the
  // bytecode for that class or (global) function. The bytecode of all
  // of a class' methods are stored together.
  TSStringToOneT<UniquePtrRef<php::ClassBytecode>> classBytecodeRefs;
  FSStringToOneT<UniquePtrRef<php::FuncBytecode>> funcBytecodeRefs;

  // Uninstantiable classes do not have ClassInfo2s, but their methods
  // still have FuncInfo2s. Since we don't have a ClassInfo2 to store
  // them on, we do it separately.
  TSStringToOneT<UniquePtrRef<MethodsWithoutCInfo>> uninstantiableClsMethRefs;

  // Func family entries representing all methods with a particular
  // name.
  SStringToOneT<FuncFamilyEntry> nameOnlyMethodFamilies;

  // Maps func-family ids to the func family group which contains the
  // func family with that id.
  hphp_fast_map<
    FuncFamily2::Id,
    extern_worker::Ref<FuncFamilyGroup>
  > funcFamilyRefs;

  // Maps of functions and classes to the names of closures defined
  // within.
  TSStringToOneT<TSStringSet> classToClosures;
  FSStringToOneT<TSStringSet> funcToClosures;

  // Maps a closure to it's declaring class or function.
  TSStringToOneT<LSString> closureToClass;
  TSStringToOneT<LSString> closureToFunc;

  // Maps entities to the unit they were declared in.
  TSStringToOneT<LSString> classToUnit;
  FSStringToOneT<LSString> funcToUnit;
  TSStringToOneT<LSString> typeAliasToUnit;
  // If bool is true, then the constant is "dynamic" and has an
  // associated 86cinit function.
  SStringToOneT<std::pair<LSString, bool>> constantToUnit;

  // Maps a class to the classes which it has inherited class
  // constants from.
  TSStringToOneT<TSStringSet> classToCnsBases;

  // Maps an unit to it's predeps, whether just in cinits or
  // everywhere.
  SStringToOneT<SStringSet> unitCInitPredeps;
  SStringToOneT<SStringSet> unitPredeps;

  SStringToOneT<UniquePtrRef<ClassBundle>> bundleRefs;

  // Maps entities to the bundle they belong to.
  TSStringToOneT<LSString> classToBundle;
  FSStringToOneT<LSString> funcToBundle;
  SStringToOneT<LSString> unitToBundle;

  // All the units that have type-aliases within them.
  SStringSet unitsWithTypeAliases;
  // All classes which should be analyzed (all classes except closures
  // declared within another class).
  TSStringSet allClassesToAnalyze;
  // All top-level functions
  FSStringSet allFuncs;
  // All units
  SStringSet allUnits;

  // Maps a class to any methods which must be analyzed as part of
  // that class.
  TSStringToOneT<MethRefSet> extraMethods;

  // Maps an unit to all the originalUnit fields of funcs in that
  // unit.
  SStringToOneT<SStringSet> unitToOriginalUnits;

  std::unique_ptr<php::Program> program;

  TSStringToOneT<php::Class*>      classes;
  FSStringToOneT<php::Func*>       funcs;
  TSStringToOneT<php::TypeAlias*>  typeAliases;
  TSStringToOneT<php::Class*>      enums;
  SStringToOneT<php::Constant*>    constants;
  SStringToOneT<php::Module*>      modules;
  SStringToOneT<php::Unit*>        units;

  /*
   * Func families representing methods with a particular name (across
   * all classes).
   */
  struct MethodFamilyEntry {
    FuncFamilyOrSingle m_all;
    FuncFamilyOrSingle m_regular;
  };
  SStringToOneT<MethodFamilyEntry> methodFamilies;

  hphp_fast_map<
    const php::Class*,
    hphp_fast_set<const php::Func*>
  > classExtraMethodMap;

  /*
   * Map from each class name to ClassInfo objects if one exists.
   *
   * It may not exists if we would fatal when defining the class. That could
   * happen for if the inheritance is bad or __Sealed or other things.
   */
  TSStringToOneT<ClassInfo*> classInfo;

  /*
   * All the ClassInfos, stored in no particular order.
   */
  std::vector<std::unique_ptr<ClassInfo>> allClassInfos;

  std::vector<FuncInfo> funcInfo;
  std::atomic<uint32_t> nextFuncId{};

  // Private instance and static property types are stored separately
  // from ClassInfo, because you don't need to resolve a class to get
  // at them.
  hphp_hash_map<
    const php::Class*,
    PropState
  > privatePropInfo;
  hphp_hash_map<
    const php::Class*,
    PropState
  > privateStaticPropInfo;

  /*
   * Public static property information:
   */

  // If this is true, we've seen mutations to public static
  // properties. Once this is true, it's no longer legal to report a
  // pessimistic static property set (unknown class and
  // property). Doing so is a monotonicity violation.
  bool seenPublicSPropMutations{false};

  // The set of gathered public static property mutations for each function. The
  // inferred types for the public static properties is the union of all these
  // mutations. If a function is not analyzed in a particular analysis round,
  // its mutations are left unchanged from the previous round.
  folly_concurrent_hash_map_simd<
    const php::Func*,
    PublicSPropMutations,
    pointer_hash<const php::Func>> publicSPropMutations;

  // All FuncFamilies. These are stored globally so we can avoid
  // generating duplicates.
  folly_concurrent_hash_map_simd<
    std::unique_ptr<FuncFamily>,
    bool,
    FuncFamilyPtrHasher,
    FuncFamilyPtrEquals
  > funcFamilies;

  folly_concurrent_hash_map_simd<
    std::unique_ptr<FuncFamily::StaticInfo>,
    bool,
    FFStaticInfoPtrHasher,
    FFStaticInfoPtrEquals
  > funcFamilyStaticInfos;

  /*
   * Map from interfaces to their assigned vtable slots, computed in
   * compute_iface_vtables().
   */
  TSStringToOneT<Slot> ifaceSlotMap;

  hphp_hash_map<
    const php::Class*,
    CompactVector<Type>
  > closureUseVars;

  // Key for clsConstLookupCache: the class, the constant name, and
  // whether non-regular subclasses are included.
  struct ClsConstLookupKey {
    const php::Class* cls;
    SString name;
    bool nonRegular;
  };
  struct ClsConstLookupKeyHasher {
    size_t operator()(const ClsConstLookupKey& k) const {
      return folly::hash::hash_combine(
        pointer_hash<php::Class>{}(k.cls),
        pointer_hash<StringData>{}(k.name),
        k.nonRegular
      );
    }
  };
  struct ClsConstLookupKeyEquals {
    bool operator()(const ClsConstLookupKey& a,
                    const ClsConstLookupKey& b) const {
      return a.cls == b.cls && a.name == b.name &&
        a.nonRegular == b.nonRegular;
    }
  };

  // Cache for lookup_class_constant
  folly_concurrent_hash_map_simd<
    ClsConstLookupKey,
    ClsConstLookupResult,
    ClsConstLookupKeyHasher,
    ClsConstLookupKeyEquals
  > clsConstLookupCache;

  bool useClassDependencies{};
  bool constantAnalysis{};
  DepMap dependencyMap;

  /*
   * Id of the active Index::DependencyBatch (0 if none), and its
   * per-thread buffers of dependencies not yet merged into
   * dependencyMap.
   */
  std::atomic<uint64_t> activeDependencyBatch{0};
  std::mutex pendingDepsLock;
  std::vector<std::unique_ptr<PendingDeps>> pendingDeps;

  /*
   * If a function is effect-free when called with a particular set of
   * literal arguments, and produces a literal result, there will be
   * an entry here representing the type.
   *
   * The map isn't just an optimization; we can't call
   * analyze_func_inline during the optimization phase, because the
   * bytecode could be modified while we do so.
   */
  ContextRetTyMap foldableReturnTypeMap;

  /*
   * Call-context sensitive return types are cached here.  This is not
   * an optimization.
   *
   * The reason we need to retain this information about the
   * calling-context-sensitive return types is that once the Index is
   * frozen (during the final optimization pass), calls to
   * lookup_return_type with a CallContext can't look at the bytecode
   * bodies of functions other than the calling function.  So we need
   * to know what we determined the last time we were allowed to do
   * that so we can return it again.
   */
  ContextRetTyMap contextualReturnTypes{};
};

//////////////////////////////////////////////////////////////////////

/*
 * Each ClassInfo has a table of public static properties with these entries.
 */
struct PublicSPropEntry {
  Type inferredType{TInitCell};
  uint32_t refinements{0};
  bool everModified{true};
};

//////////////////////////////////////////////////////////////////////
/*
 * Entries in the ClassInfo method table need to track some additional
 * information.
 *
 * The reason for this is that we need to record attributes of the
 * class hierarchy.
 *
 * We store a lot of these, so we go to some effort to keep it as
 * small as possible.
 */
struct MethTabEntry {
  MethTabEntry()
    : MethTabEntry{MethRef{}, Attr{}} {}
  explicit MethTabEntry(const php::Func& f)
    : MethTabEntry{MethRef{f}, f.attrs} {}
  MethTabEntry(const php::Func& f, Attr a)
    : MethTabEntry{MethRef{f}, a} {}
  MethTabEntry(MethRef meth, Attr a)
    : cls{meth.cls}
    , idx{packIdx(meth.idx)}
    , m_topLevel{true}
    , attrs{a} {}

  MethRef meth() const {
    return MethRef{cls, idx == kNoIdx ? kNoMethIdx : idx};
  }
  void setMeth(MethRef m) {
    cls = m.cls;
    idx = packIdx(m.idx);
  }

  // There's a private method further up the class hierarchy with the
  // same name.
  bool hasPrivateAncestor() const { return m_hasPrivateAncestor; }
  // This method came from the ClassInfo that owns the MethTabEntry,
  // or one of its used traits.
  bool topLevel() const { return m_topLevel; }
  // This method isn't overridden by methods in any regular classes.
  bool noOverrideRegular() const { return m_noOverrideRegular; }
  // First appearance of a method with this name in the hierarchy.
  bool firstName() const { return m_firstName; }

  void setHasPrivateAncestor() { m_hasPrivateAncestor = true; }
  void setTopLevel() { m_topLevel = true; }
  void setNoOverrideRegular() { m_noOverrideRegular = true; }
  void setFirstName() { m_firstName = true; }

  void clearHasPrivateAncestor() { m_hasPrivateAncestor = false; }
  void clearTopLevel() { m_topLevel = false; }
  void clearNoOverrideRegular() { m_noOverrideRegular = false; }
  void clearFirstName() { m_firstName = false; }

private:
  static constexpr uint32_t kNoMethIdx = std::numeric_limits<uint32_t>::max();
  // MethRef's "no index" value doesn't fit in the 28-bit index, so
  // it's stored as this instead.
  static constexpr uint32_t kNoIdx = (1u << 28) - 1;

  static uint32_t packIdx(uint32_t i) {
    if (i == kNoMethIdx) return kNoIdx;
    always_assert(i < kNoIdx);
    return i;
  }

  // Logically, a MethTabEntry stores a MethRef. However doing so
  // makes the MethTabEntry larger, due to alignment. So instead we
  // store the MethRef fields separately, which lets the flags share
  // the index's 32 bits.
  LSString cls;
  uint32_t idx : 28;
  bool m_hasPrivateAncestor : 1 = false;
  bool m_topLevel : 1 = false;
  bool m_noOverrideRegular : 1 = false;
  bool m_firstName : 1 = false;

public:
  // A method could be imported from a trait, and its attributes
  // changed.
  Attr attrs;

  template <typename SerDe> void serde(SerDe& sd) {
    sd(cls)(attrs);
    SERDE_BITFIELD(idx, sd);
    SERDE_BITFIELD(m_hasPrivateAncestor, sd);
    SERDE_BITFIELD(m_topLevel, sd);
    SERDE_BITFIELD(m_noOverrideRegular, sd);
    SERDE_BITFIELD(m_firstName, sd);
  }
};

// Don't indeliberably make this larger
static_assert(CheckSize<MethTabEntry, 12>(), "");

//////////////////////////////////////////////////////////////////////

// Stores information about declarations of properties. Using this, a
// class can find the parent class the property is inherited from,
// as well as any possible subclasses which have redeclarations.
struct PropDeclInfo {
  // The class that declares this prop (if any)
  SString decl{nullptr};
  // Subclasses that also declare/override this prop
  TSStringSet subDecls;

  template <typename SerDe> void serde(SerDe& sd) {
    sd(decl)
      (subDecls, string_data_lt_type{})
      ;
  }
};

/*
 * For a given class (non-type) constant, information about the
 * constant and any redeclarations in subclasses. ClassInfo2 will have
 * an entry for every constant declared on the class (or inherited
 * from parent). It may have entries for constants which are not known
 * to the class. This represents a constant declared solely in a
 * subclass. In this case, the presence of an entry is to indicate the
 * constant may exist (as opposed to definitely not existing).
 *
 * This exists to avoid having to visit all subclasses to resolve the
 * type (which can be expensive).
 */
struct ClsCnsSubInfo {
  // Union of possible ClsConstLookupResults (non-dynamic) which can
  // result from looking up this constant.
  ClsConstLookupResult result;
  // Subclasses which have a dynamic initialization of this constant.
  SStringSet dynamic;

  ClsCnsSubInfo& operator|=(const ClsCnsSubInfo& o) {
    result |= o.result;
    dynamic.insert(begin(o.dynamic), end(o.dynamic));
    if (result.ty.is(BInitCell) &&
        result.found == TriBool::Maybe &&
        result.mightThrow) {
      dynamic.clear();
    }
    return *this;
  }

  bool isMissing() const { return result.found == TriBool::No; }

  static ClsCnsSubInfo missing() {
    return ClsCnsSubInfo{
      ClsConstLookupResult{ TBottom, TriBool::No, false }
    };
  }

  static ClsCnsSubInfo conservative() {
    return ClsCnsSubInfo{
      ClsConstLookupResult{ TInitCell, TriBool::Maybe, true }
    };
  }

  static ClsCnsSubInfo fromCns(const php::Class& cls, const php::Const& cns) {
    using C = ClsCnsSubInfo;
    using R = ClsConstLookupResult;
    if (!cns.val.has_value() || cns.kind != ConstModifierFlags::Kind::Value) {
      return missing();
    }
    if (type(*cns.val) != KindOfUninit) {
      auto const mightThrow = bool(cls.attrs & AttrInternal);
      return C{ R{ from_cell(*cns.val), TriBool::Yes, mightThrow }};
    }
    C c{ R{ TBottom, TriBool::Yes, true }};
    c.dynamic.emplace(cls.name);
    return c;
  }

  template <typename SerDe> void serde(SerDe& sd) {
    sd(result)
      (dynamic, string_data_lt{})
      ;
  }
};

//////////////////////////////////////////////////////////////////////

/*
 * Known information about an instantiatiable class.
 */
struct ClassInfo {
  /*
   * A pointer to the underlying php::Class that we're storing
   * information about.
   */
  const php::Class* cls = nullptr;

  /*
   * The info for the parent of this Class.
   */
  ClassInfo* parent = nullptr;

  struct ConstIndex {
    const php::Const& operator*() const {
      return cls->constants[idx];
    }
    const php::Const* operator->() const {
      return get();
    }
    const php::Const* get() const {
      return &cls->constants[idx];
    }
    const php::Class* cls;
    uint32_t idx;
  };

  /*
   * A (case-sensitive) map from class constant name to the php::Class* and
   * index into the constants vector that it came from. This map is flattened
   * across the inheritance hierarchy. Use a vector_map for stable iteration.
   */
  hphp_vector_map<SString, ConstIndex> clsConstants;

  /*
   * Inferred class constant types for the constants declared on this
   * class. The order mirrors the order in the php::Class constants
   * vector. If the vector is smaller than a constant's index, that
   * constant's type is implicitly TInitCell.
   */
  CompactVector<ClsConstInfo> clsConstTypes;

  /*
   * The traits used by this class, which *haven't* been flattened
   * into it. If the class is AttrNoExpandTrait, this will always be
   * empty.
   */
  CompactVector<const ClassInfo*> usedTraits;

  /*
   * A list of extra properties supplied by this class's used traits.
   */
  CompactVector<php::Prop> traitProps;

  /*
   * A (case-sensitive) map from class method names to the php::Func
   * associated with it. This map is flattened across the inheritance
   * hierarchy. There's a lot of these, so we use a sorted_vector_map
   * to minimize wasted space.
   */
  folly::sorted_vector_map<LSString, MethTabEntry> methods;

  /*
   * A (case-sensitive) map from class method names to associated
   * FuncFamilyOrSingle objects that represent the set of
   * possibly-overriding methods.
   *
   * In addition to the set of methods, a bit is also set indicating
   * whether the set of "complete" or not. A complete set means the
   * ultimate method will definitely be one in the set. An incomplete
   * set means that the ultimate method will either be one in the set,
   * or won't resolve to anything (a missing function).
   *
   * We do not encode "special" methods in these, as their semantics
   * are special and it's not useful.
   *
   * For every method present in this ClassInfo's method table, there
   * will be an entry in methodFamilies. For regular classes, this
   * suffices for looking up information for both all subclasses and
   * the regular subset. For non-regular classes, the results for
   * "all" and the regular subset may differ. In that case, there is a
   * separate "aux" table containing the results for the regular
   * subset. If there is no associated entry in the aux table, the
   * result is the same as the entry in the normal table (this is a
   * common case and saves on memory). For regular classes the aux
   * table is always empty.
   *
   * If a method is marked as AttrNoOverride, it will not have an
   * entry in these maps. If a method is marked as noOverrideRegular,
   * it will not have an entry in the aux map (if it would have
   * otherwise). In either case, the resolved method is assumed to be
   * the same method in this ClassInfo's method table.
   *
   * The above is true for all class types. For abstract classes and
   * interfaces, however, there may be more entries here than present
   * in the methods table. These correspond to methods implemented by
   * *all* regular subclasses of the abstract class/interface. For
   * that reason, they will only be present in the regular variant of
   * the map. This is needed to preserve monotonicity (see comment in
   * BuildSubclassListJob::process_roots).
   */
  folly::sorted_vector_map<SString, FuncFamilyOrSingle> methodFamilies;
  folly::sorted_vector_map<SString, FuncFamilyOrSingle> methodFamiliesAux;

  ClassGraph classGraph;

  /*
   * Property types for public static properties, declared on this exact class
   * (i.e. not flattened in the hierarchy).
   */
  SStringToOneT<PublicSPropEntry> publicStaticProps;

  /*
   * Flags to track if this class is mocked, or if any of its derived classes
   * are mocked.
   */
  bool isMocked{false};
  bool isSubMocked{false};

  /*
   * Track if this class has a property which might redeclare a property in a
   * parent class with an inequivalent type-hint.
   */
  bool hasBadRedeclareProp{true};

  /*
   * Track if this class has any properties with initial values that might
   * violate their type-hints.
   */
  bool hasBadInitialPropValues{true};

  /*
   * Track if this class has any const props (including inherited ones).
   */
  bool hasConstProp{false};

  /*
   * Track if any derived classes (including this one) have any const props.
   */
  bool subHasConstProp{false};

  /*
   * Track if this class has a reified parent.
   */
  bool hasReifiedParent{false};
};

//////////////////////////////////////////////////////////////////////

/*
 * Known information about an instantiable class.
 *
 * This class mirrors the ClassInfo struct, but is produced and used
 * by remote workers. As needed, this struct will gain more and more
 * of ClassInfo's fields (but stored in a more remote worker friendly
 * way). Local calculations will continue to use ClassInfo. Once
 * everything is converted to use remote workers, this struct will
 * subsume ClassInfo entirely (and be renamed).
 */
struct ClassInfo2 {
  /*
   * The name of the underlying php::Class that this ClassInfo
   * represents.
   */
  LSString name{nullptr};

  /*
   * The name of the parent of this class (or nullptr if none).
   */
  LSString parent{nullptr};

  /*
   * php::Class associated with this ClassInfo. Must be set manually
   * when needed.
   */
  const php::Class* cls{nullptr};

  /*
   * A (case-sensitive) map from class constant name to the ConstIndex
   * representing the constant. This map is flattened across the
   * inheritance hierarchy.
   */
  struct ConstIndexAndKind {
    ConstIndex idx;
    // Store the kind here as well, so we don't need to potentially
    // find another class to determine it.
    ConstModifierFlags::Kind kind;
    template <typename SerDe> void serde(SerDe& sd) {
      sd(idx)(kind);
    }
  };
  SStringToOneT<ConstIndexAndKind> clsConstants;

  // Metadata tracking where a property is declared across the class
  // hierarchy. For a given property, this allows one to identify all
  // relevant declaring classes without walking entire hierarchies,
  // which is expensive.
  //
  // If there's no entry in the map, the prop cannot be present. If
  // there's an entry, but decl and subDecls are empty, it means the
  // prop isn't declared on this class (or parents), but at least one
  // subclass does. We are pessimistic in that case. This saves space
  // in the table and such accesses shouldn't type-check anyways.
  SStringToOneT<PropDeclInfo> propDeclInfo;

  // For a class constant access like Foo::CNS, information about CNS
  // which can be used to infer its type (without visiting all
  // subclasses). The absence of an entry means CNS definitely doesn't
  // exist. If CNS is not declared on this class (or parents), but is
  // declared in a subclass, it will still have an entry here.
  SStringToOneT<ClsCnsSubInfo> cnsSubInfo;

  /*
   * Inferred information about this class
   */
  InferredClassInfo inferred;

  /*
   * A list of extra properties supplied by this class's used traits.
   */
  CompactVector<php::Prop> traitProps;

  /*
   * A (case-sensitive) map from class method names to the
   * MethTabEntry associated with it. This map is flattened across the
   * inheritance hierarchy. MethTabEntry represents the php::Func,
   * along with some metadata specific to the method on this specific
   * class.
   */
  SStringToOneT<MethTabEntry> methods;

  /*
   * In most situations, methods are inherited from a parent class, so
   * if a class declares a method, all of its subclasses are
   * guaranteed to possess it. An exception to this is with
   * interfaces, whose methods are not inherited.
   *
   * However, when building func-families and other method data, its
   * useful to know all of the methods declared by all parents of a
   * class. Most of those methods will be on the method table for this
   * ClassInfo, but if any aren't, they'll be added to this set.
   */
  SStringSet missingMethods;

  /*
   * ClassGraph representing this class. This ClassGraph is guaranteed
   * to have hasCompleteChildren() be true (except if this is the
   * Closure base class).
   */
  ClassGraph classGraph;

  /*
   * Set of "extra" methods for this class. These are methods which
   * aren't formally part of this class, but must be analyzed along
   * with the class' methods. Examples are unflattened trait methods,
   * and the invoke methods of their associated closures.
   */
  MethRefSet extraMethods;

  /*
   * A vector of the closures class-infos declared in this class. Such
   * closures are stored in their declaring class, not as a top-level
   * class.
   */
  CompactVector<std::unique_ptr<ClassInfo2>> closures;

  /*
   * A (case-sensitive) map from method names to associated
   * FuncFamilyEntry objects that represent the set of
   * possibly-overriding methods.
   *
   * We do not encode "special" methods in these, as their semantics
   * are special and it's not useful.
   *
   * For every method present in this ClassInfo's method table, there
   * will be an entry in methodFamilies (unless if AttrNoOverride, see
   * below). The FuncFamilyEntry will provide the set of
   * possibly-overriding methods, for both the regular class subset
   * and all classes.
   *
   * If a method is marked as AttrNoOverride, it will not have an
   * entry in this map. The resolved method is assumed to be the same
   * method in this ClassInfo's method table. If a method is marked as
   * noOverrideRegular, it will have an entry in this map, but can be
   * treated as AttrNoOverride if you're only considering regular
   * classes.
   *
   * There may be more entries in methodFamilies than in the
   * ClassInfo's method table. For classes which aren't abstract and
   * aren't interfaces, this is an artifact of how the table is
   * created and can be ignored. For abstract classes and interfaces,
   * however, these extra entries correspond to methods implemented by
   * *all* regular subclasses of the abstract class/interface. In this
   * situation, only the data in the FuncFamilyEntry corresponding to
   * the regular subset is meaningful. This is needed to preserve
   * monotonicity (see comment in
   * BuildSubclassListJob::process_roots).
   */
  SStringToOneT<FuncFamilyEntry> methodFamilies;

  /*
   * FuncInfo2s for the methods declared on this class (not
   * flattened). This is in the same order as the methods vector on
   * the associated php::Class.
   */
  CompactVector<std::unique_ptr<FuncInfo2>> funcInfos;

  /*
   * If we utilize a ClassGraph while resolving types, we store it
   * here. This ensures that that ClassGraph will always be available
   * again.
   */
  AuxClassGraphs auxClassGraphs;

  /*
   * Retained information about other entities which have contributed
   * to this class's inferred information.
   */
  RetainedInfo retained;

  /*
   * Track if this class has a property which might redeclare a property in a
   * parent class with an inequivalent type-hint.
   */
  bool hasBadRedeclareProp{true};

  /*
   * Track if this class has any properties with initial values that might
   * violate their type-hints.
   */
  bool hasBadInitialPropValues{true};

  /*
   * Track if this class has any const props (including inherited ones).
   */
  bool hasConstProp{false};

  /*
   * Track if any derived classes (including this one) have any const props.
   */
  bool subHasConstProp{false};

  /*
   * Track if this class has a reified parent.
   */
  bool hasReifiedParent{false};

  /*
   * Whether this class (or any derived classes) has a __Reified
   * attribute.
   */
  bool hasReifiedGeneric{false};
  bool subHasReifiedGeneric{false};

  /*
   * Initial AttrNoReifiedInit setting of attrs (which might be
   * modified).
   */
  bool initialNoReifiedInit{false};

  /*
   * Whether is_mock_class() is true for this class.
   */
  bool isMockClass{false};

  /*
   * Whether this class is mocked (has a direct subclass for which
   * is_mock_class() is true).
   */
  bool isMocked{false};

  /*
   * Whether isMocked is true for this class, or any of its
   * subclasses.
   */
  bool isSubMocked{false};

  /*
   * Whether is_regular_class() is true for this class.
   */
  bool isRegularClass{false};

  template <typename SerDe> void serde(SerDe& sd) {
    ScopedStringDataIndexer _;
    ClassGraph::ScopedSerdeState _2;
    sd(name)
      (parent)
      (clsConstants, string_data_lt{})
      (propDeclInfo, string_data_lt{})
      (cnsSubInfo, string_data_lt{})
      (inferred)
      (traitProps)
      (methods, string_data_lt{})
      (missingMethods, string_data_lt{})
      (classGraph, this)
      (extraMethods, std::less<MethRef>{})
      (closures)
      (methodFamilies, string_data_lt{})
      (funcInfos)
      (auxClassGraphs)
      (retained)
      (hasBadRedeclareProp)
      (hasBadInitialPropValues)
      (hasConstProp)
      (subHasConstProp)
      (hasReifiedParent)
      (hasReifiedGeneric)
      (subHasReifiedGeneric)
      (initialNoReifiedInit)
      (isMockClass)
      (isMocked)
      (isSubMocked)
      (isRegularClass)
      ;
  }
};

//////////////////////////////////////////////////////////////////////

struct ClassBundle {
  std::vector<std::unique_ptr<php::Class>> classes;
  std::vector<std::unique_ptr<ClassInfo2>> classInfos;
  std::vector<std::unique_ptr<php::ClassBytecode>> classBytecode;
  std::vector<std::unique_ptr<php::Func>> funcs;
  std::vector<std::unique_ptr<FuncInfo2>> funcInfos;
  std::vector<std::unique_ptr<php::FuncBytecode>> funcBytecode;
  std::vector<std::unique_ptr<php::Unit>> units;
  std::vector<std::unique_ptr<MethodsWithoutCInfo>> methInfos;

  template <typename SerDe> void serde(SerDe& sd) {
    ScopedStringDataIndexer _;
    ClassGraph::ScopedSerdeState _2;
    sd(classes)
      (classInfos)
      (classBytecode)
      (funcs)
      (funcInfos)
      (funcBytecode)
      (units)
      (methInfos)
      ;
  }
};

//////////////////////////////////////////////////////////////////////

inline FuncInfo* func_info(Index::IndexData& data, const php::Func* f) {
  assertx(f->idx < data.funcInfo.size());
  auto const fi = &data.funcInfo[f->idx];
  assertx(fi->func == f);
  return fi;
}

//////////////////////////////////////////////////////////////////////

// Obtain the php::Func* represented by a MethRef.
inline const php::Func* func_from_meth_ref(const Index::IndexData& index,
                                           const MethRef& meth) {
  auto const cls = index.classes.at(meth.cls);
  assertx(meth.idx < cls->methods.size());
  return cls->methods[meth.idx].get();
}

//////////////////////////////////////////////////////////////////////

inline bool func_supports_AER(const php::Func* func) {
  // Async functions always support async eager return, and no other
  // functions support it yet.
  return func->isAsync && !func->isGenerator;
}

inline uint32_t func_num_inout(const php::Func* func) {
  if (!func->hasInOutArgs) return 0;
  uint32_t count = 0;
  for (auto& p : func->params) count += p.inout;
  return count;
}

inline PrepKind func_param_prep(const php::Func* f, uint32_t paramId) {
  auto const sz = f->params.size();
  if (paramId >= sz) return PrepKind{TriBool::No, TriBool::No};
  PrepKind kind;
  kind.inOut = yesOrNo(f->params[paramId].inout);
  kind.readonly = yesOrNo(f->params[paramId].readonly);
  return kind;
}

inline uint32_t numNVArgs(const php::Func& f) {
  uint32_t cnt = f.params.size();
  return cnt && f.params[cnt - 1].isVariadic ? cnt - 1 : cnt;
}

//////////////////////////////////////////////////////////////////////

inline bool isExactClosure(const Type& t) {
  if (!t.subtypeOf(BObj) || !is_specialized_obj(t)) return false;
  auto const& dobj = dobj_of(t);
  return dobj.isExact() && is_closure_name(dobj.cls().name());
}

inline bool hasAsyncEagerClosureArg(const IIndex& index,
                             Context caller,
                             MethodsInfo* methods,
                             const CallContext& ctx) {
  return std::any_of(
    ctx.args.begin(),
    ctx.args.end(),
    [&] (const Type& arg) {
      if (!isExactClosure(arg)) return false;
      auto closure = index.resolve_method(caller, arg, s_invoke.get());
      if (closure.supportsAsyncEagerReturn() != TriBool::Yes) return false;
      return !index.lookup_return_type(
        caller,
        methods,
        std::move(closure)
      ).canSuspend;
    }
  );
}

// We want const qualifiers on various index data structures for php
// object pointers, but during index creation time we need to
// manipulate some of their attributes (changing the representation).
// This little wrapper keeps the const_casting out of the main line of
// code below.
inline void attribute_setter(const Attr& attrs, bool set, Attr attr) {
  attrSetter(const_cast<Attr&>(attrs), set, attr);
}

Type adjust_closure_context(const IIndex& index, const CallContext& ctx);

// Test if the given property (declared in `cls') is accessible in the
// given context (null if we're not in a class).
template <typename C>
bool static_is_accessible(const C* clsCtx,
                          const C* cls,
                          const php::Prop& prop) {
  assertx(prop.attrs & AttrStatic);
  switch (prop.attrs & (AttrPublic|AttrProtected|AttrPrivate)) {
    case AttrPublic:
      // Public is accessible everywhere
      return true;
    case AttrProtected:
      // Protected is accessible from both derived classes and parent
      // classes
      return clsCtx &&
        (clsCtx->classGraph.exactSubtypeOf(cls->classGraph, true, true) ||
         cls->classGraph.exactSubtypeOf(clsCtx->classGraph, true, true));
    case AttrPrivate:
      // Private is only accessible from within the declared class
      return clsCtx == cls;
  }
  always_assert(false);
}

PropMergeResult prop_tc_effects(const IIndex& index,
                                const php::Class& cls,
                                const php::Prop& prop,
                                const Type& val,
                                bool checkUB);

//////////////////////////////////////////////////////////////////////

}
