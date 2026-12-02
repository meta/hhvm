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

#include <stddef.h>
#include <stdint.h>
#include <iterator>
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

#include "hphp/util/assertions.h"
#include "hphp/util/compact-tagged-ptrs.h"

namespace HPHP {

//////////////////////////////////////////////////////////////////////

/*
 * Fixed size vector with a maximum allocation of 2^16 * sizeof(T).
 *
 * Useful when you know the exact size something will take, and don't
 * need more than that many elements.
 */
template<typename T, typename Alloc = std::allocator<T>>
struct FixedVector {
  using Allocator =
    typename std::allocator_traits<Alloc>::template rebind_alloc<T>;
  using size_type = uint32_t;
  using value_type = T;
  using iterator = T*;
  using const_iterator = const T*;
  using reverse_iterator = std::reverse_iterator<iterator>;
  using const_reverse_iterator = std::reverse_iterator<const_iterator>;

  /*
   * Default constructor leaves a FixedVector with size() == 0.
   */
  explicit FixedVector() {}

  FixedVector(const FixedVector& fv) {
    auto const neededSize = fv.size();
    auto const ptr = neededSize > 0 ?
      std::allocator_traits<Allocator>::allocate(m_impl, neededSize) :
      nullptr;
    size_t i = 0;
    try {
      for (; i < neededSize; ++i) {
        std::allocator_traits<Allocator>::construct(
          m_impl,
          &ptr[i],
          fv[i]
        );
      }
    } catch (...) {
      for (size_t j = 0; j < i; ++j) {
        std::allocator_traits<Allocator>::destroy(m_impl, &ptr[j]);
      }
      std::allocator_traits<Allocator>::deallocate(m_impl, ptr, neededSize);
      throw;
    }
    assert(i == neededSize);
    m_impl.m_sp.set(neededSize, ptr);
  }

  /*
   * Create a FixedVector using the supplied std::vector as a starting
   * point.  Throws if the sourceVec is too large.
   */
  explicit FixedVector(const std::vector<T>& sourceVec) {
    move(sourceVec);
  }
  explicit FixedVector(std::vector<T>&& sourceVec) {
    move(std::move(sourceVec));
  }

  FixedVector(FixedVector&& fv) noexcept {
    swap(fv);
  }

  FixedVector& operator=(FixedVector&& fv) {
    swap(fv);
    return *this;
  }

  ~FixedVector() {
    clear();
  }

  void clear() {
    T* p = m_impl.m_sp.ptr();
    for (uint32_t i = 0, sz = size(); i < sz; ++i) {
      std::allocator_traits<Allocator>::destroy(m_impl, &p[i]);
    }
    std::allocator_traits<Allocator>::deallocate(m_impl, p, size());
  }

  /*
   * Assign this FixedVector to contain values from a std::vector.
   * Destroys contents this one previously had, if any.
   */
  FixedVector& operator=(const std::vector<T>& sourceVec) {
    FixedVector newOne(sourceVec);
    swap(newOne);
    return *this;
  }

  FixedVector& operator=(std::vector<T>&& src) {
    move(src);
    return *this;
  }

  uint32_t size()  const { return m_impl.m_sp.size(); }
  bool     empty() const { return !size(); }
  const T& back()  const { assertx(size()); return end()[-1]; }

  const T& operator[](uint32_t idx) const { return m_impl.m_sp.ptr()[idx]; }
        T& operator[](uint32_t idx)       { return m_impl.m_sp.ptr()[idx]; }

  const_iterator begin() const { return m_impl.m_sp.ptr(); }
  const_iterator end()   const { return m_impl.m_sp.ptr() + size(); }
  iterator begin()             { return m_impl.m_sp.ptr(); }
  iterator end()               { return m_impl.m_sp.ptr() + size(); }
  reverse_iterator rbegin() { return reverse_iterator(end()); }
  reverse_iterator rend()   { return reverse_iterator(begin()); }
  const_reverse_iterator rbegin() const {
    return const_reverse_iterator(end());
  }
  const_reverse_iterator rend() const {
    return const_reverse_iterator(begin());
  }

  void swap(FixedVector& fv) {
    std::swap(m_impl, fv.m_impl);
  }

  static constexpr size_t implOff() {
    return offsetof(FixedVector, m_impl);
  }

private:
  template<class Src>
  void move(Src&& sourceVec) {
    auto const neededSize = sourceVec.size();

    if (neededSize >> 16) {
      throw std::runtime_error("FixedVector maximum size exceeded");
    }

    auto const ptr = neededSize > 0 ?
      std::allocator_traits<Allocator>::allocate(m_impl, neededSize) :
      nullptr;

    size_t i = 0;
    try {
      for (; i < neededSize; ++i) {
        std::allocator_traits<Allocator>::construct(
          m_impl,
          &ptr[i],
          std::move(sourceVec[i])
        );
      }
    } catch (...) {
      for (size_t j = 0; j < i; ++j) {
        std::allocator_traits<Allocator>::destroy(m_impl, &ptr[j]);
      }
      std::allocator_traits<Allocator>::deallocate(m_impl, ptr, neededSize);
      throw;
    }
    assert(i == neededSize);
    m_impl.m_sp.set(neededSize, ptr);
  }

private:
  struct Impl : Allocator {
    CompactSizedPtr<T> m_sp;
  };
  Impl m_impl;
  static_assert(sizeof(Impl) == sizeof(CompactSizedPtr<T>),
                "Keeping this thing small is most of the point");
};

//////////////////////////////////////////////////////////////////////

}
