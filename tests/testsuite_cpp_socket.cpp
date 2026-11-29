/*****************************************************************************
 * \file      testsuite_cpp_socket.cpp
 * \author    Conny Gustafsson
 * \date      2026-09-12
 * \brief     Unit tests for modern C++ msocket wrapper
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

extern "C"
{
#include "CuTest.h"
#include "test_common.h"
}

#include "msocket_adapter.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
# include <unistd.h>
#endif

namespace
{
class MockSocketListener : public msocket::SocketListener
{
public:
  std::mutex m_mutex;
  std::condition_variable m_cv;
  int connected_calls{0};
  int disconnected_calls{0};
  int data_calls{0};
  std::string last_connected_addr;
  std::uint16_t last_connected_port{0};
  std::vector<std::uint8_t> received_data;
  bool append_mode{false};

  void on_connected(std::string_view address, std::uint16_t port) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    connected_calls++;
    last_connected_addr = std::string(address);
    last_connected_port = port;
    m_cv.notify_all();
  }

  void on_disconnected() override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    disconnected_calls++;
    m_cv.notify_all();
  }

  int on_data_received(const std::uint8_t *data, std::size_t size, std::size_t &parse_len) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    data_calls++;
    if (append_mode)
    {
      received_data.insert(received_data.end(), data, data + size);
    }
    else
    {
      received_data.assign(data, data + size);
    }
    parse_len = size;
    m_cv.notify_all();
    return 0;
  }

  bool wait_connected(int timeout_ms = 2000)
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() { return connected_calls > 0; });
  }

  bool wait_disconnected(int timeout_ms = 2000)
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() { return disconnected_calls > 0; });
  }

  bool wait_bytes(std::size_t expected, int timeout_ms = 2000)
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_cv.wait_for(
      lock, std::chrono::milliseconds(timeout_ms), [&]() { return received_data.size() >= expected; });
  }
};

class EchoConnListener : public msocket::SocketListener
{
public:
  msocket::Socket *sock{nullptr};
  std::mutex m_mutex;
  std::condition_variable m_cv;
  int disconnected_calls{0};
  int data_calls{0};
  bool fail_on_data{false};
  bool close_on_data{false};

  explicit EchoConnListener(msocket::Socket *s) : sock(s) {}

  void on_disconnected() override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    disconnected_calls++;
    m_cv.notify_all();
  }

  int on_data_received(const std::uint8_t *data, std::size_t size, std::size_t &parse_len) override
  {
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      data_calls++;
    }
    if (fail_on_data)
    {
      parse_len = 0;
      return static_cast<int>(MSOCKET_GENERIC_ERROR);
    }
    if (close_on_data)
    {
      parse_len = size;
      if (sock != nullptr)
      {
        sock->close();
      }
      return 0;
    }
    if (sock != nullptr)
    {
      int rc = sock->send(data, size);
      if (rc != 0)
      {
        parse_len = 0;
        return rc;
      }
    }
    parse_len = size;
    return 0;
  }

  bool wait_disconnected(int timeout_ms = 2000)
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() { return disconnected_calls > 0; });
  }
};

class FramedEchoListener : public msocket::SocketListener
{
public:
  msocket::Socket *sock{nullptr};
  std::mutex m_mutex;
  std::condition_variable m_cv;
  int frames_received{0};
  int hints_emitted{0};

  explicit FramedEchoListener(msocket::Socket *s) : sock(s) {}

  int on_data_received(
    const std::uint8_t *data, std::size_t size, std::size_t &parse_len, std::size_t &msg_size_hint) override
  {
    if (size < 4u)
    {
      parse_len = 0;
      msg_size_hint = 4u;
      std::lock_guard<std::mutex> lock(m_mutex);
      hints_emitted++;
      return 0;
    }
    std::uint32_t body_len = static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8u) |
      (static_cast<std::uint32_t>(data[2]) << 16u) | (static_cast<std::uint32_t>(data[3]) << 24u);
    std::size_t total = 4u + static_cast<std::size_t>(body_len);
    if (size < total)
    {
      parse_len = 0;
      msg_size_hint = total;
      std::lock_guard<std::mutex> lock(m_mutex);
      hints_emitted++;
      return 0;
    }
    if (sock != nullptr)
    {
      (void)sock->send(data + 4u, body_len);
    }
    parse_len = total;
    msg_size_hint = 0u;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      frames_received++;
      m_cv.notify_all();
    }
    return 0;
  }
};

class MockLegacyHandler : public msocket::Handler
{
public:
  std::mutex m_mutex;
  std::condition_variable m_cv;
  int accepted_calls{0};
  int connected_calls{0};
  int disconnected_calls{0};
  int data_calls{0};
  std::string received_msg;
  msocket_t *accepted_raw{nullptr};

  void socket_accepted(msocket_server_t *server, msocket_t *accepted_socket) override
  {
    (void)server;
    std::lock_guard<std::mutex> lock(m_mutex);
    accepted_calls++;
    accepted_raw = accepted_socket;
    m_cv.notify_all();
  }

  void socket_connected(const std::string &address, std::uint16_t port) override
  {
    (void)address;
    (void)port;
    std::lock_guard<std::mutex> lock(m_mutex);
    connected_calls++;
    m_cv.notify_all();
  }

  void socket_disconnected() override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    disconnected_calls++;
    m_cv.notify_all();
  }

  int socket_data_received(const std::uint8_t *data, std::size_t data_size, std::size_t &parse_len) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    data_calls++;
    received_msg.append(reinterpret_cast<const char *>(data), data_size);
    parse_len = data_size;
    m_cv.notify_all();
    return 0;
  }
};

class MockServerListener : public msocket::ServerListener
{
public:
  std::mutex m_mutex;
  std::condition_variable m_cv;
  int accept_calls{0};
  std::unique_ptr<msocket::Socket> accepted_socket;

  void on_connection_accepted(std::unique_ptr<msocket::Socket> socket) override
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    accept_calls++;
    accepted_socket = std::move(socket);
    m_cv.notify_one();
  }

  std::unique_ptr<msocket::Socket> wait_accept(int timeout_ms = 2000)
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    bool ok = m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() { return accepted_socket != nullptr; });
    if (!ok)
    {
      return nullptr;
    }
    return std::move(accepted_socket);
  }
};

class MultiEchoServerListener : public msocket::ServerListener
{
public:
  struct ConnEntry
  {
    std::unique_ptr<msocket::Socket> sock;
    std::unique_ptr<EchoConnListener> listener;
  };

  std::mutex m_mutex;
  std::condition_variable m_cv;
  std::vector<std::unique_ptr<ConnEntry>> conns;
  std::atomic<int> accepted_count{0};

  void on_connection_accepted(std::unique_ptr<msocket::Socket> socket) override
  {
    auto entry = std::make_unique<ConnEntry>();
    entry->sock = std::move(socket);
    entry->listener = std::make_unique<EchoConnListener>(entry->sock.get());
    entry->sock->set_listener(entry->listener.get());
    entry->sock->start_io();
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      conns.push_back(std::move(entry));
      accepted_count.fetch_add(1);
      m_cv.notify_all();
    }
  }

  void close_all()
  {
    std::vector<std::unique_ptr<ConnEntry>> local;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      local = std::move(conns);
    }
    for (auto &entry : local)
    {
      if (entry && entry->sock)
      {
        entry->sock->close();
      }
    }
  }
};

void helper_send_via_base(msocket::Socket &sock, std::string_view message) { sock.send(message); }
} // namespace

static void test_cpp_test_socket_connect_and_send(CuTest *tc)
{
  MockSocketListener listener;
  msocket::TestSocket sock;
  CuAssertTrue(tc, sock.is_valid());

  sock.set_listener(&listener);

  int res = sock.connect("127.0.0.1", 8080);
  CuAssertIntEquals(tc, 0, res);
  CuAssertIntEquals(tc, 1, listener.connected_calls);

  std::string msg = "Hello from TestSocket";
  res = sock.send(reinterpret_cast<const uint8_t *>(msg.data()), msg.size());
  CuAssertIntEquals(tc, 0, res);

  // Inject data into mock from the "server"
  std::string srv_msg = "Server Reply";
  sock.server_send(srv_msg);
  sock.run();

  CuAssertIntEquals(tc, 1, listener.data_calls);
  CuAssertIntEquals(tc, static_cast<int>(srv_msg.size()), static_cast<int>(listener.received_data.size()));
  std::string recvd(listener.received_data.begin(), listener.received_data.end());
  CuAssertStrEquals(tc, srv_msg.c_str(), recvd.c_str());

  sock.simulate_disconnect();
  CuAssertIntEquals(tc, 1, listener.disconnected_calls);

  sock.close();
  CuAssertTrue(tc, !sock.is_valid());
}

static void test_cpp_socket_polymorphism(CuTest *tc)
{
  MockSocketListener listener;
  msocket::TestSocket test_sock;
  msocket::Socket &sock_ref = test_sock;

  sock_ref.set_listener(&listener);
  sock_ref.connect("localhost", 1234);

  helper_send_via_base(sock_ref, "Polymorphic Send");

  std::string reply = "Pong";
  test_sock.server_send(reply);
  test_sock.run();

  CuAssertIntEquals(tc, 1, listener.data_calls);
  std::string recvd(listener.received_data.begin(), listener.received_data.end());
  CuAssertStrEquals(tc, "Pong", recvd.c_str());

  test_sock.simulate_disconnect();
  CuAssertIntEquals(tc, 1, listener.disconnected_calls);
}

static void test_cpp_test_socket_move(CuTest *tc)
{
  MockSocketListener listener;
  msocket::TestSocket sock1;
  CuAssertTrue(tc, sock1.is_valid());

  msocket::TestSocket sock2 = std::move(sock1);
  // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
  CuAssertTrue(tc, !sock1.is_valid());
  CuAssertTrue(tc, sock2.is_valid());

  sock2.set_listener(&listener);
  sock2.connect("127.0.0.1", 9000);
  CuAssertIntEquals(tc, 1, listener.connected_calls);

  msocket::TestSocket sock3;
  sock3 = std::move(sock2);
  // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
  CuAssertTrue(tc, !sock2.is_valid());
  CuAssertTrue(tc, sock3.is_valid());

  sock3.simulate_disconnect();
  CuAssertIntEquals(tc, 1, listener.disconnected_calls);
  sock3.close();
}

static void test_cpp_legacy_handler_compat(CuTest *tc)
{
  testsocket_t *raw = testsocket_new();
  CuAssertPtrNotNull(tc, raw);

  MockLegacyHandler handler;
  msocket::set_client_handler(raw, &handler);

  testsocket_onConnect(raw);
  CuAssertIntEquals(tc, 1, handler.connected_calls);

  std::string msg = "legacy packet";
  testsocket_serverSend(raw, msg.data(), static_cast<uint32_t>(msg.size()));
  testsocket_run(raw);

  CuAssertIntEquals(tc, 1, handler.data_calls);
  CuAssertStrEquals(tc, "legacy packet", handler.received_msg.c_str());

  testsocket_onDisconnect(raw);
  CuAssertIntEquals(tc, 1, handler.disconnected_calls);

  testsocket_delete(raw);
}

static void test_cpp_tcp_socket_lifecycle(CuTest *tc)
{
  msocket::TcpSocket sock(MSOCKET_ADDR_INET);
  CuAssertTrue(tc, sock.is_valid());
  CuAssertPtrNotNull(tc, sock.raw_handle());

  msocket::TcpSocket sock_moved = std::move(sock);
  // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
  CuAssertTrue(tc, !sock.is_valid());
  CuAssertTrue(tc, sock_moved.is_valid());

  // Destructor of sock_moved will safely call msocket_delete via RAII
}

static void test_cpp_tcp_server_lifecycle(CuTest *tc)
{
  constexpr std::uint16_t port = 19950u;
  MockServerListener srv_listener;
  msocket::TcpServer server(MSOCKET_ADDR_INET);
  server.set_listener(&srv_listener);
  int res = server.start(port, "127.0.0.1");
  CuAssertIntEquals(tc, 0, res);

  MockSocketListener cli_listener;
  msocket::TcpSocket client(MSOCKET_ADDR_INET);
  client.set_listener(&cli_listener);
  res = client.connect("127.0.0.1", port);
  CuAssertIntEquals(tc, 0, res);

  auto accepted_sock = srv_listener.wait_accept();
  CuAssertPtrNotNull(tc, accepted_sock.get());
  CuAssertIntEquals(tc, 1, srv_listener.accept_calls);

  client.close();
  accepted_sock->close();
  accepted_sock.reset();

  server.stop();
}

static void test_cpp_tcp_echo_and_disconnect(CuTest *tc)
{
  constexpr std::uint16_t port = 19951u;
  MockServerListener srv_listener;
  msocket::TcpServer server(MSOCKET_ADDR_INET);
  server.set_listener(&srv_listener);
  CuAssertIntEquals(tc, 0, server.start(port, "127.0.0.1"));

  MockSocketListener cli_listener;
  cli_listener.append_mode = true;
  msocket::TcpSocket client(MSOCKET_ADDR_INET);
  client.set_listener(&cli_listener);
  CuAssertIntEquals(tc, 0, client.connect("127.0.0.1", port));
  CuAssertTrue(tc, cli_listener.wait_connected());
  CuAssertStrEquals(tc, "127.0.0.1", cli_listener.last_connected_addr.c_str());
  CuAssertIntEquals(tc, static_cast<int>(port), static_cast<int>(cli_listener.last_connected_port));

  auto accepted = srv_listener.wait_accept();
  CuAssertPtrNotNull(tc, accepted.get());
  EchoConnListener conn_listener(accepted.get());
  accepted->set_listener(&conn_listener);
  accepted->start_io();

  // Send 32 KiB payload across multiple chunks
  std::string payload;
  payload.reserve(32768u);
  for (std::size_t i = 0; i < 2048u; ++i)
  {
    payload.append("0123456789abcdef");
  }
  CuAssertIntEquals(tc, 0, client.send(payload));
  CuAssertTrue(tc, cli_listener.wait_bytes(payload.size(), 5000));
  {
    std::lock_guard<std::mutex> lock(cli_listener.m_mutex);
    std::string echoed(cli_listener.received_data.begin(), cli_listener.received_data.end());
    CuAssertIntEquals(tc, static_cast<int>(payload.size()), static_cast<int>(echoed.size()));
    CuAssertTrue(tc, echoed == payload);
  }

  client.close();
  CuAssertTrue(tc, conn_listener.wait_disconnected());
  CuAssertIntEquals(tc, 1, conn_listener.disconnected_calls);

  accepted->close();
  accepted.reset();
  server.stop();
}

static void test_cpp_partial_framing_and_size_hint(CuTest *tc)
{
  constexpr std::uint16_t port = 19952u;
  MockServerListener srv_listener;
  msocket::TcpServer server(MSOCKET_ADDR_INET);
  server.set_listener(&srv_listener);
  CuAssertIntEquals(tc, 0, server.start(port, "127.0.0.1"));

  MockSocketListener cli_listener;
  cli_listener.append_mode = true;
  msocket::TcpSocket client(MSOCKET_ADDR_INET);
  client.set_listener(&cli_listener);
  CuAssertIntEquals(tc, 0, client.connect("127.0.0.1", port));
  CuAssertTrue(tc, cli_listener.wait_connected());

  auto accepted = srv_listener.wait_accept();
  CuAssertPtrNotNull(tc, accepted.get());
  FramedEchoListener framed_listener(accepted.get());
  accepted->set_listener(&framed_listener);
  accepted->start_io();

  // Build length-prefixed frame: 4-byte LE length + body, split into 3 separate sends
  std::string body = "length-prefixed-frame-over-cpp-adapter";
  std::uint32_t len = static_cast<std::uint32_t>(body.size());
  std::vector<std::uint8_t> frame(4u + body.size());
  frame[0] = static_cast<std::uint8_t>(len & 0xFFu);
  frame[1] = static_cast<std::uint8_t>((len >> 8u) & 0xFFu);
  frame[2] = static_cast<std::uint8_t>((len >> 16u) & 0xFFu);
  frame[3] = static_cast<std::uint8_t>((len >> 24u) & 0xFFu);
  std::memcpy(frame.data() + 4u, body.data(), body.size());

  CuAssertIntEquals(tc, 0, client.send(frame.data(), 2u));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CuAssertIntEquals(tc, 0, client.send(frame.data() + 2u, 10u));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CuAssertIntEquals(tc, 0, client.send(frame.data() + 12u, frame.size() - 12u));

  CuAssertTrue(tc, cli_listener.wait_bytes(body.size()));
  {
    std::lock_guard<std::mutex> lock(cli_listener.m_mutex);
    std::string echoed(cli_listener.received_data.begin(), cli_listener.received_data.end());
    CuAssertStrEquals(tc, body.c_str(), echoed.c_str());
  }
  {
    std::lock_guard<std::mutex> lock(framed_listener.m_mutex);
    CuAssertIntEquals(tc, 1, framed_listener.frames_received);
    CuAssertTrue(tc, framed_listener.hints_emitted >= 1);
  }

  client.close();
  accepted->close();
  accepted.reset();
  server.stop();
}

static void test_cpp_data_handler_error_triggers_disconnect(CuTest *tc)
{
  constexpr std::uint16_t port = 19953u;
  MockServerListener srv_listener;
  msocket::TcpServer server(MSOCKET_ADDR_INET);
  server.set_listener(&srv_listener);
  CuAssertIntEquals(tc, 0, server.start(port, "127.0.0.1"));

  MockSocketListener cli_listener;
  msocket::TcpSocket client(MSOCKET_ADDR_INET);
  client.set_listener(&cli_listener);
  CuAssertIntEquals(tc, 0, client.connect("127.0.0.1", port));
  CuAssertTrue(tc, cli_listener.wait_connected());

  auto accepted = srv_listener.wait_accept();
  CuAssertPtrNotNull(tc, accepted.get());
  EchoConnListener conn_listener(accepted.get());
  conn_listener.fail_on_data = true;
  accepted->set_listener(&conn_listener);
  accepted->start_io();

  CuAssertIntEquals(tc, 0, client.send("trigger-error"));
  CuAssertTrue(tc, conn_listener.wait_disconnected());
  CuAssertTrue(tc, cli_listener.wait_disconnected());
  CuAssertIntEquals(tc, 1, conn_listener.disconnected_calls);
  CuAssertIntEquals(tc, 1, cli_listener.disconnected_calls);

  client.close();
  accepted->close();
  accepted.reset();
  server.stop();
}

static void test_cpp_close_from_callback_is_safe(CuTest *tc)
{
  constexpr std::uint16_t port = 19954u;
  MockServerListener srv_listener;
  msocket::TcpServer server(MSOCKET_ADDR_INET);
  server.set_listener(&srv_listener);
  CuAssertIntEquals(tc, 0, server.start(port, "127.0.0.1"));

  MockSocketListener cli_listener;
  msocket::TcpSocket client(MSOCKET_ADDR_INET);
  client.set_listener(&cli_listener);
  CuAssertIntEquals(tc, 0, client.connect("127.0.0.1", port));
  CuAssertTrue(tc, cli_listener.wait_connected());

  auto accepted = srv_listener.wait_accept();
  CuAssertPtrNotNull(tc, accepted.get());
  EchoConnListener conn_listener(accepted.get());
  conn_listener.close_on_data = true;
  accepted->set_listener(&conn_listener);
  accepted->start_io();

  CuAssertIntEquals(tc, 0, client.send("self-close"));
  CuAssertTrue(tc, cli_listener.wait_disconnected());
  CuAssertIntEquals(tc, 0, conn_listener.disconnected_calls);

  client.close();
  accepted->close();
  accepted.reset();
  server.stop();
}

static void test_cpp_options_ownership_and_server_moves(CuTest *tc)
{
  // TcpSocket options + release + non-owning wrapper
  msocket::TcpSocket sock(MSOCKET_ADDR_INET);
  CuAssertTrue(tc, sock.get_tcp_nodelay());
  CuAssertIntEquals(tc, 0, sock.set_tcp_nodelay(false));
  CuAssertTrue(tc, !sock.get_tcp_nodelay());
  msocket_tcp_keepalive_t ka{};
  ka.enable = true;
  ka.idle_s = 15u;
  ka.interval_s = 5u;
  ka.count = 3u;
  CuAssertIntEquals(tc, 0, sock.set_tcp_keepalive(ka));
  sock.set_connect_timeout_ms(250u);
  sock.set_max_rx_buffer_size(1024u);
  CuAssertIntEquals(tc, 250, static_cast<int>(msocket_get_connect_timeout_ms(sock.raw_handle())));
  CuAssertIntEquals(tc, 1024, static_cast<int>(msocket_get_max_rx_buffer_size(sock.raw_handle())));

  msocket_t *raw = sock.release();
  CuAssertPtrNotNull(tc, raw);
  CuAssertTrue(tc, !sock.is_valid());
  {
    msocket::TcpSocket borrowed(raw, false);
    CuAssertTrue(tc, borrowed.is_valid());
    CuAssertPtrEquals(tc, raw, borrowed.raw_handle());
  }
  // raw must still be valid because borrowed did not take ownership
  CuAssertIntEquals(tc, 1024, static_cast<int>(msocket_get_max_rx_buffer_size(raw)));
  msocket_delete(raw);

  // TcpServer options + move constructor + move assignment + invalid bind error + set_listener(nullptr)
  msocket::TcpServer srv1(MSOCKET_ADDR_INET);
  CuAssertTrue(tc, srv1.get_tcp_nodelay());
  CuAssertIntEquals(tc, 0, srv1.set_tcp_nodelay(false));
  CuAssertTrue(tc, !srv1.get_tcp_nodelay());
  CuAssertIntEquals(tc, 0, srv1.set_tcp_keepalive(ka));
  srv1.set_max_rx_buffer_size(2048u);
  CuAssertIntEquals(tc, -1, srv1.start(19955u, "invalid-ip-address"));

  msocket::TcpServer srv2 = std::move(srv1);
  // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
  CuAssertPtrEquals(tc, nullptr, srv1.raw_handle());
  CuAssertPtrNotNull(tc, srv2.raw_handle());
  CuAssertTrue(tc, !srv2.get_tcp_nodelay());

  msocket::TcpServer srv3(MSOCKET_ADDR_INET);
  srv3 = std::move(srv2);
  // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
  CuAssertPtrEquals(tc, nullptr, srv2.raw_handle());
  CuAssertPtrNotNull(tc, srv3.raw_handle());
  srv3.set_listener(nullptr);
  srv3.stop();
}

static void test_cpp_concurrent_multi_client_echo(CuTest *tc)
{
  constexpr std::uint16_t port = 19956u;
  constexpr int num_clients = 8;

  MultiEchoServerListener srv_listener;
  msocket::TcpServer server(MSOCKET_ADDR_INET);
  server.set_listener(&srv_listener);
  CuAssertIntEquals(tc, 0, server.start(port, "127.0.0.1"));

  std::atomic<int> failures{0};
  std::vector<std::thread> workers;
  workers.reserve(num_clients);

  for (int i = 0; i < num_clients; ++i)
  {
    workers.emplace_back([&, i]() {
      MockSocketListener cli_listener;
      cli_listener.append_mode = true;
      msocket::TcpSocket cli(MSOCKET_ADDR_INET);
      cli.set_listener(&cli_listener);
      if (cli.connect("127.0.0.1", port) != 0 || !cli_listener.wait_connected())
      {
        failures.fetch_add(1);
        return;
      }
      std::string expected;
      for (int j = 0; j < 10; ++j)
      {
        std::string msg = "c" + std::to_string(i) + "_m" + std::to_string(j) + ";";
        expected += msg;
        if (cli.send(msg) != 0)
        {
          failures.fetch_add(1);
          return;
        }
      }
      if (!cli_listener.wait_bytes(expected.size(), 5000))
      {
        failures.fetch_add(1);
        return;
      }
      std::lock_guard<std::mutex> lock(cli_listener.m_mutex);
      std::string actual(cli_listener.received_data.begin(), cli_listener.received_data.end());
      if (actual != expected)
      {
        failures.fetch_add(1);
      }
      cli.close();
    });
  }

  for (auto &t : workers)
  {
    t.join();
  }

  CuAssertIntEquals(tc, 0, failures.load());
  CuAssertIntEquals(tc, num_clients, srv_listener.accepted_count.load());

  server.stop();
  srv_listener.close_all();
}

static void test_cpp_legacy_handler_real_tcp(CuTest *tc)
{
  constexpr std::uint16_t port = 19957u;
  MockLegacyHandler srv_handler;
  MockLegacyHandler cli_handler;

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, nullptr);
  CuAssertPtrNotNull(tc, srv);
  msocket::set_server_handler(srv, &srv_handler);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_server_start_tcp(srv, "127.0.0.1", port));

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket::set_handler(cli, &cli_handler);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  msocket_t *peer = nullptr;
  {
    std::unique_lock<std::mutex> lock(srv_handler.m_mutex);
    bool accepted = srv_handler.m_cv.wait_for(
      lock, std::chrono::milliseconds(2000), [&]() { return srv_handler.accepted_raw != nullptr; });
    CuAssertTrue(tc, accepted);
    peer = srv_handler.accepted_raw;
  }
  msocket_set_server(peer, nullptr);
  msocket::set_handler(peer, &srv_handler);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(cli, "legacy-tcp-ok", 13u));
  {
    std::unique_lock<std::mutex> lock(srv_handler.m_mutex);
    bool got = srv_handler.m_cv.wait_for(
      lock, std::chrono::milliseconds(2000), [&]() { return srv_handler.received_msg.size() >= 13u; });
    CuAssertTrue(tc, got);
    CuAssertStrEquals(tc, "legacy-tcp-ok", srv_handler.received_msg.c_str());
  }

  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(peer);
  msocket_delete(peer);
  msocket_server_delete(srv);
}

#ifndef _WIN32
static void test_cpp_unix_socket_echo_and_error(CuTest *tc)
{
  // Invalid path must fail cleanly
  {
    msocket::TcpServer bad_srv(MSOCKET_ADDR_UNIX);
    CuAssertIntEquals(tc, -1, bad_srv.start_unix(nullptr));
    CuAssertIntEquals(tc, -1, bad_srv.start_unix("/nonexistent_dir_cpp_msocket/test.sock"));
  }

  std::string sock_path = "/tmp/msocket_cpp_unit_" + std::to_string(static_cast<long>(getpid())) + ".sock";
  MockServerListener srv_listener;
  msocket::TcpServer server(MSOCKET_ADDR_UNIX);
  server.set_listener(&srv_listener);
  CuAssertIntEquals(tc, 0, server.start_unix(sock_path.c_str()));

  MockSocketListener cli_listener;
  cli_listener.append_mode = true;
  msocket::TcpSocket client(MSOCKET_ADDR_UNIX);
  client.set_listener(&cli_listener);
  CuAssertIntEquals(tc, 0, client.connect_unix(sock_path));
  CuAssertTrue(tc, cli_listener.wait_connected());

  auto accepted = srv_listener.wait_accept();
  CuAssertPtrNotNull(tc, accepted.get());
  EchoConnListener conn_listener(accepted.get());
  accepted->set_listener(&conn_listener);
  accepted->start_io();

  std::string msg = "hello-cpp-unix";
  CuAssertIntEquals(tc, 0, client.send(msg));
  CuAssertTrue(tc, cli_listener.wait_bytes(msg.size()));
  {
    std::lock_guard<std::mutex> lock(cli_listener.m_mutex);
    std::string echoed(cli_listener.received_data.begin(), cli_listener.received_data.end());
    CuAssertStrEquals(tc, msg.c_str(), echoed.c_str());
  }

  client.close();
  CuAssertTrue(tc, conn_listener.wait_disconnected());
  accepted->close();
  accepted.reset();
  server.stop();
}
#endif

extern "C" CuSuite *testsuite_cpp_socket(void)
{
  CuSuite *suite = CuSuiteNew();
  SUITE_ADD_TEST(suite, test_cpp_test_socket_connect_and_send);
  SUITE_ADD_TEST(suite, test_cpp_socket_polymorphism);
  SUITE_ADD_TEST(suite, test_cpp_test_socket_move);
  SUITE_ADD_TEST(suite, test_cpp_legacy_handler_compat);
  SUITE_ADD_TEST(suite, test_cpp_tcp_socket_lifecycle);
  SUITE_ADD_TEST(suite, test_cpp_tcp_server_lifecycle);
  SUITE_ADD_TEST(suite, test_cpp_tcp_echo_and_disconnect);
  SUITE_ADD_TEST(suite, test_cpp_partial_framing_and_size_hint);
  SUITE_ADD_TEST(suite, test_cpp_data_handler_error_triggers_disconnect);
  SUITE_ADD_TEST(suite, test_cpp_close_from_callback_is_safe);
  SUITE_ADD_TEST(suite, test_cpp_options_ownership_and_server_moves);
  SUITE_ADD_TEST(suite, test_cpp_concurrent_multi_client_echo);
  SUITE_ADD_TEST(suite, test_cpp_legacy_handler_real_tcp);
#ifndef _WIN32
  SUITE_ADD_TEST(suite, test_cpp_unix_socket_echo_and_error);
#endif
  return suite;
}
