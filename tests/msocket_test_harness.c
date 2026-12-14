/*****************************************************************************
 * \file      msocket_test_harness.c
 * \author    Conny Gustafsson
 * \date      2026-11-29
 * \brief     Multi-process integration test harness for msocket pytests
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

#ifndef _WIN32
# ifndef _GNU_SOURCE
#  define _GNU_SOURCE
# endif
#endif

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "adt_ary.h"
#include "msocket.h"
#include "msocket_internal.h"
#include "msocket_server.h"
#include "msocket_tls.h"
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//////////////////////////////////////////////////////////////////////////////
// PRIVATE CONSTANTS AND DATA TYPES
//////////////////////////////////////////////////////////////////////////////

typedef enum harness_mode_tag
{
  HARNESS_MODE_NONE = 0,
  HARNESS_MODE_SERVER = 1,
  HARNESS_MODE_CLIENT = 2
} harness_mode_t;

typedef enum harness_transport_tag
{
  HARNESS_TRANSPORT_TCP = 0,
  HARNESS_TRANSPORT_TCP6 = 1,
  HARNESS_TRANSPORT_UNIX = 2,
  HARNESS_TRANSPORT_UNIX_FD = 3,
  HARNESS_TRANSPORT_UDP = 4
} harness_transport_t;

typedef struct harness_config_tag
{
  harness_mode_t mode;
  harness_transport_t transport;
  const char *bind_addr;
  const char *host;
  uint16_t port;
  const char *unix_path;
  int unix_fd;
  bool use_tls;
  const char *tls_ca;
  const char *tls_cert;
  const char *tls_key;
  bool require_client_cert;
  uint32_t tls_handshake_timeout_ms;
  bool tcp_nodelay;
  msocket_tcp_keepalive_t tcp_keepalive;
  bool error_on_data;
  bool log_inactivity;
  bool catch_sigusr1;
  bool stay_open;
  const char *send_text;
} harness_config_t;

typedef struct harness_conn_tag
{
  uint32_t id;
  msocket_t *sock;
  msocket_server_t *srv;
  const harness_config_t *cfg;
} harness_conn_t;

typedef struct harness_client_state_tag
{
  const harness_config_t *cfg;
  MUTEX_T mutex;
  bool connected;
  bool disconnected;
  uint32_t expected_bytes;
  uint32_t received_bytes;
} harness_client_state_t;

//////////////////////////////////////////////////////////////////////////////
// PRIVATE VARIABLES
//////////////////////////////////////////////////////////////////////////////
static volatile sig_atomic_t m_running = 1;
static volatile sig_atomic_t m_sigusr1_count = 0;

static MUTEX_T m_log_mutex;
static MUTEX_T m_conns_mutex;
static adt_ary_t m_active_conns;
static bool m_shutting_down = false;
static uint32_t m_next_conn_id = 1u;

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////
static void on_termination_signal(int sig);
#ifndef _WIN32
static void on_sigusr1_signal(int sig);
#endif
static void install_signal_handlers(bool catch_sigusr1);
static void log_json_line(const char *json);
static bool parse_u16(const char *text, uint16_t *out);
static bool parse_u32(const char *text, uint32_t *out);
static bool parse_keepalive_spec(const char *spec, msocket_tcp_keepalive_t *out);
static bool parse_args(int argc, char **argv, harness_config_t *cfg);
static uint8_t transport_to_family(harness_transport_t transport);
static const char *transport_name(harness_transport_t transport);
static bool config_has_tls(const harness_config_t *cfg);
static void build_tls_config(const harness_config_t *cfg, msocket_tls_config_t *tls_cfg);
static void query_tcp_opts(
  const msocket_t *sock, int *nodelay, int *keepalive, int *keepidle, int *keepintvl, int *keepcnt);

static void on_conn_destructor(void *arg);
static void on_server_stream_accept(void *arg, msocket_server_t *srv, void *socket);
static msocket_error_t on_server_stream_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint);
static void on_server_stream_disconnected(void *arg, void *socket);
static void on_server_stream_inactivity(void *arg, void *socket, const uint32_t elapsed_ms);
static void on_server_datagram_msg(
  void *arg, void *socket, const char *addr, uint16_t port, const uint8_t *data, const uint32_t num_bytes);

static void on_client_stream_connected(void *arg, void *socket, const char *addr, uint16_t port);
static msocket_error_t on_client_stream_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint);
static void on_client_stream_disconnected(void *arg, void *socket);
static void on_client_stream_inactivity(void *arg, void *socket, const uint32_t elapsed_ms);

static int run_server(const harness_config_t *cfg);
static int run_client(const harness_config_t *cfg);

//////////////////////////////////////////////////////////////////////////////
// SIGNAL HANDLING & LOGGING
//////////////////////////////////////////////////////////////////////////////

static void on_termination_signal(int sig)
{
  (void)sig;
  m_running = 0;
}

#ifndef _WIN32
static void on_sigusr1_signal(int sig)
{
  (void)sig;
  m_sigusr1_count++;
}
#endif

static void install_signal_handlers(bool catch_sigusr1)
{
#ifndef _WIN32
  struct sigaction sa_term;
  memset(&sa_term, 0, sizeof(sa_term));
  sa_term.sa_handler = on_termination_signal;
  sigemptyset(&sa_term.sa_mask);
  sa_term.sa_flags = 0;
  sigaction(SIGTERM, &sa_term, NULL);
  sigaction(SIGINT, &sa_term, NULL);

  struct sigaction sa_pipe;
  memset(&sa_pipe, 0, sizeof(sa_pipe));
  sa_pipe.sa_handler = SIG_IGN;
  sigemptyset(&sa_pipe.sa_mask);
  sigaction(SIGPIPE, &sa_pipe, NULL);

  if (catch_sigusr1)
  {
    struct sigaction sa_usr1;
    memset(&sa_usr1, 0, sizeof(sa_usr1));
    sa_usr1.sa_handler = on_sigusr1_signal;
    sigemptyset(&sa_usr1.sa_mask);
    /* Deliberately omit SA_RESTART so syscalls return EINTR under signal bursts. */
    sa_usr1.sa_flags = 0;
    sigaction(SIGUSR1, &sa_usr1, NULL);
  }
#else
  (void)catch_sigusr1;
  signal(SIGTERM, on_termination_signal);
  signal(SIGINT, on_termination_signal);
#endif
}

static void log_json_line(const char *json)
{
  MUTEX_LOCK(m_log_mutex);
  fputs(json, stdout);
  fputc('\n', stdout);
  fflush(stdout);
  MUTEX_UNLOCK(m_log_mutex);
}

//////////////////////////////////////////////////////////////////////////////
// ARGUMENT PARSING & HELPERS
//////////////////////////////////////////////////////////////////////////////

static bool parse_u32(const char *text, uint32_t *out)
{
  if ((text == NULL) || (text[0] == '\0') || (out == NULL))
  {
    return false;
  }
  char *end = NULL;
  unsigned long val = strtoul(text, &end, 10);
  if ((end == text) || (*end != '\0') || (val > UINT32_MAX))
  {
    return false;
  }
  *out = (uint32_t)val;
  return true;
}

static bool parse_u16(const char *text, uint16_t *out)
{
  uint32_t val = 0u;
  if (!parse_u32(text, &val) || (val > 65535u))
  {
    return false;
  }
  *out = (uint16_t)val;
  return true;
}

static bool parse_keepalive_spec(const char *spec, msocket_tcp_keepalive_t *out)
{
  if ((spec == NULL) || (out == NULL))
  {
    return false;
  }
  char *end1 = NULL;
  unsigned long idle = strtoul(spec, &end1, 10);
  if ((end1 == spec) || (*end1 != ':') || (idle > UINT32_MAX))
  {
    return false;
  }
  const char *p2 = end1 + 1;
  char *end2 = NULL;
  unsigned long interval = strtoul(p2, &end2, 10);
  if ((end2 == p2) || (*end2 != ':') || (interval > UINT32_MAX))
  {
    return false;
  }
  const char *p3 = end2 + 1;
  char *end3 = NULL;
  unsigned long count = strtoul(p3, &end3, 10);
  if ((end3 == p3) || (*end3 != '\0') || (count > UINT32_MAX))
  {
    return false;
  }
  out->enable = true;
  out->idle_s = (uint32_t)idle;
  out->interval_s = (uint32_t)interval;
  out->count = (uint32_t)count;
  return true;
}

static bool parse_args(int argc, char **argv, harness_config_t *cfg)
{
  memset(cfg, 0, sizeof(*cfg));
  cfg->mode = HARNESS_MODE_NONE;
  cfg->transport = HARNESS_TRANSPORT_TCP;
  cfg->unix_fd = -1;
  cfg->tcp_nodelay = true;

  for (int i = 1; i < argc; i++)
  {
    const char *arg = argv[i];
    if ((strcmp(arg, "--mode") == 0) && ((i + 1) < argc))
    {
      const char *val = argv[++i];
      if (strcmp(val, "server") == 0)
      {
        cfg->mode = HARNESS_MODE_SERVER;
      }
      else if (strcmp(val, "client") == 0)
      {
        cfg->mode = HARNESS_MODE_CLIENT;
      }
      else
      {
        return false;
      }
    }
    else if ((strcmp(arg, "--transport") == 0) && ((i + 1) < argc))
    {
      const char *val = argv[++i];
      if (strcmp(val, "tcp") == 0)
      {
        cfg->transport = HARNESS_TRANSPORT_TCP;
      }
      else if (strcmp(val, "tcp6") == 0)
      {
        cfg->transport = HARNESS_TRANSPORT_TCP6;
      }
      else if (strcmp(val, "unix") == 0)
      {
        cfg->transport = HARNESS_TRANSPORT_UNIX;
      }
      else if (strcmp(val, "unix-fd") == 0)
      {
        cfg->transport = HARNESS_TRANSPORT_UNIX_FD;
      }
      else if (strcmp(val, "udp") == 0)
      {
        cfg->transport = HARNESS_TRANSPORT_UDP;
      }
      else
      {
        return false;
      }
    }
    else if ((strcmp(arg, "--bind") == 0) && ((i + 1) < argc))
    {
      cfg->bind_addr = argv[++i];
    }
    else if ((strcmp(arg, "--host") == 0) && ((i + 1) < argc))
    {
      cfg->host = argv[++i];
    }
    else if ((strcmp(arg, "--port") == 0) && ((i + 1) < argc))
    {
      if (!parse_u16(argv[++i], &cfg->port))
      {
        return false;
      }
    }
    else if ((strcmp(arg, "--path") == 0) && ((i + 1) < argc))
    {
      cfg->unix_path = argv[++i];
    }
    else if ((strcmp(arg, "--fd") == 0) && ((i + 1) < argc))
    {
      uint32_t fd_val = 0u;
      if (!parse_u32(argv[++i], &fd_val))
      {
        return false;
      }
      cfg->unix_fd = (int)fd_val;
    }
    else if (strcmp(arg, "--tls") == 0)
    {
      cfg->use_tls = true;
    }
    else if ((strcmp(arg, "--tls-ca") == 0) && ((i + 1) < argc))
    {
      cfg->tls_ca = argv[++i];
    }
    else if ((strcmp(arg, "--tls-cert") == 0) && ((i + 1) < argc))
    {
      cfg->tls_cert = argv[++i];
    }
    else if ((strcmp(arg, "--tls-key") == 0) && ((i + 1) < argc))
    {
      cfg->tls_key = argv[++i];
    }
    else if (strcmp(arg, "--require-client-cert") == 0)
    {
      cfg->require_client_cert = true;
    }
    else if ((strcmp(arg, "--tls-handshake-timeout") == 0) && ((i + 1) < argc))
    {
      if (!parse_u32(argv[++i], &cfg->tls_handshake_timeout_ms))
      {
        return false;
      }
    }
    else if (strcmp(arg, "--no-nodelay") == 0)
    {
      cfg->tcp_nodelay = false;
    }
    else if ((strcmp(arg, "--keepalive") == 0) && ((i + 1) < argc))
    {
      if (!parse_keepalive_spec(argv[++i], &cfg->tcp_keepalive))
      {
        return false;
      }
    }
    else if (strcmp(arg, "--error-on-data") == 0)
    {
      cfg->error_on_data = true;
    }
    else if (strcmp(arg, "--log-inactivity") == 0)
    {
      cfg->log_inactivity = true;
    }
    else if (strcmp(arg, "--catch-sigusr1") == 0)
    {
      cfg->catch_sigusr1 = true;
    }
    else if (strcmp(arg, "--stay-open") == 0)
    {
      cfg->stay_open = true;
    }
    else if ((strcmp(arg, "--send") == 0) && ((i + 1) < argc))
    {
      cfg->send_text = argv[++i];
    }
    else
    {
      return false;
    }
  }

  return cfg->mode != HARNESS_MODE_NONE;
}

static uint8_t transport_to_family(harness_transport_t transport)
{
  switch (transport)
  {
  case HARNESS_TRANSPORT_TCP6:
    return MSOCKET_ADDR_INET6;
  case HARNESS_TRANSPORT_UNIX:
  case HARNESS_TRANSPORT_UNIX_FD:
    return MSOCKET_ADDR_UNIX;
  case HARNESS_TRANSPORT_TCP:
  case HARNESS_TRANSPORT_UDP:
  default:
    return MSOCKET_ADDR_INET;
  }
}

static const char *transport_name(harness_transport_t transport)
{
  switch (transport)
  {
  case HARNESS_TRANSPORT_TCP:
    return "tcp";
  case HARNESS_TRANSPORT_TCP6:
    return "tcp6";
  case HARNESS_TRANSPORT_UNIX:
    return "unix";
  case HARNESS_TRANSPORT_UNIX_FD:
    return "unix-fd";
  case HARNESS_TRANSPORT_UDP:
    return "udp";
  default:
    return "unknown";
  }
}

static bool config_has_tls(const harness_config_t *cfg)
{
  return cfg->use_tls || (cfg->tls_ca != NULL) || (cfg->tls_cert != NULL) || (cfg->tls_key != NULL) ||
    cfg->require_client_cert;
}

static void build_tls_config(const harness_config_t *cfg, msocket_tls_config_t *tls_cfg)
{
#if defined(MSOCKET_ENABLE_TLS)
  msocket_tls_config_create(tls_cfg);
  if (cfg->tls_ca != NULL)
  {
    (void)msocket_tls_config_set_ca_cert(tls_cfg, cfg->tls_ca);
  }
  if ((cfg->tls_cert != NULL) && (cfg->tls_key != NULL))
  {
    if (cfg->mode == HARNESS_MODE_SERVER)
    {
      (void)msocket_tls_config_set_server_cert(tls_cfg, cfg->tls_cert, cfg->tls_key);
    }
    else
    {
      (void)msocket_tls_config_set_client_cert(tls_cfg, cfg->tls_cert, cfg->tls_key);
    }
  }
  msocket_tls_config_set_require_client_cert(tls_cfg, cfg->require_client_cert);
  if (cfg->tls_handshake_timeout_ms > 0u)
  {
    msocket_tls_config_set_handshake_timeout_ms(tls_cfg, cfg->tls_handshake_timeout_ms);
  }
#else
  (void)cfg;
  memset(tls_cfg, 0, sizeof(*tls_cfg));
#endif
}

static int get_sockopt_int(os_socket_t fd, int level, int optname, int *out_val)
{
  union
  {
    int i;
    unsigned char b;
  } buf;
  buf.i = 0;
  OS_SOCK_LEN_T len = (OS_SOCK_LEN_T)sizeof(buf.i);
  int rc = getsockopt(fd, level, optname, (char *)&buf.i, &len);
  if (rc == 0)
  {
    *out_val = (len == 1) ? (int)buf.b : buf.i;
  }
  return rc;
}

static void query_tcp_opts(
  const msocket_t *sock, int *nodelay, int *keepalive, int *keepidle, int *keepintvl, int *keepcnt)
{
  *nodelay = -1;
  *keepalive = -1;
  *keepidle = -1;
  *keepintvl = -1;
  *keepcnt = -1;

  if ((sock == NULL) || (sock->os == NULL) || OS_SOCKET_IS_INVALID(sock->os->tcp_sockfd))
  {
    return;
  }
  if ((sock->address_family != MSOCKET_ADDR_INET) && (sock->address_family != MSOCKET_ADDR_INET6))
  {
    return;
  }

  os_socket_t fd = sock->os->tcp_sockfd;
  (void)get_sockopt_int(fd, IPPROTO_TCP, TCP_NODELAY, nodelay);
  (void)get_sockopt_int(fd, SOL_SOCKET, SO_KEEPALIVE, keepalive);
#if defined(TCP_KEEPIDLE)
  (void)get_sockopt_int(fd, IPPROTO_TCP, TCP_KEEPIDLE, keepidle);
#endif
#if defined(TCP_KEEPINTVL)
  (void)get_sockopt_int(fd, IPPROTO_TCP, TCP_KEEPINTVL, keepintvl);
#endif
#if defined(TCP_KEEPCNT)
  (void)get_sockopt_int(fd, IPPROTO_TCP, TCP_KEEPCNT, keepcnt);
#endif
}

//////////////////////////////////////////////////////////////////////////////
// SERVER CALLBACKS
//////////////////////////////////////////////////////////////////////////////

static void on_conn_destructor(void *arg)
{
  harness_conn_t *conn = (harness_conn_t *)arg;
  if (conn == NULL)
  {
    return;
  }

  MUTEX_LOCK(m_conns_mutex);
  int32_t const len = adt_ary_length(&m_active_conns);
  for (int32_t i = 0; i < len; i++)
  {
    if (adt_ary_value(&m_active_conns, i) == conn)
    {
      adt_ary_splice(&m_active_conns, i, 1);
      break;
    }
  }
  MUTEX_UNLOCK(m_conns_mutex);

  msocket_delete(conn->sock);
  free(conn);
}

static void on_server_stream_accept(void *arg, msocket_server_t *srv, void *socket)
{
  const harness_config_t *cfg = (const harness_config_t *)arg;
  msocket_t *child = (msocket_t *)socket;
  if ((cfg == NULL) || (srv == NULL) || (child == NULL))
  {
    return;
  }

  harness_conn_t *conn = (harness_conn_t *)malloc(sizeof(harness_conn_t));
  if (conn == NULL)
  {
    msocket_delete(child);
    return;
  }

  MUTEX_LOCK(m_conns_mutex);
  uint32_t conn_id = m_next_conn_id++;
  conn->id = conn_id;
  conn->sock = child;
  conn->srv = srv;
  conn->cfg = cfg;
  adt_ary_push(&m_active_conns, conn);
  MUTEX_UNLOCK(m_conns_mutex);

  int nodelay = -1;
  int keepalive = -1;
  int keepidle = -1;
  int keepintvl = -1;
  int keepcnt = -1;
  query_tcp_opts(child, &nodelay, &keepalive, &keepidle, &keepintvl, &keepcnt);

  char line[512];
  if (child->address_family == MSOCKET_ADDR_UNIX)
  {
    msocket_credentials_t creds;
    memset(&creds, 0, sizeof(creds));
    creds.pid = -1;
    creds.uid = -1;
    creds.gid = -1;
    (void)msocket_get_peer_credentials(child, &creds);
    snprintf(line, sizeof(line),
      "{\"event\":\"accepted\",\"id\":%u,\"peer_addr\":\"%s\",\"peer_port\":%u,"
      "\"peer_pid\":%d,\"peer_uid\":%d,\"peer_gid\":%d}",
      conn_id, child->stream_info.addr, (unsigned int)child->stream_info.port, creds.pid, creds.uid, creds.gid);
  }
  else
  {
    snprintf(line, sizeof(line),
      "{\"event\":\"accepted\",\"id\":%u,\"peer_addr\":\"%s\",\"peer_port\":%u,"
      "\"nodelay\":%d,\"keepalive\":%d,\"keepidle\":%d,\"keepintvl\":%d,\"keepcnt\":%d}",
      conn_id, child->stream_info.addr, (unsigned int)child->stream_info.port, (nodelay > 0) ? 1 : 0,
      (keepalive > 0) ? 1 : 0, keepidle, keepintvl, keepcnt);
  }
  log_json_line(line);

  msocket_handler_t child_handler;
  memset(&child_handler, 0, sizeof(child_handler));
  child_handler.stream_data = on_server_stream_data;
  child_handler.stream_disconnected = on_server_stream_disconnected;
  if (cfg->log_inactivity)
  {
    child_handler.stream_inactivity = on_server_stream_inactivity;
  }
  msocket_set_handler(child, &child_handler, conn);
  (void)msocket_start_io(child);
}

static msocket_error_t on_server_stream_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  harness_conn_t *conn = (harness_conn_t *)arg;
  msocket_t *sock = (msocket_t *)socket;
  (void)msg_size_hint;
  if ((conn == NULL) || (sock == NULL))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (conn->cfg->error_on_data)
  {
    *consumed_bytes = 0u;
    return MSOCKET_GENERIC_ERROR;
  }
  msocket_error_t rc = msocket_send(sock, data, num_bytes);
  if (rc != MSOCKET_NO_ERROR)
  {
    *consumed_bytes = 0u;
    return rc;
  }
  *consumed_bytes = num_bytes;
  return MSOCKET_NO_ERROR;
}

static void on_server_stream_disconnected(void *arg, void *socket)
{
  (void)socket;
  harness_conn_t *conn = (harness_conn_t *)arg;
  if (conn == NULL)
  {
    return;
  }

  char line[128];
  snprintf(line, sizeof(line), "{\"event\":\"disconnected\",\"id\":%u}", conn->id);
  log_json_line(line);

  MUTEX_LOCK(m_conns_mutex);
  if (!m_shutting_down)
  {
    msocket_server_cleanup_connection(conn->srv, conn);
  }
  MUTEX_UNLOCK(m_conns_mutex);
}

static void on_server_stream_inactivity(void *arg, void *socket, const uint32_t elapsed_ms)
{
  (void)socket;
  harness_conn_t *conn = (harness_conn_t *)arg;
  uint32_t conn_id = (conn != NULL) ? conn->id : 0u;
  char line[128];
  snprintf(line, sizeof(line), "{\"event\":\"inactivity\",\"id\":%u,\"elapsed_ms\":%u}", conn_id, elapsed_ms);
  log_json_line(line);
}

static void on_server_datagram_msg(
  void *arg, void *socket, const char *addr, uint16_t port, const uint8_t *data, const uint32_t num_bytes)
{
  (void)arg;
  msocket_t *sock = (msocket_t *)socket;
  if ((sock != NULL) && (addr != NULL))
  {
    (void)msocket_send_to(sock, addr, port, data, num_bytes);
  }
}

//////////////////////////////////////////////////////////////////////////////
// CLIENT CALLBACKS
//////////////////////////////////////////////////////////////////////////////

static void on_client_stream_connected(void *arg, void *socket, const char *addr, uint16_t port)
{
  harness_client_state_t *st = (harness_client_state_t *)arg;
  msocket_t *sock = (msocket_t *)socket;
  if ((st == NULL) || (sock == NULL))
  {
    return;
  }

  int nodelay = -1;
  int keepalive = -1;
  int keepidle = -1;
  int keepintvl = -1;
  int keepcnt = -1;
  query_tcp_opts(sock, &nodelay, &keepalive, &keepidle, &keepintvl, &keepcnt);

  char line[256];
  snprintf(line, sizeof(line),
    "{\"event\":\"connected\",\"peer_addr\":\"%s\",\"peer_port\":%u,"
    "\"nodelay\":%d,\"keepalive\":%d,\"keepidle\":%d,\"keepintvl\":%d,\"keepcnt\":%d}",
    (addr != NULL) ? addr : "", (unsigned int)port, (nodelay > 0) ? 1 : 0, (keepalive > 0) ? 1 : 0, keepidle, keepintvl,
    keepcnt);
  log_json_line(line);

  MUTEX_LOCK(st->mutex);
  st->connected = true;
  MUTEX_UNLOCK(st->mutex);

  if (st->cfg->send_text != NULL)
  {
    uint32_t len = (uint32_t)strlen(st->cfg->send_text);
    (void)msocket_send(sock, st->cfg->send_text, len);
  }
}

static msocket_error_t on_client_stream_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  harness_client_state_t *st = (harness_client_state_t *)arg;
  (void)socket;
  (void)msg_size_hint;
  if (st == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (st->cfg->error_on_data)
  {
    *consumed_bytes = 0u;
    return MSOCKET_GENERIC_ERROR;
  }
  *consumed_bytes = num_bytes;

  char snippet[129];
  uint32_t copy_len = (num_bytes < 128u) ? num_bytes : 128u;
  for (uint32_t i = 0u; i < copy_len; i++)
  {
    uint8_t ch = data[i];
    if ((ch >= 32u) && (ch <= 126u) && (ch != '"') && (ch != '\\'))
    {
      snippet[i] = (char)ch;
    }
    else
    {
      snippet[i] = '.';
    }
  }
  snippet[copy_len] = '\0';

  MUTEX_LOCK(st->mutex);
  st->received_bytes += num_bytes;
  uint32_t total = st->received_bytes;
  MUTEX_UNLOCK(st->mutex);

  char line[256];
  snprintf(line, sizeof(line), "{\"event\":\"received\",\"bytes\":%u,\"total_bytes\":%u,\"data\":\"%s\"}", num_bytes,
    total, snippet);
  log_json_line(line);
  return MSOCKET_NO_ERROR;
}

static void on_client_stream_disconnected(void *arg, void *socket)
{
  (void)socket;
  harness_client_state_t *st = (harness_client_state_t *)arg;
  log_json_line("{\"event\":\"disconnected\",\"id\":0}");
  if (st != NULL)
  {
    MUTEX_LOCK(st->mutex);
    st->disconnected = true;
    MUTEX_UNLOCK(st->mutex);
  }
}

static void on_client_stream_inactivity(void *arg, void *socket, const uint32_t elapsed_ms)
{
  (void)arg;
  (void)socket;
  char line[128];
  snprintf(line, sizeof(line), "{\"event\":\"inactivity\",\"id\":0,\"elapsed_ms\":%u}", elapsed_ms);
  log_json_line(line);
}

//////////////////////////////////////////////////////////////////////////////
// RUNNERS
//////////////////////////////////////////////////////////////////////////////

static int run_server(const harness_config_t *cfg)
{
  if (cfg->transport == HARNESS_TRANSPORT_UDP)
  {
    msocket_t *udp = msocket_new(MSOCKET_ADDR_INET);
    if (udp == NULL)
    {
      return 1;
    }
    msocket_handler_t udp_handler;
    memset(&udp_handler, 0, sizeof(udp_handler));
    udp_handler.datagram_msg = on_server_datagram_msg;
    msocket_set_handler(udp, &udp_handler, NULL);
    msocket_error_t rc = msocket_listen(udp, MSOCKET_MODE_DGRAM, cfg->port, cfg->bind_addr);
    if (rc != MSOCKET_NO_ERROR)
    {
      fprintf(stderr, "UDP listen failed: %d\n", (int)rc);
      msocket_delete(udp);
      return 1;
    }
    char ready_line[256];
    snprintf(ready_line, sizeof(ready_line),
      "{\"event\":\"ready\",\"mode\":\"server\",\"transport\":\"udp\",\"port\":%u}", (unsigned int)cfg->port);
    log_json_line(ready_line);

    while (m_running)
    {
      msocket_sleep_ms(20u);
    }
    msocket_close(udp);
    msocket_delete(udp);

    char stop_line[128];
    snprintf(stop_line, sizeof(stop_line), "{\"event\":\"stopped\",\"sigusr1_count\":%d}", (int)m_sigusr1_count);
    log_json_line(stop_line);
    return 0;
  }

  uint8_t family = transport_to_family(cfg->transport);
  msocket_server_t *srv = msocket_server_new(family, on_conn_destructor);
  if (srv == NULL)
  {
    return 1;
  }

  msocket_handler_t srv_handler;
  memset(&srv_handler, 0, sizeof(srv_handler));
  srv_handler.stream_accept = on_server_stream_accept;
  msocket_server_set_handler(srv, &srv_handler, (void *)cfg);

  if ((family == MSOCKET_ADDR_INET) || (family == MSOCKET_ADDR_INET6))
  {
    if (msocket_server_set_tcp_nodelay(srv, cfg->tcp_nodelay) != MSOCKET_NO_ERROR)
    {
      fprintf(stderr, "Failed to set tcp_nodelay\n");
      msocket_server_delete(srv);
      return 1;
    }
    if (cfg->tcp_keepalive.enable)
    {
      if (msocket_server_set_tcp_keepalive(srv, &cfg->tcp_keepalive) != MSOCKET_NO_ERROR)
      {
        fprintf(stderr, "Failed to set tcp_keepalive\n");
        msocket_server_delete(srv);
        return 1;
      }
    }
    if (cfg->bind_addr != NULL)
    {
      if (msocket_server_set_tcp_address(srv, cfg->bind_addr) != MSOCKET_NO_ERROR)
      {
        fprintf(stderr, "Invalid TCP bind address: %s\n", cfg->bind_addr);
        msocket_server_delete(srv);
        return 1;
      }
    }
  }

  msocket_error_t start_rc = MSOCKET_NO_ERROR;
  if ((cfg->transport == HARNESS_TRANSPORT_TCP) || (cfg->transport == HARNESS_TRANSPORT_TCP6))
  {
    if (config_has_tls(cfg))
    {
      msocket_tls_config_t tls_cfg;
      build_tls_config(cfg, &tls_cfg);
      start_rc = msocket_server_start_tls(srv, cfg->port, &tls_cfg);
#if defined(MSOCKET_ENABLE_TLS)
      msocket_tls_config_destroy(&tls_cfg);
#endif
    }
    else
    {
      start_rc = msocket_server_start_tcp(srv, cfg->bind_addr, cfg->port);
    }
  }
  else if (cfg->transport == HARNESS_TRANSPORT_UNIX)
  {
    if (cfg->unix_path == NULL)
    {
      fprintf(stderr, "Missing --path for unix transport\n");
      msocket_server_delete(srv);
      return 1;
    }
    if (cfg->unix_path[0] == '@')
    {
      size_t name_len = strlen(cfg->unix_path + 1);
      char *abstract_path = (char *)malloc(name_len + 2u);
      if (abstract_path == NULL)
      {
        msocket_server_delete(srv);
        return 1;
      }
      abstract_path[0] = '\0';
      memcpy(abstract_path + 1, cfg->unix_path + 1, name_len + 1u);
      msocket_server_unix_start(srv, abstract_path);
      free(abstract_path);
    }
    else
    {
      msocket_server_unix_start(srv, cfg->unix_path);
    }
    if (srv->accept_socket == NULL)
    {
      start_rc = MSOCKET_SOCKET_ERROR;
    }
  }
  else if (cfg->transport == HARNESS_TRANSPORT_UNIX_FD)
  {
    if (cfg->unix_fd < 0)
    {
      fprintf(stderr, "Missing or invalid --fd for unix-fd transport\n");
      msocket_server_delete(srv);
      return 1;
    }
    msocket_server_unix_start_fd(srv, cfg->unix_fd);
    if (srv->accept_socket == NULL)
    {
      start_rc = MSOCKET_SOCKET_ERROR;
    }
  }

  if (start_rc != MSOCKET_NO_ERROR)
  {
    fprintf(stderr, "Server start failed: %d\n", (int)start_rc);
    msocket_server_delete(srv);
    return 1;
  }

  char ready_line[256];
  snprintf(ready_line, sizeof(ready_line),
    "{\"event\":\"ready\",\"mode\":\"server\",\"transport\":\"%s\",\"port\":%u,\"bind\":\"%s\"}",
    transport_name(cfg->transport), (unsigned int)cfg->port, (cfg->bind_addr != NULL) ? cfg->bind_addr : "");
  log_json_line(ready_line);

  while (m_running)
  {
    msocket_sleep_ms(20u);
  }

  /* Stop new server cleanup enqueues before tearing down server threads, then delete remaining connections. */
  MUTEX_LOCK(m_conns_mutex);
  m_shutting_down = true;
  MUTEX_UNLOCK(m_conns_mutex);

  msocket_server_delete(srv);

  int32_t const remaining = adt_ary_length(&m_active_conns);
  for (int32_t i = 0; i < remaining; i++)
  {
    harness_conn_t *conn = (harness_conn_t *)adt_ary_value(&m_active_conns, i);
    if (conn != NULL)
    {
      msocket_delete(conn->sock);
      free(conn);
    }
  }
  adt_ary_clear(&m_active_conns);

  char stop_line[128];
  snprintf(stop_line, sizeof(stop_line), "{\"event\":\"stopped\",\"sigusr1_count\":%d}", (int)m_sigusr1_count);
  log_json_line(stop_line);
  return 0;
}

static int run_client(const harness_config_t *cfg)
{
  uint8_t family = transport_to_family(cfg->transport);
  msocket_t *sock = msocket_new(family);
  if (sock == NULL)
  {
    return 1;
  }

  if ((family == MSOCKET_ADDR_INET) || (family == MSOCKET_ADDR_INET6))
  {
    (void)msocket_set_tcp_nodelay(sock, cfg->tcp_nodelay);
    if (cfg->tcp_keepalive.enable)
    {
      (void)msocket_set_tcp_keepalive(sock, &cfg->tcp_keepalive);
    }
  }

  harness_client_state_t st;
  memset(&st, 0, sizeof(st));
  st.cfg = cfg;
  st.expected_bytes = (cfg->send_text != NULL) ? (uint32_t)strlen(cfg->send_text) : 0u;
  MUTEX_INIT(st.mutex);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_connected = on_client_stream_connected;
  handler.stream_data = on_client_stream_data;
  handler.stream_disconnected = on_client_stream_disconnected;
  if (cfg->log_inactivity)
  {
    handler.stream_inactivity = on_client_stream_inactivity;
  }
  msocket_set_handler(sock, &handler, &st);

  msocket_error_t rc = MSOCKET_NO_ERROR;
  if ((cfg->transport == HARNESS_TRANSPORT_TCP) || (cfg->transport == HARNESS_TRANSPORT_TCP6))
  {
    const char *host = (cfg->host != NULL) ? cfg->host : ((family == MSOCKET_ADDR_INET6) ? "::1" : "127.0.0.1");
    if (config_has_tls(cfg))
    {
      msocket_tls_config_t tls_cfg;
      build_tls_config(cfg, &tls_cfg);
      rc = msocket_connect_tls(sock, host, cfg->port, &tls_cfg);
#if defined(MSOCKET_ENABLE_TLS)
      msocket_tls_config_destroy(&tls_cfg);
#endif
    }
    else
    {
      rc = msocket_connect(sock, host, cfg->port);
    }
  }
  else if (cfg->transport == HARNESS_TRANSPORT_UNIX)
  {
    if (cfg->unix_path == NULL)
    {
      fprintf(stderr, "Missing --path for unix client\n");
      MUTEX_DESTROY(st.mutex);
      msocket_delete(sock);
      return 1;
    }
    if (cfg->unix_path[0] == '@')
    {
      size_t name_len = strlen(cfg->unix_path + 1);
      char *abstract_path = (char *)malloc(name_len + 2u);
      if (abstract_path == NULL)
      {
        MUTEX_DESTROY(st.mutex);
        msocket_delete(sock);
        return 1;
      }
      abstract_path[0] = '\0';
      memcpy(abstract_path + 1, cfg->unix_path + 1, name_len + 1u);
      rc = msocket_unix_connect(sock, abstract_path);
      free(abstract_path);
    }
    else
    {
      rc = msocket_unix_connect(sock, cfg->unix_path);
    }
  }
  else
  {
    fprintf(stderr, "Unsupported client transport\n");
    MUTEX_DESTROY(st.mutex);
    msocket_delete(sock);
    return 1;
  }

  if (rc != MSOCKET_NO_ERROR)
  {
    char err_line[128];
    snprintf(err_line, sizeof(err_line), "{\"event\":\"connect_error\",\"code\":%d}", (int)rc);
    log_json_line(err_line);
    MUTEX_DESTROY(st.mutex);
    msocket_delete(sock);
    return 2;
  }

  int exit_code = 0;
  while (m_running)
  {
    MUTEX_LOCK(st.mutex);
    bool const disc = st.disconnected;
    bool const done = (!cfg->stay_open) && (st.expected_bytes > 0u) && (st.received_bytes >= st.expected_bytes);
    MUTEX_UNLOCK(st.mutex);

    if (done)
    {
      break;
    }
    if (disc)
    {
      if ((st.expected_bytes > 0u) && (st.received_bytes < st.expected_bytes))
      {
        exit_code = 3;
      }
      break;
    }
    msocket_sleep_ms(10u);
  }

  msocket_close(sock);
  msocket_delete(sock);
  MUTEX_DESTROY(st.mutex);

  char stop_line[128];
  snprintf(stop_line, sizeof(stop_line), "{\"event\":\"stopped\",\"sigusr1_count\":%d}", (int)m_sigusr1_count);
  log_json_line(stop_line);
  return exit_code;
}

//////////////////////////////////////////////////////////////////////////////
// MAIN
//////////////////////////////////////////////////////////////////////////////

int main(int argc, char **argv)
{
  if ((argc == 2) && (strcmp(argv[1], "--tls-support") == 0))
  {
#if defined(MSOCKET_ENABLE_TLS)
    puts("enabled");
#else
    puts("disabled");
#endif
    return 0;
  }

  harness_config_t cfg;
  if (!parse_args(argc, argv, &cfg))
  {
    fprintf(stderr, "Usage: msocket_test_harness --tls-support | --mode server|client [options]\n");
    return 1;
  }

  install_signal_handlers(cfg.catch_sigusr1);
  msocket_os_init();
  MUTEX_INIT(m_log_mutex);
  MUTEX_INIT(m_conns_mutex);
  adt_ary_create(&m_active_conns, NULL);

  int rc = (cfg.mode == HARNESS_MODE_SERVER) ? run_server(&cfg) : run_client(&cfg);

  adt_ary_destroy(&m_active_conns);
  MUTEX_DESTROY(m_conns_mutex);
  MUTEX_DESTROY(m_log_mutex);
  msocket_os_cleanup();
  return rc;
}
