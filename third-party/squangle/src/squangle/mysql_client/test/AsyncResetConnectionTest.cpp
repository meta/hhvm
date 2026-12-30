/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * All rights reserved.
 *
 * This source code is licensed under the BSD-style license found in the
 * LICENSE file in the root directory of this source tree.
 */

//
// Covers ~AsyncConnection's reset-before-close path: when a connection is
// destroyed with enableResetConnBeforeClose(), the destructor moves the
// connection into a clone and runs COM_RESET_CONNECTION on it. If the reset
// times out, the connection must be closed rather than recycled to the pool
// with the reset's reply still outstanding.
//
// A live server is required because the reset runs through the real
// MysqlConnection, below the InternalConnection layer the mocks implement.
// The server here is minimal on purpose: a unix socket (no TCP, so the test
// runs under network isolation), a static handshake, and just enough of the
// command phase to answer or stall COM_RESET_CONNECTION.
//

#include <gtest/gtest.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include <folly/stop_watch.h>

#include "squangle/base/ConnectionKey.h"
#include "squangle/mysql_client/AsyncMysqlClient.h"
#include "squangle/mysql_client/ConnectOperation.h"
#include "squangle/mysql_client/ConnectionHolder.h"
#include "squangle/mysql_client/ConnectionOptions.h"
#include "squangle/mysql_client/Operation.h"

namespace facebook::common::mysql_client::test {
namespace {

using namespace std::chrono_literals;

// MySQL command bytes the server needs to recognize.
constexpr uint8_t kComQuit = 0x01;
constexpr uint8_t kComResetConnection = 0x1f;

// CLIENT_* capability flags the greeting advertises. Deliberately no SSL or
// auth-switch plugin, so the handshake is a single round trip.
constexpr uint32_t kClientLongPassword = 0x00000001;
constexpr uint32_t kClientLongFlag = 0x00000004;
constexpr uint32_t kClientProtocol41 = 0x00000200;
constexpr uint32_t kClientSecureConnection = 0x00008000;
constexpr uint32_t kClientPluginAuth = 0x00080000;

void appendLE16(std::string& out, uint16_t v) {
  out.push_back(static_cast<char>(v & 0xff));
  out.push_back(static_cast<char>((v >> 8) & 0xff));
}

void appendLE32(std::string& out, uint32_t v) {
  out.push_back(static_cast<char>(v & 0xff));
  out.push_back(static_cast<char>((v >> 8) & 0xff));
  out.push_back(static_cast<char>((v >> 16) & 0xff));
  out.push_back(static_cast<char>((v >> 24) & 0xff));
}

template <typename Pred>
bool pollUntil(const Pred& pred, std::chrono::milliseconds timeout) {
  folly::stop_watch<std::chrono::milliseconds> sw;
  while (!pred()) {
    if (sw.elapsed(timeout)) {
      return false;
    }
    // sleep override
    std::this_thread::sleep_for(5ms);
  }
  return true;
}

// Minimal in-process MySQL server over a unix socket. Serves a single
// connection: static greeting, discarded auth response, then the command
// phase. All client-visible state is atomic; the serving thread is joined on
// destruction.
class FakeMysqlServer {
 public:
  enum class ResetBehavior { ReplyOk, Stall };

  explicit FakeMysqlServer(ResetBehavior resetBehavior)
      : resetBehavior_(resetBehavior) {
    char dirTemplate[] = "/tmp/squangle-reset-test-XXXXXX";
    if (mkdtemp(dirTemplate) == nullptr) {
      throw std::runtime_error("mkdtemp failed");
    }
    dir_ = dirTemplate;
    path_ = dir_ + "/mysql.sock";

    listenFd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listenFd_ < 0) {
      throw std::runtime_error("socket failed");
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    path_.copy(addr.sun_path, sizeof(addr.sun_path) - 1);
    if (bind(listenFd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) !=
            0 ||
        listen(listenFd_, 1) != 0) {
      throw std::runtime_error("bind/listen failed");
    }
    thread_ = std::thread([this] { serve(); });
  }

  ~FakeMysqlServer() {
    stop_ = true;
    // Unblock the serving thread if it is parked in accept/recv, then join it
    // before unlinking the socket.
    if (listenFd_ >= 0) {
      shutdown(listenFd_, SHUT_RDWR);
      close(listenFd_);
    }
    int conn = connFd_.exchange(-1);
    if (conn >= 0) {
      shutdown(conn, SHUT_RDWR);
      close(conn);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    unlink(path_.c_str());
    rmdir(dir_.c_str());
  }

  const std::string& socketPath() const {
    return path_;
  }

  bool sawReset() const {
    return sawReset_;
  }

  bool waitForDisconnect(std::chrono::milliseconds timeout) const {
    return pollUntil([&]() { return disconnected_.load(); }, timeout);
  }

 private:
  struct Packet {
    std::string payload;
    uint8_t seq{0};
  };

  static bool readExact(int fd, char* buf, size_t n) {
    while (n > 0) {
      ssize_t r = recv(fd, buf, n, 0);
      if (r < 0) {
        if (errno == EINTR) {
          continue;
        }
        return false;
      }
      if (r == 0) {
        return false;
      }
      buf += r;
      n -= r;
    }
    return true;
  }

  // Reads one logical packet, reassembling multi-packet payloads. Returns
  // nullopt on EOF or error.
  static std::optional<Packet> readPacket(int fd) {
    Packet packet;
    packet.seq = 0;
    bool first = true;
    for (;;) {
      char header[4];
      if (!readExact(fd, header, sizeof(header))) {
        return std::nullopt;
      }
      auto len = static_cast<uint32_t>(header[0] & 0xff) |
          (static_cast<uint32_t>(header[1] & 0xff) << 8) |
          (static_cast<uint32_t>(header[2] & 0xff) << 16);
      if (first) {
        packet.seq = static_cast<uint8_t>(header[3]);
        first = false;
      }
      std::string chunk(len, '\0');
      if (!readExact(fd, chunk.data(), len)) {
        return std::nullopt;
      }
      packet.payload += chunk;
      if (len < 0xffffff) {
        return packet;
      }
    }
  }

  static void sendPacket(int fd, const std::string& payload, uint8_t seq) {
    std::string packet;
    auto len = static_cast<uint32_t>(payload.size());
    packet.push_back(static_cast<char>(len & 0xff));
    packet.push_back(static_cast<char>((len >> 8) & 0xff));
    packet.push_back(static_cast<char>((len >> 16) & 0xff));
    packet.push_back(static_cast<char>(seq));
    packet += payload;
    size_t sent = 0;
    while (sent < packet.size()) {
      ssize_t r = send(fd, packet.data() + sent, packet.size() - sent, 0);
      if (r < 0) {
        if (errno == EINTR) {
          continue;
        }
        return;
      }
      sent += r;
    }
  }

  static std::string greeting() {
    std::string out;
    out.push_back(10); // protocol version
    out += "8.0.99-fake";
    out.push_back('\0');
    appendLE32(out, 1); // connection id
    out += "12345678"; // auth-plugin-data-part-1
    out.push_back('\0'); // filler
    constexpr uint32_t kCaps = kClientLongPassword | kClientLongFlag |
        kClientProtocol41 | kClientSecureConnection | kClientPluginAuth;
    appendLE16(out, kCaps & 0xffff);
    out.push_back(0x21); // utf8 charset
    appendLE16(out, 0x0002); // autocommit status
    appendLE16(out, (kCaps >> 16) & 0xffff);
    out.push_back(21); // auth-plugin-data length
    out += std::string(10, '\0'); // reserved
    out += "abcdefghijkl"; // auth-plugin-data-part-2
    out.push_back('\0');
    out += "mysql_native_password";
    out.push_back('\0');
    return out;
  }

  static std::string okPayload() {
    // OK header, affected rows, last insert id, status, warnings.
    return {0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00};
  }

  void serve() {
    int conn = accept(listenFd_, nullptr, nullptr);
    if (conn < 0) {
      return;
    }
    connFd_ = conn;

    // Handshake: greeting, auth response (contents ignored), OK.
    sendPacket(conn, greeting(), 0);
    if (!readPacket(conn)) {
      closeConn(conn);
      return;
    }
    sendPacket(conn, okPayload(), 2);

    for (;;) {
      auto packet = readPacket(conn);
      if (!packet || packet->payload.empty()) {
        disconnected_ = true;
        closeConn(conn);
        return;
      }
      uint8_t cmd = static_cast<uint8_t>(packet->payload[0]);
      if (cmd == kComQuit) {
        continue; // EOF follows.
      }
      if (cmd == kComResetConnection) {
        sawReset_ = true;
        if (resetBehavior_ == ResetBehavior::Stall) {
          // Never reply; the client must time out and close.
          continue;
        }
      }
      sendPacket(conn, okPayload(), packet->seq + 1);
    }
  }

  void closeConn(int conn) {
    int expected = conn;
    connFd_.compare_exchange_strong(expected, -1);
    close(conn);
  }

  const ResetBehavior resetBehavior_;
  std::string dir_;
  std::string path_;
  int listenFd_{-1};
  std::atomic<int> connFd_{-1};
  std::atomic<bool> stop_{false};
  std::atomic<bool> sawReset_{false};
  std::atomic<bool> disconnected_{false};
  std::thread thread_;
};

// Records whether a destroyed connection was recycled, and the state it was
// recycled in. The dying callback fires on the client's IO thread.
struct RecycleProbe {
  std::atomic<bool> fired{false};
  std::atomic<bool> reusable{false};
  std::atomic<unsigned int> err{0};

  ConnectionDyingCallback callback() {
    return [&](std::unique_ptr<ConnectionHolder> holder) {
      reusable = holder->isReusable();
      err = holder->getErrno();
      fired = true;
    };
  }
};

std::unique_ptr<Connection> connectWithResetBeforeClose(
    AsyncMysqlClient& client,
    const std::string& socketPath,
    Duration queryTimeout) {
  auto key = std::make_shared<MysqlConnectionKey>(
      "", 0, "", "testuser", "testpass", "", false, socketPath);
  auto op = client.beginConnection(key);
  ConnectionOptions opts;
  opts.setTimeout(10s);
  opts.setQueryTimeout(queryTimeout);
  op->setConnectionOptions(opts);
  op->enableResetConnBeforeClose();
  return blockingConnectHelper(*op);
}

// Each hop waits, so the loop is quiescent on return.
void spinIoThread(AsyncMysqlClient& client, int iterations) {
  for (int i = 0; i < iterations; ++i) {
    client.getEventBase()->runInEventBaseThreadAndWait([]() {});
  }
}

TEST(AsyncResetConnectionTest, TimedOutResetIsNotRecycled) {
  FakeMysqlServer server(FakeMysqlServer::ResetBehavior::Stall);
  AsyncMysqlClient client;
  auto conn = connectWithResetBeforeClose(client, server.socketPath(), 200ms);
  ASSERT_TRUE(conn);
  ASSERT_TRUE(conn->ok());

  RecycleProbe probe;
  conn->setConnectionDyingCallback(probe.callback());
  conn.reset(); // Destroying the connection runs COM_RESET_CONNECTION.

  // The server never answers the reset, so the client must time out and close
  // the connection. The disconnect bounds the wait; the IO-thread flush after
  // it guarantees the reset's completion and teardown have run, so a recycle
  // would have been observed before asserting.
  ASSERT_TRUE(server.waitForDisconnect(10s));
  EXPECT_TRUE(server.sawReset());
  spinIoThread(client, 20);
  EXPECT_FALSE(probe.fired.load());
}

TEST(AsyncResetConnectionTest, CompletedResetIsRecycled) {
  FakeMysqlServer server(FakeMysqlServer::ResetBehavior::ReplyOk);
  AsyncMysqlClient client;
  auto conn = connectWithResetBeforeClose(client, server.socketPath(), 10s);
  ASSERT_TRUE(conn);
  ASSERT_TRUE(conn->ok());

  RecycleProbe probe;
  conn->setConnectionDyingCallback(probe.callback());
  conn.reset();

  // The reset succeeds, so the connection is recycled as usual, error-free.
  ASSERT_TRUE(pollUntil([&]() { return probe.fired.load(); }, 10s));
  EXPECT_TRUE(server.sawReset());
  EXPECT_TRUE(probe.reusable.load());
  EXPECT_EQ(probe.err.load(), 0u);
}

} // namespace
} // namespace facebook::common::mysql_client::test
