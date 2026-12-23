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

#include "hphp/hhbbc/index/internal.h"

namespace HPHP::HHBBC {

//////////////////////////////////////////////////////////////////////

struct DepTracker;

struct AnalysisIndex::IndexData {
  IndexData(AnalysisIndex& index,
            AnalysisWorklist& worklist,
            Mode mode);

  IndexData(const IndexData&) = delete;
  IndexData& operator=(const IndexData&) = delete;

  AnalysisIndex& index;
  AnalysisWorklist& worklist;
  std::unique_ptr<DepTracker> deps;

  // Maps names to various data-structures. This works for both normal
  // classes and closures.
  TSStringToOneT<php::Class*> classes;
  TSStringToOneT<ClassInfo2*> cinfos;
  TSStringToOneT<MethodsWithoutCInfo*> minfos;

  FSStringToOneT<php::Func*> funcs;
  FSStringToOneT<FuncInfo2*> finfos;

  SStringToOneT<php::Unit*> units;

  SStringToOneT<std::pair<php::Constant*, php::Unit*>> constants;
  TSStringToOneT<std::pair<php::TypeAlias*, php::Unit*>> typeAliases;

  std::vector<FuncInfo2*> finfosByIdx;

  hphp_fast_map<const php::Func*,
                hphp_fast_set<const php::Class*>> funcToClosures;

  // Anything on these lists is known to definitely not exist.
  TSStringSet badClasses;
  FSStringSet badFuncs;
  SStringSet badConstants;

  SStringSet dynamicConstants;

  TSStringToOneT<LSString> classToBundle;
  FSStringToOneT<LSString> funcToBundle;
  SStringToOneT<LSString> unitToBundle;

  // Maps interface names to their vtable slot. Only populated during
  // final pass.
  TSStringToOneT<Slot> ifaceSlotMap;

  hphp_fast_set<FuncClsUnit, FuncClsUnitHasher> toReport;
  SStringSet reportBundleNames;

  std::vector<std::unique_ptr<ClassBundle>> reportBundles;
  std::vector<std::unique_ptr<ClassBundle>> noReportBundles;

  // AnalysisIndex maintains a stack of the contexts being analyzed
  // (we can have multiple because of inline interp).
  std::vector<Context> contexts;

  // If we're currently resolving class type constants. This changes
  // how some of the dependencies are treated.
  bool inTypeCns{false};

  size_t foldableInterpNestingLevel{0};
  size_t contextualInterpNestingLevel{0};

  // The bucket id which AnalysisScheduler assigned to this worker.
  size_t bucketIdx;

  // Once the index is frozen, no further updates to it are allowed
  // (will assert). We only gather dependencies when the index is
  // frozen.
  bool frozen{false};

  // The type of analysis that we're doing.
  Mode mode;

  int traceBump{0};

  // We'll unserialize the same things over and over, so cache the
  // results.
  struct UnserializeKey {
    FuncClsUnit context;
    Type type;
    bool operator==(const UnserializeKey& o) const {
      return context == o.context && equal(type, o.type);
    }
    struct Hasher {
      size_t operator()(const UnserializeKey& k) const {
        return folly::hash::hash_combine(
          k.context.hash(),
          k.type.hash()
        );
      }
    };
  };
  hphp_fast_map<UnserializeKey, Type, UnserializeKey::Hasher> unserializeCache;
};

//////////////////////////////////////////////////////////////////////

}
