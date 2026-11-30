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

#include <memory>
#include <vector>

namespace HPHP {

struct StringData;
struct Unit;

struct UnitPreloader {
  explicit UnitPreloader(int numThreads);
  ~UnitPreloader();

  // Paths must be static. A supplied result slot must stay valid until wait()
  // returns, and receives nullptr if the unit is missing or fails to load.
  // Without a result slot, wait() propagates lookup exceptions.
  // Using a result after wait() relies on the unit cache keeping it alive, as
  // the repo-authoritative cache does.
  void enqueue(StringData* path, Unit** result = nullptr);

  // Drains and joins all workers. Idempotent; enqueue() is invalid afterward.
  void wait();

 private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Merge non-null units in parallel, replacing failed entries with nullptr.
// The vector is not resized or reordered. Units must outlive all workers.
void mergeUnits(std::vector<Unit*>& units, int numWorkers);

}
