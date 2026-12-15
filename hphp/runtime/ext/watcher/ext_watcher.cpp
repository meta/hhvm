/*
   +----------------------------------------------------------------------+
   | HipHop for PHP                                                       |
   +----------------------------------------------------------------------+
   | Copyright (c) 2010-2015 Facebook, Inc. (http://www.facebook.com)     |
   | Copyright (c) 1997-2010 The PHP Group                                |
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

#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <folly/json/dynamic.h>
#include <fmt/core.h>
#include <folly/ExceptionWrapper.h>
#include <folly/Executor.h>
#include <folly/futures/Future.h>
#include <folly/io/async/EventBase.h>
#include <folly/io/async/ScopedEventBaseThread.h>
#include <folly/json/json.h>

#include <watchman/cppclient/WatchmanClient.h>

#include <hphp/runtime/base/datatype.h>
#include <hphp/runtime/base/array-iterator.h>
#include "hphp/runtime/base/array-init.h"
#include "hphp/runtime/base/unit-cache.h"
#include "hphp/runtime/ext/asio/asio-external-thread-event.h"
#include "hphp/runtime/ext/extension.h"
#include "hphp/runtime/ext/watcher/watcher-options.h"

#ifdef HHVM_WATCHER_EDEN
#include <folly/executors/GlobalExecutor.h>

#include "hphp/runtime/ext/watcher/eden-watcher.h"
#endif

/* Threading, Locking, and Data-Sharing Notes
 *
 * As there is a bunch of data shared between all these contexts we follow a few
 * rules to keep things sane:
 *
 * - All shared data are covered by a single mutex: s_sharedDataMutex.
 *
 * - Unless explicitly noted in comments, entry points from asynchronous sources
 *   (HHVM calls, callbacks, etc.) immediately lock the global mutex and hold it
 *   for their lifetime. Therefore all other functions/methods assume by default
 *   the lock is held apart from some explicit exceptions.
 *
 * - All IO/Watchman operations are run asynchronously and for this reason most
 *   of the HHVM visible API returns Awaitables.
 *
 * - All IO/Watchman asynchronous call-backs are handled on a single thread +
 *   event-base managed by a singleton of WatchmanThreadEventBase. This
 *   automatically locks the global mutex around all ASYNC callbacks and
 *   guarantees serial execution in FIFO order.
 *
 * - The user specified PHP-callback on subsription update is executed in a
 *   fresh AsyncFunc thread. This avoids running this potentially slow operation
 *   in the IO/Watchamn thread.
 *
 * Code in this module may be executed in one of 4 possible thread contexts:
 *
 * - Code called from arbitrary PHP-user requests (PHP).
 *
 * - In an AsyncFunc thread (PHP-CALLBACK).
 *
 * - In a folly event base thread managed by WatchmanThreadEventBase (ASYNC).
 *
 * - HHVM initialization (INIT) - musn't use PHP exception throwing!
 *
 * All methods, functions, and lambdas indicate which of these contexts they are
 * executed from and whether they are an entry-point from that context. If code
 * is an entry-point it should either grab a lock immediately or explain why
 * not. Non entry-points assume they have a lock unless explicitly stated.
 *
 * All data is worked on using STL/folly types. Arguments coming in from PHP are
 * immediately converted to their STL equivelants. All data going out are
 * converted from STL types as late as possible.
 */

namespace HPHP {
namespace Watcher {
namespace {

// Lock covering all Watchman global data - this needs to be grabbed in
// any direct entries from HHVM.
std::mutex s_sharedDataMutex;

// Class to execute short-run Watchman related callbacks in serial order. Long-
// running Watchman subscription callbacks are run as AsyncFunc threads
// initiated from this thread.
struct WatcherThreadEventBase : folly::Executor {
  WatcherThreadEventBase() :
    m_eventThread([this] {
        // We don't have/need a lock here as we don't use any shared data.
        m_eventBase.loopForever();
      })
  { }

  // (INIT)
  ~WatcherThreadEventBase() override {
    drain();
    m_eventBase.terminateLoopSoon();
    m_eventThread.join();
  }

    // (PHP)
  void add(folly::Func f) override {
    m_eventBase.add([f = std::move(f)] () mutable { // (ASYNC entry-point)
      std::lock_guard<std::mutex> g(s_sharedDataMutex);
      f();
    });
  }

  // (INIT)
  void drain() {
    // assume EventBases execute queue in FIFO order
    getEventBase().runInEventBaseThreadAndWait([] {});
  }

  // (PHP)
  folly::EventBase& getEventBase() {
    return m_eventBase;
  }

  // (PHP / INIT) Methods for singleton functionality. Folly's Singleton
  // implementation doesn't seem to fit here as it's built around shared_ptrs,
  // but there is no "shared ownership" of the instance. It's instead owned by
  // the whole process but only after it's created.
  static WatcherThreadEventBase* Get() {
    if (!s_wmTEB) {
      s_wmTEB = new WatcherThreadEventBase();
    }
    return s_wmTEB;
  }

  // (INIT)
  static void Free() {
    delete s_wmTEB;
    s_wmTEB = nullptr;
  }

  // (INIT)
  static bool Exists() {
    return !!s_wmTEB;
  }

 private:
  folly::EventBase m_eventBase;
  std::thread m_eventThread;

  static WatcherThreadEventBase* s_wmTEB;
};

WatcherThreadEventBase* WatcherThreadEventBase::s_wmTEB{nullptr};

/**
 * Convert a `folly::dynamic` into an `HPHP::TypedValue`.
 */
TypedValue makeTV(const folly::dynamic& data) {
  switch (data.type()) {
    case folly::dynamic::NULLT:
      return make_tv<KindOfNull>();
    case folly::dynamic::BOOL:
      return make_tv<KindOfBoolean>(data.getBool());
    case folly::dynamic::DOUBLE:
      return make_tv<KindOfDouble>(data.getDouble());
    case folly::dynamic::INT64:
      return make_tv<KindOfInt64>(data.getInt());
    case folly::dynamic::STRING:
      return make_tv<KindOfString>(StringData::Make(data.getString()));
    case folly::dynamic::ARRAY:
    {
      VecInit res{data.size()};
      for (auto const& v : data) {
        res.append(makeTV(v));
      }
      return make_tv<KindOfVec>(res.create());
    }
    case folly::dynamic::OBJECT:
    {
      DictInit res{data.size()};
      for (auto const& [k, v] : data.items()) {
        switch (k.type()) {
          case folly::dynamic::INT64:
            res.set(k.getInt(), makeTV(v));
            break;
          case folly::dynamic::STRING:
            res.set(OptString{k.getString()}, makeTV(v));
            break;
          default:
            SystemLib::throwInvalidOperationExceptionObject(fmt::format(
              "folly::dynamic to HPHP::Variant conversion failed! An object's "
              "key was neither an int nor a string. It was {}", k.typeName()));
        }
      }
      return make_tv<KindOfDict>(res.create());
    }
  }
  not_reached();
}

template <typename T> struct FutureEvent : AsioExternalThreadEvent {
  // (PHP)
  explicit FutureEvent(folly::Future<T>&& future)
  {
    std::move(future).thenTry([this] (folly::Try<T> result) { // (ASYNC)
      if (result.hasException()) {
        m_exception = result.exception();
      } else {
        m_result = std::move(result).value();
      }
      markAsFinished();
    });
  }

 protected:
  // (PHP entry-point) we do not get a lock here as this should only be called
  // after the markAsFinished() above which is the only place mutating the state
  // of the data used here. markAsFinished() can only be called once as it is
  // only called (indirectly) from construction of this object instance.
  void unserialize(TypedValue& result) override {
    if (m_exception) {
      SystemLib::throwInvalidOperationExceptionObject(
        m_exception.what().c_str());
    } else {
      unserializeImpl(result);
    }
  }

 private:
  // (PHP) no lock
  template<typename U = T>
  typename std::enable_if<std::is_same<U, std::string>::value>::type
    unserializeImpl(TypedValue& result)
  {
    tvCopy(make_tv<KindOfString>(StringData::Make(m_result)), result);
  }

  // (PHP) no lock
  template<typename U = T>
  typename std::enable_if<std::is_same<U, folly::Unit>::value>::type
    unserializeImpl(TypedValue& result)
  {
    tvCopy(make_tv<KindOfNull>(), result);
  }

  // (PHP) no lock
  template<typename U = T>
  typename std::enable_if<std::is_same<U, bool>::value>::type
    unserializeImpl(TypedValue& result)
  {
    tvCopy(make_tv<KindOfBoolean>(m_result), result);
  }

  // (PHP) no lock
  template<typename U = T>
  typename std::enable_if<std::is_same<U, folly::dynamic>::value>::type
    unserializeImpl(TypedValue& result)
  {
    tvCopy(makeTV(m_result), result);
  }

  T m_result;
  folly::exception_wrapper m_exception;
};

// (PHP) Makes a new WatchmanClient.
folly::Future<std::shared_ptr<watchman::WatchmanClient>>
getWatchmanClientForSocket(const std::string& socket_path) {
  auto socket =
    socket_path.size() ? socket_path : folly::Optional<std::string>();
  auto client = std::make_shared<watchman::WatchmanClient>(
    &(WatcherThreadEventBase::Get()->getEventBase()),
    std::move(socket),
    WatcherThreadEventBase::Get(),
    [](folly::exception_wrapper& /*ex*/) { /* (ASYNC) error handler */ }
  );
  return client->connect()
    .via(WatcherThreadEventBase::Get())
    .thenValue([client](const folly::dynamic& /*connect_info*/) {
      // (ASYNC)
      return client;
    });
}

// (PHP entry-point)
Object HHVM_FUNCTION(HH_watcher_query,
  const Variant& watcher_options,
  const Variant& clock
) {
  std::lock_guard<std::mutex> g(s_sharedDataMutex);
  if (!watcher_options.isDict()) {
    return null_object;
  }

  auto options = WatcherOptions{watcher_options, clock};

  auto dynamic_query = options.watchmanQuery();

  auto res_future = getWatchmanClientForSocket(options.socket_path)
    .thenValue([dynamic_query] (std::shared_ptr<watchman::WatchmanClient> client) {
      return client->run(dynamic_query)
         .via(WatcherThreadEventBase::Get())
         // pass client shared_ptr through to keep client alive
         .thenValue([client] (const folly::dynamic& result) {
           return std::string(toJson(result).data());
         });
    });
  return Object{
    (new FutureEvent<std::string>(std::move(res_future)))->getWaitHandle()
  };
}

Object HHVM_FUNCTION(HH_watcher_get_clock,
  const Variant& watcher_options
) {
  std::lock_guard<std::mutex> g(s_sharedDataMutex);

  auto options = WatcherOptions{watcher_options, Variant{Variant::NullInit{}}};

  std::string root;
  auto const* repo_options = g_context->getRepoOptionsForRequest();
  if (options.root.has_value()) {
    root = options.root.value();
  } else {
    root = repo_options != nullptr ? repo_options->dir().native() : ".";
  }

  auto dynamic_query = folly::dynamic::array("clock", root);

  auto res_future = getWatchmanClientForSocket(options.socket_path)
    .thenValue([dynamic_query] (std::shared_ptr<watchman::WatchmanClient> client) {
      // (ASYNC)
      return client->run(dynamic_query)
        .via(WatcherThreadEventBase::Get())
        // pass client shared_ptr through to keep client alive
        .thenValue([client] (const folly::dynamic& result) {
          auto clock = result["clock"];
          if (result.isObject() && result["clock"].isString()) {
            return WatcherClock::fromClock(WatcherClockType::SINCE, result["clock"].getString()).toString();
          }
          return std::string("");
        });
    });
  return Object{
    (new FutureEvent<std::string>(std::move(res_future)))->getWaitHandle()
  };
}


#ifdef HHVM_WATCHER_EDEN
bool s_edenEnabled{false};
std::string s_edenSocket;

// (PHP) Copy request-owned values before passing them to an Eden coroutine.
bool copyEdenValue(const TypedValue& tv, folly::dynamic& out, size_t depth = 0) {
  if (depth > 2) return false;
  if (tvIsNull(tv)) {
    out = nullptr;
    return true;
  }
  if (tvIsBool(tv)) {
    out = bool(tv.m_data.num);
    return true;
  }
  if (tvIsInt(tv)) {
    out = tv.m_data.num;
    return true;
  }
  if (tvIsString(tv)) {
    out = tv.m_data.pstr->toCppString();
    return true;
  }
  if (tvIsVec(tv)) {
    out = folly::dynamic::array();
    bool valid = true;
    IterateV(tv.m_data.parr, [&](TypedValue value) {
      if (!valid) return;
      folly::dynamic copied;
      valid = copyEdenValue(value, copied, depth + 1);
      if (valid) out.push_back(std::move(copied));
    });
    return valid;
  }
  if (tvIsDict(tv)) {
    out = folly::dynamic::object();
    bool valid = true;
    IterateKV(tv.m_data.parr, [&](TypedValue key, TypedValue value) {
      if (!valid) return;
      folly::dynamic copiedKey;
      folly::dynamic copiedValue;
      valid = copyEdenValue(key, copiedKey, depth + 1) &&
        copyEdenValue(value, copiedValue, depth + 1);
      if (valid) out.insert(std::move(copiedKey), std::move(copiedValue));
    });
    return valid;
  }
  return false;
}

folly::coro::Task<folly::dynamic> edenArgumentError() {
  co_return folly::dynamic::object("error", folly::dynamic::object(
    "category", "argument")(
    "message", "Expected null, bool, int, string, vec, or dict EdenFS arguments"));
}

Object edenWaitHandle(folly::coro::Task<folly::dynamic> task) {
  auto executor = folly::getGlobalCPUExecutor();
  auto future = folly::coro::co_withExecutor(executor, std::move(task))
    .start().via(std::move(executor));
  return Object{
    (new FutureEvent<folly::dynamic>(std::move(future)))->getWaitHandle()
  };
}
#endif

void requireEdenWatcher() {
#ifdef HHVM_WATCHER_EDEN
  if (s_edenEnabled) return;
#endif
  SystemLib::throwInvalidOperationExceptionObject(
    "The EdenFS watcher backend is not enabled on this HHVM runtime");
}

bool HHVM_FUNCTION(HH_watcher_eden_enabled) {
#ifdef HHVM_WATCHER_EDEN
  return s_edenEnabled;
#else
  return false;
#endif
}

Object HHVM_FUNCTION(HH_watcher_eden_get_clock, StringArg repoRoot) {
  requireEdenWatcher();
#ifdef HHVM_WATCHER_EDEN
  return edenWaitHandle(edenGetPosition(s_edenSocket, repoRoot->toCppString()));
#else
  (void)repoRoot;
  return null_object;
#endif
}

Object HHVM_FUNCTION(HH_watcher_eden_changes_since,
  StringArg mountRoot,
  StringArg clock
) {
  requireEdenWatcher();
#ifdef HHVM_WATCHER_EDEN
  return edenWaitHandle(edenChangesSince(
    s_edenSocket, mountRoot->toCppString(), clock->toCppString()));
#else
  (void)mountRoot;
  (void)clock;
  return null_object;
#endif
}

Object HHVM_FUNCTION(HH_watcher_eden_get_journal_position,
  StringArg mountRoot
) {
  requireEdenWatcher();
#ifdef HHVM_WATCHER_EDEN
  return edenWaitHandle(edenGetJournalPosition(
    s_edenSocket, mountRoot->toCppString()));
#else
  (void)mountRoot;
  return null_object;
#endif
}

Object HHVM_FUNCTION(HH_watcher_eden_changes_since_v2,
  StringArg mountRoot,
  const Variant& fromPosition,
  const Variant& options
) {
  requireEdenWatcher();
#ifdef HHVM_WATCHER_EDEN
  folly::dynamic ownedPosition;
  folly::dynamic ownedOptions;
  if (!copyEdenValue(*fromPosition.asTypedValue(), ownedPosition) ||
      !copyEdenValue(*options.asTypedValue(), ownedOptions)) {
    return edenWaitHandle(edenArgumentError());
  }
  return edenWaitHandle(edenChangesSinceV2(
    s_edenSocket, mountRoot->toCppString(),
    std::move(ownedPosition), std::move(ownedOptions)));
#else
  (void)mountRoot;
  (void)fromPosition;
  (void)options;
  return null_object;
#endif
}

Object HHVM_FUNCTION(HH_watcher_eden_get_scm_status_between_revisions,
  StringArg mountRoot,
  StringArg oldCommit,
  StringArg newCommit
) {
  requireEdenWatcher();
#ifdef HHVM_WATCHER_EDEN
  return edenWaitHandle(edenScmStatusBetweenRevisions(
    s_edenSocket, mountRoot->toCppString(),
    oldCommit->toCppString(), newCommit->toCppString()));
#else
  (void)mountRoot;
  (void)oldCommit;
  (void)newCommit;
  return null_object;
#endif
}

Object HHVM_FUNCTION(HH_watcher_eden_get_working_copy_scm_status,
  StringArg mountRoot,
  StringArg parentCommit
) {
  requireEdenWatcher();
#ifdef HHVM_WATCHER_EDEN
  return edenWaitHandle(edenWorkingCopyScmStatus(
    s_edenSocket, mountRoot->toCppString(), parentCommit->toCppString()));
#else
  (void)mountRoot;
  (void)parentCommit;
  return null_object;
#endif
}

struct WatcherExtension final : Extension {
  WatcherExtension() : Extension("watcher", "1", "scm_client_infra") {}

  void moduleRegisterNative() override {
    HHVM_FALIAS(HH\\watcher_eden_enabled, HH_watcher_eden_enabled);
    HHVM_FALIAS(HH\\watcher_eden_get_clock, HH_watcher_eden_get_clock);
    HHVM_FALIAS(HH\\watcher_eden_changes_since, HH_watcher_eden_changes_since);
    HHVM_FALIAS(HH\\watcher_eden_get_journal_position,
                HH_watcher_eden_get_journal_position);
    HHVM_FALIAS(HH\\watcher_eden_changes_since_v2,
                HH_watcher_eden_changes_since_v2);
    HHVM_FALIAS(HH\\watcher_eden_get_scm_status_between_revisions,
                HH_watcher_eden_get_scm_status_between_revisions);
    HHVM_FALIAS(HH\\watcher_eden_get_working_copy_scm_status,
                HH_watcher_eden_get_working_copy_scm_status);
    HHVM_FALIAS(HH\\watcher_query, HH_watcher_query);
    HHVM_FALIAS(HH\\watcher_get_clock, HH_watcher_get_clock);
  }

  void moduleShutdown() override {
    WatcherThreadEventBase::Get()->drain();
    WatcherThreadEventBase::Free();
  }

  bool moduleEnabled() const override {
    return m_enabled;
  }

  void moduleLoad(const IniSetting::Map& ini, Hdf config) override {
    m_enabled = Config::GetBool(ini, config, "watcher.enable", true);
#ifdef HHVM_WATCHER_EDEN
    s_edenSocket = Config::GetString(ini, config, "watcher.eden_socket", "");
    s_edenEnabled = s_edenSocket.starts_with('/') &&
      s_edenSocket.find('\0') == std::string::npos &&
      Config::GetBool(ini, config, "watcher.enable_eden", false);
#endif
  }

 private:
  bool m_enabled{true};
};

WatcherExtension s_watcher;

} // namespace
} // namespace Watcher
} // namespace HPHP
