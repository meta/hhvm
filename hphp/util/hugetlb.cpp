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

#include "hphp/util/hugetlb.h"

// Techniques used here are Linux-specific, so don't bother to be portable.
#ifdef __linux__
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <fcntl.h>
#ifdef HAVE_NUMA
#include <numaif.h>
#endif
#include <unistd.h>

#include "hphp/util/numa.h"
#include "hphp/util/portability.h"

#endif

#include <stdint.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <stdexcept>

#ifndef MAP_HUGE_2MB
#define MAP_HUGE_2MB (21 << 26)
#endif

#ifndef MAP_HUGE_1GB
#define MAP_HUGE_1GB (30 << 26)
#endif

#ifndef MAP_HUGE_512MB
#define MAP_HUGE_512MB (29 << 26)
#endif

namespace HPHP {

constexpr size_t maxErrorMsgLen = 512;
static char s_errorMsg[maxErrorMsgLen];

static unsigned s_num1GPages;
constexpr unsigned kMaxNum1GBudget = 64;
constexpr unsigned kMaxNum1GPages =
  kMaxNum1GBudget * (size1g / size512m);
static void* s_1GPages[kMaxNum1GPages];

static unsigned s_num2MPages;

size_t huge1g_page_size() {
#if defined(__linux__) && defined(__aarch64__)
  static auto const pageSize =
    sysconf(_SC_PAGESIZE) == (1ul << 16) ? size512m : size1g;
  return pageSize;
#else
  return size1g;
#endif
}

// Record error message based on errno, with an optional message.
static void record_err_msg(const char* msg = nullptr) {
  size_t len = 0;
  if (msg) {
    len = strlen(msg);
    if (len > maxErrorMsgLen / 2) {
      len = maxErrorMsgLen / 2;
    }
    memcpy(s_errorMsg, msg, len);
    s_errorMsg[len] = 0;
  } else {
    len = strlen(s_errorMsg);
  }
#ifdef __linux__
#ifdef _GNU_SOURCE
  char* err = strerror_r(errno, s_errorMsg + len, maxErrorMsgLen - len);
  if (len == strlen(s_errorMsg)) {
    size_t appendLen = strlen(err);
    if (appendLen + len >= maxErrorMsgLen) {
      appendLen = maxErrorMsgLen - 1 - len;
    }
    memcpy(s_errorMsg + len, err, appendLen);
    s_errorMsg[len + appendLen] = 0;
  }
#else
  strerror_r(errno, s_errorMsg + len, maxErrorMsgLen - len);
#endif
#endif
}

HugePageInfo read_hugepage_info(size_t pagesize, int node /* = -1 */) {
  unsigned nr_huge = 0, free_huge = 0;
  if (pagesize != size2m && pagesize != huge1g_page_size()) {
    return HugePageInfo{0, 0};
  }
#ifdef __linux__
  auto const readNumFrom = [](const char* path) {
    unsigned result = 0;
    char buffer[32];
    memset(buffer, 0, sizeof(buffer));
    int fd = open(path, O_RDONLY);
    if (fd < 0) return result;
    bool done = false;
    do {
      ssize_t bytes = read(fd, buffer, 20);
      if (bytes == 0) break;          // EOF
      if (bytes < 0) {
        if (errno == EINTR) continue; // try again
        break;                        // totally failed
      }
      for (ssize_t i = 0; i < bytes; ++i) {
        char c = buffer[i];
        // only read numbers, and stop on white space, etc.
        if (c < '0' || c > '9') {
          done = true;
          break;
        }
        result = result * 10 + c - '0';
      }
    } while (!done);
    close(fd);
    return result;
  };

  if (node >= 0) {
    char fileName[256];
    memcpy(fileName, "/sys/devices/system/node/node", 29);
    assert(strlen("/sys/devices/system/node/node") == 29);
    char* p = fileName + 29;
    // We support at most 32 NUMA node, so at most two bytes.
    if (node >= 10) *p++ = '0' + node / 10;
    *p++ = '0' + node % 10;
    auto const hugepageDir = pagesize == size2m
      ? "/hugepages/hugepages-2048kB/"
      : pagesize == size512m
        ? "/hugepages/hugepages-524288kB/"
        : "/hugepages/hugepages-1048576kB/";
    auto const hugepageDirLen = strlen(hugepageDir);
    memcpy(p, hugepageDir, hugepageDirLen);
    p += hugepageDirLen;

    memcpy(p, "nr_hugepages", 13);
    assert(strlen("nr_hugepages") == 12); // extra \0 byte
    nr_huge = readNumFrom(fileName);

    memcpy(p, "free_hugepages", 15);
    assert(strlen("free_hugepages") == 14); // extra \0 byte
    free_huge = readNumFrom(fileName);

    return HugePageInfo{nr_huge, free_huge};
  }
  // All nodes
#ifdef HAVE_NUMA
  const int MAX_NUMA_NODE = numa_max_node();
#else
  constexpr int MAX_NUMA_NODE = 0;
#endif
  for (int i = 0; i <= MAX_NUMA_NODE; ++i) {
    // Skip nodes we are not allowed to allocate on.
    if (!numa_node_allowed(i)) continue;
    auto const info = read_hugepage_info(pagesize, i);
    nr_huge += info.nr_hugepages;
    free_huge += info.free_hugepages;
  }
  const char* overcommit_path = nullptr;
  if (pagesize == size512m) {
    overcommit_path =
    "/sys/kernel/mm/hugepages/hugepages-524288kB/nr_overcommit_hugepages";
  } else if (pagesize == size1g) {
    overcommit_path =
    "/sys/kernel/mm/hugepages/hugepages-1048576kB/nr_overcommit_hugepages";
  } else if (pagesize == size2m) {
    overcommit_path =
    "/sys/kernel/mm/hugepages/hugepages-2048kB/nr_overcommit_hugepages";
  }
  if (overcommit_path) {
    unsigned nr_overcommit = readNumFrom(overcommit_path);
    nr_huge += nr_overcommit;
    free_huge += nr_overcommit;
  }
#endif
  return HugePageInfo{nr_huge, free_huge};
}

HugePageInfo get_huge1g_info(int node /* = -1 */) {
  return read_hugepage_info(huge1g_page_size(), node);
}

HugePageInfo get_huge2m_info(int node /* = -1 */) {
  return read_hugepage_info(size2m, node);
}

#ifdef __linux__
// Beware that MAP_FIXED overrides existing mapping silently.  If the specified
// memory was mapped in, it may no longer be after this function fails.
// mincore() can be used to check if a memory region is stilled mapped in.
NEVER_INLINE void* mmap_2m_impl(void* addr, bool fixed) {
  void* ret = MAP_FAILED;
  int flags = MAP_ANONYMOUS | MAP_PRIVATE | MAP_HUGETLB | MAP_HUGE_2MB;
  if (fixed) {
    flags |= MAP_FIXED;
    assert(addr != nullptr);
  }
  ret = mmap(addr, size2m, PROT_READ | PROT_WRITE, flags, -1, 0);
  if (ret == MAP_FAILED) {
    record_err_msg("mmap() with MAP_HUGE_2MB failed: ");
    return nullptr;
  }
  if (addr && ret != addr) {
    assert(fixed == false);
    // Didn't get the intended address.
    munmap(ret, size2m);
    return nullptr;
  }

  // Fault the page in.  This guarantees availability of memory, and avoids
  // subsequent errors when the huge page isn't really available.  Ideally the
  // kernel should've failed mmap() in such a case, but it doesn't seem to even
  // with MAP_LOCKED | MAP_POPULATE.
  if (mlock(ret, 1)) {
    snprintf(s_errorMsg, maxErrorMsgLen, "mlock() failed for %p: ", ret);
    record_err_msg();
    munmap(ret, size2m);
    return nullptr;
  }

  return ret;
}

inline void* mmap_1g_impl(void* addr, bool map_fixed) {
  auto const pageSize = huge1g_page_size();
  auto const mapHuge1g =
    pageSize == size512m ? MAP_HUGE_512MB : MAP_HUGE_1GB;
  int flags = MAP_SHARED | MAP_ANONYMOUS | MAP_HUGETLB | mapHuge1g |
    (map_fixed ? MAP_FIXED : 0);
  void* ret = mmap(addr, pageSize, PROT_READ | PROT_WRITE, flags, -1, 0);
  if (ret == MAP_FAILED) {
    record_err_msg(pageSize == size512m
                     ? "mmap() with MAP_HUGE_512MB failed: "
                     : "mmap() with MAP_HUGE_1GB failed: ");
    return nullptr;
  }

  // Didn't get the desired address.  This can happen is map_fixed is false.
  if (addr != nullptr && ret != addr) {
    snprintf(s_errorMsg, maxErrorMsgLen,
             "mmap() for huge page returned %p, desired %p", ret, addr);
    munmap(ret, pageSize);
    return nullptr;
  }

  // Fault the page in.  This guarantees availability of memory, and avoids
  // SIGBUS when the huge page isn't really available.  In many cases
  // RLIMIT_MEMLOCK isn't big enough for us to lock the whole page. Fortunately
  // that is unnecessary here; a byte should work equally well.
  if (mlock(ret, 1)) {
    snprintf(s_errorMsg, maxErrorMsgLen, "mlock() failed for %p: ", ret);
    record_err_msg();
    munmap(ret, pageSize);
    return nullptr;
  }

  return ret;
}
#endif

void* mmap_2m(int node) {
#ifdef __linux__
  if (get_huge2m_info(node).free_hugepages <= 0) return nullptr;
  if (node >= 0 && !numa_node_allowed(node)) return nullptr;
#ifdef HAVE_NUMA
  SavedNumaPolicy numaPolicy;
  if (node >= 0 && numa_num_nodes > 1) {
    numaPolicy.save();
    unsigned long singleNodeMask = 1ul << node;
    set_mempolicy(MPOL_BIND, &singleNodeMask, sizeof(singleNodeMask));
  }
#endif
  void* ret = mmap_2m_impl(nullptr, /* fixed */ false);
  s_num2MPages += (ret != nullptr);
  return ret;
#else  // not linux
  return nullptr;
#endif
}

void* remap_2m(void* addr, int node) {
  assert(addr != nullptr);
  assert(reinterpret_cast<uintptr_t>(addr) % size2m == 0);
#ifdef __linux__
  if (node >= 0 && !numa_node_allowed(node)) return nullptr;
  if (get_huge2m_info(node).free_hugepages <= 0) return nullptr;
#ifdef HAVE_NUMA
  SavedNumaPolicy numaPolicy;
  unsigned long singleNodeMask = (1ull << 32) - 1;
  if (node >= 0 && numa_num_nodes > 1) {
    numaPolicy.save();
    singleNodeMask = 1ul << node;
    set_mempolicy(MPOL_BIND, &singleNodeMask, sizeof(singleNodeMask));
  }
#endif
  void* ret = mmap_2m_impl(addr, /* fixed */ true);
  if (!ret) {
    // When mmap_2m_impl() fails, pages in the range [addr, addr + size2m) may
    // have been unmapped, depending on the implementation of the kernel.  Remap
    // the range in that case.
    unsigned char v[size2m / size4k];
    if (mincore(addr, size2m, v) == -1 && errno == ENOMEM) {
      // [addr, addr + size2m) contains an unmapped page.
      int flags = MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED;
      int prot = PROT_READ | PROT_WRITE;
      void* normalPages = mmap(addr, size2m, prot, flags, -1, 0);
      if (normalPages != addr) {
        // Either the mmap() failed again without trying to get huge pages, or
        // it has returned something other than addr even with MAP_FIXED.  In
        // either case, we need to bail out.
        throw std::runtime_error{"mmap() failure with MAP_FIXED"};
      }
#ifdef HAVE_NUMA
      // Enforce the NUMA node spec.
      if (node >= 0 && numa_num_nodes > 1) {
        mbind(normalPages, size2m, MPOL_BIND,
              &singleNodeMask, 32 /* maxnode */, 0 /* flags */);
      }
#endif
      // Since hugetlb pages are not available, try transparent huge pages.
      madvise(normalPages, size2m, MADV_HUGEPAGE);
    }
  } else {
    ++s_num2MPages;
  }

  return ret;
#else  // not linux
  return nullptr;
#endif
}

int remap_interleaved_2m_pages(void* addr, size_t pages) {
#ifdef __linux__
  assert(reinterpret_cast<uintptr_t>(addr) % size2m == 0);
  assert(addr != nullptr);
  int count = 0;
  std::atomic<uint32_t> node{0};
  while (pages > 0) {
    auto const curr_node = next_numa_node(node);
    count += (remap_2m(addr, curr_node) != nullptr);
    addr = (char*)addr + size2m;
    --pages;
  }
  return count;
#else  // not linux
  return 0;
#endif
}

void* mmap_1g(void* addr, int node, bool map_fixed) {
#ifdef __linux__
  auto const maxPages =
    kMaxNum1GBudget * (size1g / huge1g_page_size());
  if (s_num1GPages >= maxPages) return nullptr;
  if (get_huge1g_info(node).free_hugepages <= 0) {
    if (numa_num_nodes > 1) return nullptr;
    // We allow allocation from overcommit if there is only one node.
    if (get_huge1g_info().free_hugepages <= 0) return nullptr;
  }
  if (node >= 0 && !numa_node_allowed(node)) return nullptr;
#ifdef HAVE_NUMA
  SavedNumaPolicy numaPolicy;
  if (node >= 0 && numa_num_nodes > 1) {
    numaPolicy.save();
    unsigned long singleNodeMask = 1ul << node;
    set_mempolicy(MPOL_BIND, &singleNodeMask, sizeof(singleNodeMask));
  }
#endif
  void* ret = mmap_1g_impl(addr, map_fixed);
  if (ret != nullptr) {
    s_1GPages[s_num1GPages++] = ret;
  }
  return ret;
#else
  return nullptr;
#endif
}

unsigned num_1g_pages() {
  return s_num1GPages;
}

unsigned num_2m_pages() {
  return s_num2MPages;
}

int mprotect_1g_pages(int prot) {
#ifdef __linux__
  if (s_num1GPages == 0) return 0;
  auto const pageSize = huge1g_page_size();
  for (unsigned i = 0; i < s_num1GPages; ++i) {
    void* p = s_1GPages[i];
    assert(p != nullptr &&
           (reinterpret_cast<uintptr_t>(p) & (pageSize - 1)) == 0);
    if (auto ret = mprotect(p, pageSize, prot)) {
      // mprotect() failed for this page, callers should check errno if they
      // care.
      return ret;
    }
  }
#endif
  return 0;
}

}
