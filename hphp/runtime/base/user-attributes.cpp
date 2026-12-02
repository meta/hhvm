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

#include "hphp/runtime/base/user-attributes.h"

#include <stddef.h>
#include <stdint.h>
#include <atomic>
#include <string>

#include "hphp/runtime/base/array-data.h"
#include "hphp/runtime/base/datatype.h"
#include "hphp/runtime/base/type-string.h"
#include "hphp/runtime/base/typed-value.h"
#include "hphp/util/copy-ptr.h"
#include "hphp/util/portability.h"
#include "hphp/util/trace.h"
#include "hphp/runtime/base/array-init.h"
#include "hphp/runtime/base/tv-comparisons.h"
#include "hphp/runtime/base/type-array.h"
#include "hphp/runtime/vm/disas.h"

#include <tbb/tbb_allocator.h>
#include <folly/container/MapUtil.h>
#include <folly/hash/Hash.h>
#include <folly/lang/Hint.h>
#include <folly/synchronization/HazptrDomain.h>
#include <folly/synchronization/HazptrHolder.h>
#include <folly/concurrency/ConcurrentHashMap.h>
#include <tbb/concurrent_unordered_set.h>

namespace HPHP {

//////////////////////////////////////////////////////////////////////

TRACE_SET_MOD(stats)

// Somehow the visibility attribute is important for shared-library builds.
UserAttributeMap::Map UserAttributeMap::s_empty_map EXTERNALLY_VISIBLE;

struct UserAttributeMap::MapCompare {
  bool operator()(const copy_ptr<Map>& a, const copy_ptr<Map>& b) const {
    if (a->size() != b->size()) return false;
    auto ait = a->begin();
    auto bit = b->begin();
    while (ait != a->end()) {
      if (ait->first != bit->first) return false;
      if (!tvSame(ait->second, bit->second)) return false;
      ++ait;
      ++bit;
    }
    return true;
  }

  size_t operator()(const copy_ptr<Map>& m) const {
    auto ret = m->size();
    for (auto& kv : *m) {
      ret = folly::hash::hash_combine(ret, kv.first.get());
      ret = folly::hash::hash_combine(ret,
                                      static_cast<int64_t>(kv.second.m_type));
      if (!isNullType(kv.second.m_type)) {
        ret = folly::hash::hash_combine(ret, kv.second.m_data.num);
      }
    }
    return ret;
  }
};

void UserAttributeMap::lookup(Map&& m) {
  if (m.empty()) {
    m_map.reset();
    return;
  }

  static std::atomic<size_t> s_count;
  static tbb::concurrent_unordered_set<copy_ptr<Map>,
                                       UserAttributeMap::MapCompare,
                                       UserAttributeMap::MapCompare> s_maps;
  s_count.fetch_add(1, std::memory_order_acq_rel);
  m_map.emplace(std::move(m));

  auto ret = s_maps.insert(m_map);
  if (ret.second) {
    FTRACE(3, "Adding User Attributes {}; {} out of {}\n",
           user_attrs(this),
           s_maps.size(),
           s_count.load(std::memory_order_acquire));
  } else {
    m_map = *ret.first;
  }
}

Array UserAttributeMap::getArray() const {
  static folly::ConcurrentHashMap<copy_ptr<Map>, ArrayData*,
                                  UserAttributeMap::MapCompare,
                                  UserAttributeMap::MapCompare> s_cache;

  if (empty()) return empty_dict_array();
  if (auto const ad = folly::get_default(s_cache, m_map)) return ArrNR{ad};

  DictInit ai(size());
  for (auto [k, v] : map()) ai.set(StrNR{k}, v);
  auto arr = ai.toArray();
  arr.setEvalScalar();

  s_cache.insert(m_map, arr.get());
  return arr;
}

//////////////////////////////////////////////////////////////////////

}
