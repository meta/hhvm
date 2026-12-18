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

#include <cinttypes>
#include <map>
#include <functional>

#include "hphp/util/rds-local.h"

#include "hphp/runtime/base/code-coverage.h"
#include "hphp/runtime/base/request-id.h"
#include "hphp/runtime/base/request-injection-data.h"
#include "hphp/runtime/base/surprise-flags.h"

namespace HPHP {

struct MemoryManager;
struct Profiler;
struct CodeCoverage;
struct DebuggerHook;
struct c_WaitableWaitHandle;

//////////////////////////////////////////////////////////////////////

struct RequestInfo {
  enum Executing {
    Idling,
    RuntimeFunctions,
    ExtensionFunctions,
    UserFunctions,
    NetworkIO,
  };

  static void GetExecutionSamples(std::map<Executing, int>& counts);
  static void ExecutePerRequest(std::function<void(RequestInfo*)> f);

  /*
   * Send POSIX signal to all worker threads.
   */
  static void BroadcastSignal(int signo);
  static RDS_LOCAL_NO_CHECK(RequestInfo, s_requestInfo);

  /*
   * Actively kill inflight requests when memory is tight.  Some or all ongoing
   * request will terminate with fatal error.  No more than maxToKill requests
   * will be killed.
   */
  static void InvokeOOMKiller(int maxToKill);

  /*
   * This is the amount of "slack" in stack usage checks - if the stack pointer
   * gets within this distance from the end (minus overhead), throw an infinite
   * recursion exception.
   */
  static constexpr int StackSlack = 1024 * 1024;
  static thread_local uintptr_t s_stackLimitWithSlack;

  /*
   * Since this is often used as a static global, we want to do anything that
   * might try to access RequestInfo::s_requestInfo here instead of in the
   * constructor.
   */
  void threadInit();

  void onSessionInit(RequestId id, RequestId root_req_id = RequestId());
  void onSessionExit();

  /*
   * Setting the pending exception.
   */
  void setPendingException(Exception*);

  void setRootRequestId(RequestId root_req_id) {
    m_root_req_id = root_req_id;
  }
  RequestId getRootRequestId() {
    return m_root_req_id;
  }

  static bool valid(RequestInfo*);

  static size_t OOMKillThreshold() {
    return s_OOMKillThreshold.load(std::memory_order_acquire);
  }
  static void setOOMKillThreshold(size_t t) {
    s_OOMKillThreshold.store(t, std::memory_order_release);
  }

  RequestInfo();
  ~RequestInfo();

  ////////////////////////////////////////////////////////////////////

  /* Unique request ID */
  RequestId m_id;

  /* 
   * Request ID of the original hhvmwork request ID 
   * from which the current request was recursively triggered 
   */
  RequestId m_root_req_id;

  RequestInjectionData m_reqInjectionData;

  CodeCoverage m_coverage;

  /* Set by DebuggerHook::attach(). */
  DebuggerHook* m_debuggerHook{nullptr};

  /* A C++ exception which will be thrown by the next surprise check. */
  Exception* m_pendingException{nullptr};

  Executing m_executing{Idling};

  /* Higher numbers would reduce the chance of getting OOM killed. */
  uint32_t m_OOMMultiplier{1};

private:
  static std::atomic_size_t s_OOMKillThreshold;
};

//////////////////////////////////////////////////////////////////////

/*
 * Access to the running requests's RequestInfo and RequestInjectionData.
 */

inline RequestInfo& RI() {
  return *RequestInfo::s_requestInfo;
}

inline RequestInjectionData& RID() {
  return RI().m_reqInjectionData;
}

//////////////////////////////////////////////////////////////////////

void raise_infinite_recursion_error();

inline void* stack_top_ptr() {
  DECLARE_FRAME_POINTER(fp);
  return fp;
}

NEVER_INLINE void* stack_top_ptr_conservative();

inline bool stack_in_bounds() {
  return uintptr_t(stack_top_ptr()) >= RequestInfo::s_stackLimitWithSlack;
}

/*
 * Raises an error when infinite recursion is detected.
 *
 * It's recommended to use check_recursion_throw() instead of this, as raising
 * an error will use much more stack than throwing an exception, making this
 * have a higher chance of blowing out what little stack the thread has left.
 */
inline void check_recursion_error() {
  if (LIKELY(stack_in_bounds())) return;
  raise_infinite_recursion_error();
}

/* Throws exception when infinite recursion is detected. */
inline void check_recursion_throw() {
  if (LIKELY(stack_in_bounds())) return;
  throw Exception("Maximum stack size reached");
}

size_t handle_request_surprise(c_WaitableWaitHandle* wh = nullptr,
                               size_t mask = kSurpriseFlagMask);

/*
 * Check and handle non-safepoint surprise conditions.
 *
 * The intended use case for this helper is for instrumenting resource exceeded
 * checks within an unbounded operation implemented in C++, like array
 * unserialization or JSON decoding.
 */
inline void check_non_safepoint_surprise() {
  if (UNLIKELY(stackLimitAndSurprise().getFlag(NonSafepointFlags))) {
    handle_request_surprise(nullptr, NonSafepointFlags);
  }
}

//////////////////////////////////////////////////////////////////////

/**
 * Cancel the request timeout when created, restart the request timeout when
 * destroyed.
 */
struct TimeoutSuspender {
  TimeoutSuspender() : m_timeoutSeconds{RID().getTimeout()} {
    RID().setTimeout(0);
  }
  ~TimeoutSuspender() {
    RID().setTimeout(m_timeoutSeconds);
  }

  TimeoutSuspender(const TimeoutSuspender&) = delete;
  TimeoutSuspender& operator=(const TimeoutSuspender&) = delete;
  TimeoutSuspender(TimeoutSuspender&&) = delete;
  TimeoutSuspender& operator=(TimeoutSuspender&&) = delete;

private:
  int m_timeoutSeconds{0};
};

}
