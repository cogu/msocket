/*****************************************************************************
 * \file      msocket_cpp_harness.cpp
 * \author    Conny Gustafsson
 * \date      2026-11-29
 * \brief     Multi-process integration test harness for the C++ msocket API
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

#include "msocket_adapter.h"
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{
volatile std::sig_atomic_t m_running = 1;
std::mutex m_log_mutex;

void on_termination_signal(int sig)
{
  (void)sig;
  m_running = 0;
}

void install_signals()
{
  std::signal(SIGTERM, on_termination_signal);
  std::signal(SIGINT, on_termination_signal);
#ifndef _WIN32
  std::signal(SIGPIPE, SIG_IGN);
#endif
}

void log_json_line(const std::string &json)
{
  std::lock_guard<std::mutex> lock(m_log_mutex);
  std::fputs(json.c_str(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

enum class Mode : std::uint8_t
{
  None,
  Server,
  Client
};

enum class Transport : std::uint8_t
{
  Tcp,
  Tcp6,
  Unix
};

struct Config
{
  Mode mode{Mode::None};
  Transport transport{Transport::Tcp};
  std::string bind_addr;
  std::string host;
  std::uint16_t port{0u};
  std::string unix_path;
  bool tcp_nodelay{true};
  std::uint32_t max_rx_bytes{0u};
  std::uint32_t connect_timeout_ms{0u};
  bool error_on_data{false};
  bool consume_none{false};
  bool stay_open{false};
  std::string send_text;
};

bool parse_u32(const char *text, std::uint32_t &out)
{
  if ((text == nullptr) || (text[0] == '\0'))
  {
    return false;
  }
  char *end = nullptr;
  unsigned long val = std::strtoul(text, &end, 10);
  if ((end == text) || (*end != '\0') || (val > UINT32_MAX))
  {
    return false;
  }
  out = static_cast<std::uint32_t>(val);
  return true;
}

bool parse_args(int argc, char **argv, Config &cfg)
{
  for (int i = 1; i < argc; ++i)
  {
    std::string arg(argv[i]);
    if ((arg == "--mode") && ((i + 1) < argc))
    {
      std::string val(argv[++i]);
      if (val == "server")
      {
        cfg.mode = Mode::Server;
      }
      else if (val == "client")
      {
        cfg.mode = Mode::Client;
      }
      else
      {
        return false;
      }
    }
    else if ((arg == "--transport") && ((i + 1) < argc))
    {
      std::string val(argv[++i]);
      if (val == "tcp")
      {
        cfg.transport = Transport::Tcp;
      }
      else if (val == "tcp6")
      {
        cfg.transport = Transport::Tcp6;
      }
      else if (val == "unix")
      {
        cfg.transport = Transport::Unix;
      }
      else
      {
        return false;
      }
    }
    else if ((arg == "--bind") && ((i + 1) < argc))
    {
      cfg.bind_addr = argv[++i];
    }
    else if ((arg == "--host") && ((i + 1) < argc))
    {
      cfg.host = argv[++i];
    }
    else if ((arg == "--port") && ((i + 1) < argc))
    {
      std::uint32_t v = 0u;
      if (!parse_u32(argv[++i], v) || (v > 65535u))
      {
        return false;
      }
      cfg.port = static_cast<std::uint16_t>(v);
    }
    else if ((arg == "--path") && ((i + 1) < argc))
    {
      cfg.unix_path = argv[++i];
    }
    else if (arg == "--no-nodelay")
    {
      cfg.tcp_nodelay = false;
    }
    else if ((arg == "--max-rx") && ((i + 1) < argc))
    {
      if (!parse_u32(argv[++i], cfg.max_rx_bytes))
      {
        return false;
      }
    }
    else if ((arg == "--connect-timeout") && ((i + 1) < argc))
    {
      if (!parse_u32(argv[++i], cfg.connect_timeout_ms))
      {
        return false;
      }
    }
    else if (arg == "--error-on-data")
    {
      cfg.error_on_data = true;
    }
    else if (arg == "--consume-none")
    {
      cfg.consume_none = true;
    }
    else if (arg == "--stay-open")
    {
      cfg.stay_open = true;
    }
    else if ((arg == "--send") && ((i + 1) < argc))
    {
      cfg.send_text = argv[++i];
    }
    else
    {
      return false;
    }
  }
  return cfg.mode != Mode::None;
}

int transport_family(Transport t)
{
  switch (t)
  {
  case Transport::Tcp6:
    return MSOCKET_ADDR_INET6;
  case Transport::Unix:
    return MSOCKET_ADDR_UNIX;
  case Transport::Tcp:
  default:
    return MSOCKET_ADDR_INET;
  }
}

const char *transport_name(Transport t)
{
  switch (t)
  {
  case Transport::Tcp6:
    return "tcp6";
  case Transport::Unix:
    return "unix";
  case Transport::Tcp:
  default:
    return "tcp";
  }
}

class ServerConnSession : public msocket::SocketListener
{
public:
  ServerConnSession(std::uint32_t id, std::unique_ptr<msocket::Socket> sock, const Config &cfg)
      : m_id(id), m_sock(std::move(sock)), m_cfg(cfg)
  {
  }

  void start()
  {
    m_sock->set_listener(this);
    m_sock->start_io();
  }

  void close()
  {
    if (m_sock)
    {
      m_sock->close();
    }
  }

  bool is_disconnected() const noexcept { return m_disconnected.load(); }

  int on_data_received(const std::uint8_t *data, std::size_t size, std::size_t &parse_len) override
  {
    if (m_cfg.error_on_data)
    {
      parse_len = 0u;
      return static_cast<int>(MSOCKET_GENERIC_ERROR);
    }
    if (m_cfg.consume_none)
    {
      parse_len = 0u;
      return 0;
    }
    int rc = m_sock->send(data, size);
    if (rc != 0)
    {
      parse_len = 0u;
      return rc;
    }
    parse_len = size;
    return 0;
  }

  void on_disconnected() override
  {
    log_json_line("{\"event\":\"disconnected\",\"id\":" + std::to_string(m_id) + "}");
    m_disconnected.store(true);
  }

private:
  std::uint32_t m_id;
  std::unique_ptr<msocket::Socket> m_sock;
  const Config &m_cfg;
  std::atomic<bool> m_disconnected{false};
};

class HarnessServerListener : public msocket::ServerListener
{
public:
  explicit HarnessServerListener(const Config &cfg) : m_cfg(cfg) {}

  void on_connection_accepted(std::unique_ptr<msocket::Socket> accepted_socket) override
  {
    std::uint32_t id = m_next_id.fetch_add(1u);
    auto session = std::make_unique<ServerConnSession>(id, std::move(accepted_socket), m_cfg);
    log_json_line("{\"event\":\"accepted\",\"id\":" + std::to_string(id) + "}");
    session->start();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_sessions.push_back(std::move(session));
  }

  void reap_disconnected()
  {
    std::vector<std::unique_ptr<ServerConnSession>> dead;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      for (auto it = m_sessions.begin(); it != m_sessions.end();)
      {
        if ((*it)->is_disconnected())
        {
          dead.push_back(std::move(*it));
          it = m_sessions.erase(it);
        }
        else
        {
          ++it;
        }
      }
    }
    for (auto &s : dead)
    {
      s->close();
    }
  }

  void close_all()
  {
    std::vector<std::unique_ptr<ServerConnSession>> remaining;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      remaining = std::move(m_sessions);
    }
    for (auto &s : remaining)
    {
      s->close();
    }
  }

private:
  const Config &m_cfg;
  std::mutex m_mutex;
  std::vector<std::unique_ptr<ServerConnSession>> m_sessions;
  std::atomic<std::uint32_t> m_next_id{1u};
};

class HarnessClientListener : public msocket::SocketListener
{
public:
  HarnessClientListener(msocket::TcpSocket &sock, const Config &cfg)
      : m_sock(sock), m_cfg(cfg), m_expected_bytes(cfg.send_text.size())
  {
  }

  void on_connected(std::string_view address, std::uint16_t port) override
  {
    log_json_line("{\"event\":\"connected\",\"peer_addr\":\"" + std::string(address) +
      "\",\"peer_port\":" + std::to_string(port) + "}");
    if (!m_cfg.send_text.empty())
    {
      (void)m_sock.send(m_cfg.send_text);
    }
  }

  int on_data_received(const std::uint8_t *data, std::size_t size, std::size_t &parse_len) override
  {
    if (m_cfg.error_on_data)
    {
      parse_len = 0u;
      return static_cast<int>(MSOCKET_GENERIC_ERROR);
    }
    parse_len = size;
    std::size_t total = m_received_bytes.fetch_add(size) + size;
    std::string snippet;
    std::size_t copy_len = (size < 128u) ? size : 128u;
    snippet.reserve(copy_len);
    for (std::size_t i = 0; i < copy_len; ++i)
    {
      std::uint8_t ch = data[i];
      snippet.push_back(((ch >= 32u) && (ch <= 126u) && (ch != '"') && (ch != '\\')) ? static_cast<char>(ch) : '.');
    }
    log_json_line("{\"event\":\"received\",\"bytes\":" + std::to_string(size) +
      ",\"total_bytes\":" + std::to_string(total) + ",\"data\":\"" + snippet + "\"}");
    return 0;
  }

  void on_disconnected() override
  {
    log_json_line("{\"event\":\"disconnected\",\"id\":0}");
    m_disconnected.store(true);
  }

  bool is_disconnected() const noexcept { return m_disconnected.load(); }
  std::size_t received_bytes() const noexcept { return m_received_bytes.load(); }
  std::size_t expected_bytes() const noexcept { return m_expected_bytes; }

private:
  msocket::TcpSocket &m_sock;
  const Config &m_cfg;
  std::size_t m_expected_bytes{0u};
  std::atomic<std::size_t> m_received_bytes{0u};
  std::atomic<bool> m_disconnected{false};
};

int run_server(const Config &cfg)
{
  msocket::TcpServer server(transport_family(cfg.transport));
  HarnessServerListener listener(cfg);
  server.set_listener(&listener);

  if ((cfg.transport == Transport::Tcp) || (cfg.transport == Transport::Tcp6))
  {
    if (server.set_tcp_nodelay(cfg.tcp_nodelay) != 0)
    {
      std::fprintf(stderr, "Failed to set tcp_nodelay\n");
      return 1;
    }
  }
  if (cfg.max_rx_bytes > 0u)
  {
    server.set_max_rx_buffer_size(cfg.max_rx_bytes);
  }

  int rc = -1;
  if (cfg.transport == Transport::Unix)
  {
    if (cfg.unix_path.empty())
    {
      std::fprintf(stderr, "Missing --path\n");
      return 1;
    }
    rc = server.start_unix(cfg.unix_path.c_str());
  }
  else
  {
    const char *bind_ptr = cfg.bind_addr.empty() ? nullptr : cfg.bind_addr.c_str();
    rc = server.start(cfg.port, bind_ptr);
  }
  if (rc != 0)
  {
    std::fprintf(stderr, "C++ TcpServer start failed\n");
    return 1;
  }

  log_json_line(std::string("{\"event\":\"ready\",\"mode\":\"server\",\"transport\":\"") +
    transport_name(cfg.transport) + "\",\"port\":" + std::to_string(cfg.port) + ",\"bind\":\"" + cfg.bind_addr + "\"}");

  while (m_running != 0)
  {
    listener.reap_disconnected();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  server.stop();
  listener.close_all();
  log_json_line("{\"event\":\"stopped\"}");
  return 0;
}

int run_client(const Config &cfg)
{
  msocket::TcpSocket sock(transport_family(cfg.transport));
  if ((cfg.transport == Transport::Tcp) || (cfg.transport == Transport::Tcp6))
  {
    (void)sock.set_tcp_nodelay(cfg.tcp_nodelay);
    if (cfg.connect_timeout_ms > 0u)
    {
      sock.set_connect_timeout_ms(cfg.connect_timeout_ms);
    }
  }
  if (cfg.max_rx_bytes > 0u)
  {
    sock.set_max_rx_buffer_size(cfg.max_rx_bytes);
  }

  HarnessClientListener listener(sock, cfg);
  sock.set_listener(&listener);

  int rc = -1;
  if (cfg.transport == Transport::Unix)
  {
    rc = sock.connect_unix(cfg.unix_path);
  }
  else
  {
    std::string host = cfg.host.empty() ? ((cfg.transport == Transport::Tcp6) ? "::1" : "127.0.0.1") : cfg.host;
    rc = sock.connect(host, cfg.port);
  }
  if (rc != 0)
  {
    log_json_line("{\"event\":\"connect_error\",\"code\":" + std::to_string(rc) + "}");
    return 2;
  }

  int exit_code = 0;
  while (m_running != 0)
  {
    bool const done =
      (!cfg.stay_open) && (listener.expected_bytes() > 0u) && (listener.received_bytes() >= listener.expected_bytes());
    if (done)
    {
      break;
    }
    if (listener.is_disconnected())
    {
      if ((listener.expected_bytes() > 0u) && (listener.received_bytes() < listener.expected_bytes()))
      {
        exit_code = 3;
      }
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  sock.close();
  log_json_line("{\"event\":\"stopped\"}");
  return exit_code;
}
} // namespace

int main(int argc, char **argv)
{
  Config cfg;
  if (!parse_args(argc, argv, cfg))
  {
    std::fprintf(stderr, "Usage: msocket_cpp_harness --mode server|client [options]\n");
    return 1;
  }

  install_signals();
  return (cfg.mode == Mode::Server) ? run_server(cfg) : run_client(cfg);
}
