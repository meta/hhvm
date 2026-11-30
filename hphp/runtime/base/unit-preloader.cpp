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

#include "hphp/runtime/base/unit-preloader.h"

#include <algorithm>
#include <atomic>
#include <utility>

#include <folly/ScopeGuard.h>

#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/base/string-data.h"
#include "hphp/runtime/base/unit-cache.h"
#include "hphp/runtime/base/vm-worker.h"
#include "hphp/runtime/vm/type-profile.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/assertions.h"
#include "hphp/util/job-queue.h"
#if USE_JEMALLOC
#include "hphp/util/managed-arena.h"
#endif
#include "hphp/util/numa.h"
#include "hphp/util/trace.h"

namespace HPHP {

TRACE_SET_MOD(hhbc)

namespace {

struct UnitLoadJob {
  StringData* path;
  Unit** result;
};

struct UnitLoadWorker : JobQueueWorker<UnitLoadJob> {
  void start() {
    ProfileNonVMThread nonVM;
    HphpSession session{Treadmill::SessionKind::PreloadRepo};
    JobQueueWorker<UnitLoadJob>::start();
  }

  void doJob(UnitLoadJob job) override {
    Unit* unit = nullptr;
    try {
      unit = lookupUnit(job.path, "", nullptr, nullptr, false);
    } catch (...) {
      if (!job.result) throw;
    }
    if (unit) FTRACE(2, "Preloaded unit with path {}\n", job.path->data());
    if (job.result) {
      *job.result = unit;
    } else if (unit) {
      assertx(unit->origFilepath() == job.path);
    }
  }
};

}

struct UnitPreloader::Impl {
  explicit Impl(int numThreads)
    : dispatcher(numThreads, numThreads, 0, false, nullptr)
  {}

  JobQueueDispatcher<UnitLoadWorker> dispatcher;
};

UnitPreloader::UnitPreloader(int numThreads)
  : m_impl(std::make_unique<Impl>(std::max(1, numThreads))) {
  m_impl->dispatcher.start();
}

UnitPreloader::~UnitPreloader() {
  try {
    wait();
  } catch (...) {
  }
}

void UnitPreloader::enqueue(StringData* path, Unit** result) {
  assertx(m_impl);
  assertx(path && path->isStatic());
  if (result) *result = nullptr;
  m_impl->dispatcher.enqueue({path, result});
}

void UnitPreloader::wait() {
  auto impl = std::move(m_impl);
  if (impl) impl->dispatcher.stop();
}

void mergeUnits(std::vector<Unit*>& units, int numWorkers) {
  if (units.empty()) return;
  numWorkers = std::max(1, numWorkers);

  // Compute a batch size that causes each thread to process approximately 16
  // batches. Even if the batches are somewhat imbalanced in what they contain,
  // the straggler workers are very unlikely to take more than 10% longer than
  // the first worker to finish.
  auto const batchSize =
    std::max(units.size() / numWorkers / 16, size_t{1});
  std::atomic<size_t> index{0};
  std::atomic<uint32_t> currNode{0};
  std::vector<std::unique_ptr<VMWorker>> workers;
  workers.reserve(numWorkers);
  SCOPE_EXIT {
    for (auto& worker : workers) {
      try {
        worker->waitForEnd();
      } catch (...) {
      }
    }
  };

  for (auto worker = 0; worker < numWorkers; ++worker) {
    WorkerSpec spec;
    spec.numaNode = next_numa_node(currNode);
    workers.emplace_back(std::make_unique<VMWorker>(
      spec,
      [&, node = spec.numaNode] {
        ProfileNonVMThread nonVM;
#if USE_JEMALLOC
        if (auto arena = next_extra_arena(node)) {
          arena->bindCurrentThread();
        }
#else
        (void)node;
#endif
        HphpSession session{Treadmill::SessionKind::PreloadRepo};
        while (true) {
          auto const begin = index.fetch_add(batchSize);
          auto const end = std::min(begin + batchSize, units.size());
          if (begin >= end) break;
          for (auto i = begin; i < end; ++i) {
            auto& unit = units[i];
            if (!unit) continue;
            try {
              unit->merge();
            } catch (...) {
              unit = nullptr;
            }
          }
        }
      }
    ));
  }
  for (auto& worker : workers) worker->start();
  for (auto& worker : workers) worker->waitForEnd();
}

}
