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
   +----------------------------------------------------------------------+
*/

#include "hphp/util/alloc.h"
#include "hphp/util/configs/server.h"

#include <cstring>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>
#include <folly/ScopeGuard.h>

#ifdef __linux__
namespace HPHP {
namespace {

__thread volatile uint64_t stackTestTLS;

struct StackTest {
  char* stack;
  size_t stackSize;
  size_t pageSize;
  bool protectedRange;
  bool noReclaim;
};

void* flushStack(void* opaque) {
  auto const& test = *static_cast<StackTest*>(opaque);
  volatile char live[16384];
  for (auto& byte : live) byte = 37;
  stackTestTLS = 0x123456789abcdef0;
  s_stackLimit = reinterpret_cast<uintptr_t>(test.stack);
  s_stackSize = test.stackSize;
  auto const protectedStart = test.noReclaim
    ? test.stack
    : test.stack + test.stackSize / 2;
  s_hugeRange = test.protectedRange
    ? MemBlock{protectedStart, size_t(test.stack + test.stackSize - protectedStart)}
    : MemBlock{nullptr, 0};

  auto const bytes = 64 * test.pageSize;
  std::vector<unsigned char> residency(64);
  for (int i = 0; i < 3; ++i) {
    std::memset(test.stack, 19, bytes);
    if (test.protectedRange) std::memset(protectedStart, 71, test.pageSize);
    EXPECT_EQ(0, mincore(test.stack, bytes, residency.data()));
    bool present = true;
    for (auto resident : residency) present &= (resident & 1) != 0;
    EXPECT_TRUE(present);

    flush_thread_stack();

    EXPECT_EQ(0, mincore(test.stack, bytes, residency.data()));
    bool absent = true;
    present = true;
    for (auto resident : residency) {
      absent &= (resident & 1) == 0;
      present &= (resident & 1) != 0;
    }
    EXPECT_EQ(!test.noReclaim, absent);
    EXPECT_EQ(test.noReclaim, present);
    bool intact = true;
    for (auto byte : live) intact &= byte == 37;
    EXPECT_TRUE(intact);
    EXPECT_EQ(0x123456789abcdef0, stackTestTLS);
    if (test.protectedRange) {
      bool preserved = true;
      for (size_t j = 0; j < test.pageSize; ++j) {
        preserved &= protectedStart[j] == 71;
      }
      EXPECT_TRUE(preserved);
    }
  }
  return nullptr;
}

void checkStack(bool protectedRange, bool noReclaim = false,
                bool enableReclamation = true) {
  auto const previous = Cfg::Server::EnableIdleStackReclamation;
  SCOPE_EXIT { Cfg::Server::EnableIdleStackReclamation = previous; };
  Cfg::Server::EnableIdleStackReclamation = enableReclamation;
  auto const pageSize = size_t(sysconf(_SC_PAGESIZE));
  auto const stackSize = size_t{8} << 20;
  auto const mappingSize = stackSize + 2 * pageSize;
  auto const mapping = static_cast<char*>(mmap(
    nullptr, mappingSize, PROT_READ | PROT_WRITE,
    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
  ));
  ASSERT_NE(MAP_FAILED, mapping);
  ASSERT_EQ(0, madvise(mapping, mappingSize, MADV_NOHUGEPAGE));
  ASSERT_EQ(0, mprotect(mapping, pageSize, PROT_NONE));
  StackTest test{
    mapping + pageSize, stackSize, pageSize, protectedRange, noReclaim
  };
  pthread_attr_t attr;
  ASSERT_EQ(0, pthread_attr_init(&attr));
  ASSERT_EQ(0, pthread_attr_setstack(&attr, test.stack, stackSize));
  pthread_t thread;
  ASSERT_EQ(0, pthread_create(&thread, &attr, flushStack, &test));
  ASSERT_EQ(0, pthread_join(thread, nullptr));
  EXPECT_EQ(0, pthread_attr_destroy(&attr));
  EXPECT_EQ(0, munmap(mapping, mappingSize));
}

}

TEST(AllocStack, ReclamationDisabledByDefault) {
  EXPECT_FALSE(Cfg::Server::EnableIdleStackReclamation);
  checkStack(false, true, false);
}

TEST(AllocStack, OrdinaryStackReclaimsAndReusesPages) {
  checkStack(false);
}

TEST(AllocStack, ProtectedRangeAndLiveFramesSurviveReclamation) {
  // Ordinary pages simulate the boundary; no actual HugeTLB pages are needed.
  checkStack(true);
}

TEST(AllocStack, LimitPreventsReclamation) {
  checkStack(true, true);
}

}
#endif
