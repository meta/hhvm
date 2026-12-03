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
#include "hphp/runtime/base/apc-array.h"

#include <folly/Bits.h>

#include "hphp/runtime/base/apc-handle.h"
#include "hphp/runtime/base/apc-stats.h"
#include "hphp/runtime/base/apc-string.h"
#include "hphp/runtime/base/apc-typed-value.h"
#include "hphp/runtime/base/array-iterator.h"
#include "hphp/runtime/base/data-walker.h"
#include "hphp/runtime/base/tv-shared.h"
#include "hphp/runtime/ext/apc/ext_apc.h"

namespace HPHP {

namespace {

size_t getMemSize(MakeSharedEnv::ArrayMap* seenArrs) {
  always_assert(!use_jemalloc);
  size_t total = 0;
  for (auto kv : *seenArrs) {
    total += ::HPHP::getMemSize(static_cast<ArrayData*>(kv.first), false);
  }
  return total;
}

}

///////////////////////////////////////////////////////////////////////////////

template <typename A, typename B>
ALWAYS_INLINE
APCHandle::Pair
APCArray::MakeCopiedImpl(ArrayData* arr, APCHandleLevel level,
                         A copied, B serialized, bool pure) {
  if (level == APCHandleLevel::Outer || level == APCHandleLevel::OuterAcyclic) {
    auto const seenArrays = apcExtension::ShareUncounted ?
      req::make_unique<MakeSharedEnv::ArrayMap>() : nullptr;

    DataWalker::DataFeature features {};
    if (level == APCHandleLevel::Outer) {
      // We only need to call traverseData() on the top-level array.
      DataWalker walker(DataWalker::LookupFeature::DetectNonPersistable);
      features = walker.traverseData(arr, seenArrays.get());
      if (features.isCircular) {
        auto const s = apc_serialize(Variant{arr}, pure);
        return serialized(s.get());
      }
    }

    if (!features.hasNonPersistable) {
      auto const base_size = use_jemalloc ?
        tl_heap->getAllocated() - tl_heap->getDeallocated() :
        seenArrays.get() ? getMemSize(seenArrays.get()) :
        ::HPHP::getMemSize(arr, true);
      auto const shared_arr = [&]() {
        auto const seenStrings = apcExtension::ShareUncounted ?
          req::make_unique<MakeSharedEnv::StringSet>() : nullptr;
        return MakeSharedArray(arr, seenArrays.get(), seenStrings.get());
      }();
      auto size = use_jemalloc ?
        tl_heap->getAllocated() - tl_heap->getDeallocated() - base_size :
        base_size;
      // FIXME: the MemoryManager logic is not reliable, especially when
      // Bespoke logic in MakeSharedArray() may even free stuff
      if (static_cast<int64_t>(size) <= 0) size = 1;
      assertx(size > 0);
      return {shared_arr, size + sizeof(APCTypedValue)};
    }
  }

  return copied();
}

APCHandle::Pair
APCArray::MakeCopiedVec(ArrayData* vec, APCHandleLevel level,
                        bool unserializeObj, bool pure) {
  assertx(vec->isVecType());
  if (auto const value = APCTypedValue::HandlePersistent(vec)) {
    return value;
  }
  return MakeCopiedImpl(
    vec,
    level,
    [&] {
      auto const kind = vec->isLegacyArray() ? APCKind::CopiedLegacyVec
                                             : APCKind::CopiedVec;
      return MakePacked(vec, kind, unserializeObj, pure);
    },
    [&](StringData* s) { return APCString::MakeSerializedVec(s); },
    pure
  );
}

APCHandle::Pair
APCArray::MakeCopiedDict(ArrayData* dict, APCHandleLevel level,
                         bool unserializeObj, bool pure) {
  assertx(dict->isDictType());
  if (auto const value = APCTypedValue::HandlePersistent(dict)) {
    return value;
  }
  return MakeCopiedImpl(
    dict,
    level,
    [&] {
      auto const kind = dict->isLegacyArray() ? APCKind::CopiedLegacyDict
                                              : APCKind::CopiedDict;
      return MakeHash(dict, kind, unserializeObj, pure);
    },
    [&](StringData* s) { return APCString::MakeSerializedDict(s); },
    pure
  );
}

APCHandle::Pair
APCArray::MakeCopiedKeyset(ArrayData* keyset, APCHandleLevel level,
                           bool unserializeObj) {
  assertx(keyset->isKeysetType());
  if (auto const value = APCTypedValue::HandlePersistent(keyset)) {
    return value;
  }
  return MakeCopiedImpl(
    keyset,
    level,
    [&]() {
      return MakePacked(keyset, APCKind::CopiedKeyset,
              unserializeObj, true /* pure irrelevant for arraykeys */);
    },
    [&](StringData* s) { return APCString::MakeSerializedKeyset(s); },
    true /* pure irrelevant for arraykeys */
  );
}

APCHandle::Pair APCArray::MakeCopiedEmptyVec() {
  void* p = apc_malloc(sizeof(APCArray));
  APCArray* arr = new (p) APCArray(PackedCtor{}, APCKind::CopiedVec, 0);
  return {arr->getHandle(), sizeof(APCArray)};
}

APCHandle::Pair APCArray::MakeHash(ArrayData* arr, APCKind kind,
                                   bool unserializeObj, bool pure) {
  auto const num_elems = arr->size();
  auto const allocSize = sizeof(APCArray) + sizeof(APCHandle*) * num_elems * 2;
  auto mem = reinterpret_cast<char*>(apc_malloc(allocSize));
  auto ret = new (mem) APCArray(HashedCtor{}, kind, num_elems);

  size_t i = 0;
  auto size = allocSize;
  try {
    IterateKV(
      arr,
      [&](TypedValue k, TypedValue v) {
        // pure param doesn't matter for object-less key
        auto const key = APCHandle::Create(
            VarNR(k), APCHandleLevel::Inner, unserializeObj, true);
        auto const val = APCHandle::Create(
            VarNR(v), APCHandleLevel::Inner, unserializeObj, pure);
        ret->m_may_raise |= key.handle->toLocalMayRaise();
        ret->m_may_raise |= val.handle->toLocalMayRaise();
        ret->vals()[i++] = key.handle;
        ret->vals()[i++] = val.handle;
        size += key.size;
        size += val.size;
        return false;
      }
    );
    assertx(i == num_elems * 2);
  } catch (...) {
    ret->m_size = i / 2;
    ret->~APCArray();
    apc_sized_free(mem, allocSize);
    throw;
  }

  return {ret->getHandle(), size};
}

APCHandle* APCArray::MakeSharedArray(
    ArrayData* ad, MakeSharedEnv::ArrayMap* seenArrays,
    MakeSharedEnv::StringSet* seenStrings) {
  auto const env = MakeSharedEnv { seenArrays, seenStrings };
  auto const data = ::HPHP::MakeSharedArray(ad, env, true);
  return APCTypedValue::ForArray(data)->getHandle();
}

APCHandle::Pair APCArray::MakePacked(ArrayData* arr, APCKind kind,
                                     bool unserializeObj, bool pure) {
  auto const num_elems = arr->size();
  auto const allocSize = sizeof(APCArray) + sizeof(APCHandle*) * num_elems;
  auto mem = reinterpret_cast<char*>(apc_malloc(allocSize));
  auto ret = new (mem) APCArray(PackedCtor{}, kind, num_elems);

  size_t i = 0;
  auto size = allocSize;
  try {
    IterateV(
      arr,
      [&](TypedValue v) {
        auto const val = APCHandle::Create(
            VarNR(v), APCHandleLevel::Inner, unserializeObj, pure);
        ret->m_may_raise |= val.handle->toLocalMayRaise();
        ret->vals()[i++] = val.handle;
        size += val.size;
        return false;
      }
    );
    assertx(i == num_elems);
  } catch (...) {
    ret->m_size = i;
    ret->~APCArray();
    apc_sized_free(mem, allocSize);
    throw;
  }

  return {ret->getHandle(), size};
}

void APCArray::Delete(APCHandle* handle) {
  auto const arr = APCArray::fromHandle(handle);
  arr->~APCArray();
  apc_free(reinterpret_cast<char*>(arr));
}

APCArray::~APCArray() {
  // This array is refcounted, but keys/values might be uncounted strings, so
  // we must use unreferenceRoot here (corresponding to Create calls above).
  auto const num_vals = isPacked() ? m_size : m_size * 2;
  for (size_t i = 0; i < num_vals; i++) {
    vals()[i]->unreferenceRoot();
  }
}

///////////////////////////////////////////////////////////////////////////////

}
