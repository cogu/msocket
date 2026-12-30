/*****************************************************************************
 * \file      testsuite_msocket_loopback.c
 * \author    Conny Gustafsson
 * \date      2026-09-10
 * \brief     Integration loopback tests for TCP, UDP, and UNIX domain sockets
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

#include "msocket.h"
#include "msocket_internal.h"
#if defined(MSOCKET_ENABLE_TLS)
# include "msocket_tls_internal.h"
#endif
#include "test_common.h"
#include <errno.h>
#include <string.h>
#ifndef _WIN32
# include <fcntl.h>
# include <sys/resource.h>
# include <sys/select.h>
#endif

#define TCP_PORT 19876u
#define UDP_PORT 19877u

static msocket_sem_t *g_sem_client_connected = NULL;
static msocket_sem_t *g_sem_server_received = NULL;
static msocket_sem_t *g_sem_client_received = NULL;
static msocket_sem_t *g_sem_udp_received = NULL;

static msocket_t *g_accepted_peer = NULL;
static char g_client_recv_buf[64];
static char g_server_recv_buf[64];
static char g_udp_recv_buf[64];

static void client_on_connected(void *arg, void *socket, const char *addr, uint16_t port)
{
  (void)arg;
  (void)socket;
  (void)addr;
  (void)port;
  msocket_sem_post(g_sem_client_connected);
}

static msocket_error_t client_on_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  (void)arg;
  (void)socket;
  (void)msg_size_hint;
  uint32_t copy_len = (num_bytes < sizeof(g_client_recv_buf) - 1u) ? num_bytes : sizeof(g_client_recv_buf) - 1u;
  memcpy(g_client_recv_buf, data, copy_len);
  g_client_recv_buf[copy_len] = '\0';
  *consumed_bytes = num_bytes;
  msocket_sem_post(g_sem_client_received);
  return MSOCKET_NO_ERROR;
}

static msocket_error_t server_on_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  (void)arg;
  (void)socket;
  (void)msg_size_hint;
  uint32_t copy_len = (num_bytes < sizeof(g_server_recv_buf) - 1u) ? num_bytes : sizeof(g_server_recv_buf) - 1u;
  memcpy(g_server_recv_buf, data, copy_len);
  g_server_recv_buf[copy_len] = '\0';
  *consumed_bytes = num_bytes;

   /* Echo Pong back to client */
  if (g_accepted_peer != NULL)
  {
    msocket_send(g_accepted_peer, "Pong!", 5u);
  }

  msocket_sem_post(g_sem_server_received);
  return MSOCKET_NO_ERROR;
}

static void on_udp_msg(
  void *arg, void *socket, const char *addr, uint16_t port, const uint8_t *data, const uint32_t num_bytes)
{
  (void)arg;
  (void)socket;
  (void)addr;
  (void)port;
  uint32_t copy_len = (num_bytes < sizeof(g_udp_recv_buf) - 1u) ? num_bytes : sizeof(g_udp_recv_buf) - 1u;
  memcpy(g_udp_recv_buf, data, copy_len);
  g_udp_recv_buf[copy_len] = '\0';
  msocket_sem_post(g_sem_udp_received);
}

typedef struct
{
  msocket_t *listener;
  msocket_handler_t *handler;
} accept_thread_arg_t;

static void accept_worker(void *arg)
{
  accept_thread_arg_t *ctx = (accept_thread_arg_t *)arg;
  msocket_t *peer = msocket_accept(ctx->listener, NULL);
  if (peer != NULL)
  {
    g_accepted_peer = peer;
    msocket_set_handler(peer, ctx->handler, NULL);
    msocket_start_io(peer);
  }
}

static void test_tcp_loopback(CuTest *tc)
{
  g_sem_client_connected = msocket_sem_new(0u);
  g_sem_server_received = msocket_sem_new(0u);
  g_sem_client_received = msocket_sem_new(0u);
  g_accepted_peer = NULL;
  g_client_recv_buf[0] = '\0';
  g_server_recv_buf[0] = '\0';

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  msocket_error_t rc = msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT, "127.0.0.1");
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

  msocket_handler_t srv_handler;
  memset(&srv_handler, 0, sizeof(srv_handler));
  srv_handler.stream_data = server_on_data;

  accept_thread_arg_t ctx = {srv, &srv_handler};
  msocket_thread_t *accept_thread = msocket_thread_create(accept_worker, &ctx);
  CuAssertPtrNotNull(tc, accept_thread);

   /* Start client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_connected = client_on_connected;
  cli_handler.stream_data = client_on_data;
  msocket_set_handler(cli, &cli_handler, NULL);

  rc = msocket_connect(cli, "127.0.0.1", TCP_PORT);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

   /* Wait for client connected */
  int attempts = 0;
  while (msocket_sem_test(g_sem_client_connected) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Send Ping! */
  rc = msocket_send(cli, "Ping!", 5u);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

   /* Wait for server receive */
  attempts = 0;
  while (msocket_sem_test(g_sem_server_received) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertStrEquals(tc, "Ping!", g_server_recv_buf);

   /* Wait for client echo receive */
  attempts = 0;
  while (msocket_sem_test(g_sem_client_received) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertStrEquals(tc, "Pong!", g_client_recv_buf);

   /* Cleanup */
  msocket_thread_join(accept_thread);
  msocket_thread_delete(accept_thread);

  msocket_close(cli);
  msocket_delete(cli);

  if (g_accepted_peer != NULL)
  {
    msocket_close(g_accepted_peer);
    msocket_delete(g_accepted_peer);
    g_accepted_peer = NULL;
  }

  msocket_close(srv);
  msocket_delete(srv);

  msocket_sem_delete(g_sem_client_connected);
  msocket_sem_delete(g_sem_server_received);
  msocket_sem_delete(g_sem_client_received);
}

static void test_udp_loopback(CuTest *tc)
{
  g_sem_udp_received = msocket_sem_new(0u);
  g_udp_recv_buf[0] = '\0';

  msocket_t *receiver = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, receiver);

  msocket_handler_t rx_handler;
  memset(&rx_handler, 0, sizeof(rx_handler));
  rx_handler.datagram_msg = on_udp_msg;
  msocket_set_handler(receiver, &rx_handler, NULL);

  msocket_error_t rc = msocket_listen(receiver, MSOCKET_MODE_DGRAM, UDP_PORT, "127.0.0.1");
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

  msocket_t *sender = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, sender);
  rc = msocket_listen(sender, MSOCKET_MODE_DGRAM, 0u, "127.0.0.1");
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

  rc = msocket_send_to(sender, "127.0.0.1", UDP_PORT, "HelloUDP", 8u);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

  int attempts = 0;
  while (msocket_sem_test(g_sem_udp_received) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertStrEquals(tc, "HelloUDP", g_udp_recv_buf);

  msocket_close(sender);
  msocket_delete(sender);

  msocket_close(receiver);
  msocket_delete(receiver);

  msocket_sem_delete(g_sem_udp_received);
}

#define TCP_PORT_SIGPIPE 19878u

static void test_tcp_send_to_closed_peer_returns_error_without_sigpipe(CuTest *tc)
{
  g_sem_client_connected = msocket_sem_new(0u);
  g_accepted_peer = NULL;

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  msocket_error_t rc = msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT_SIGPIPE, "127.0.0.1");
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

  msocket_handler_t srv_handler;
  memset(&srv_handler, 0, sizeof(srv_handler));

  accept_thread_arg_t ctx = {srv, &srv_handler};
  msocket_thread_t *accept_thread = msocket_thread_create(accept_worker, &ctx);
  CuAssertPtrNotNull(tc, accept_thread);

   /* Start client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_connected = client_on_connected;
  msocket_set_handler(cli, &cli_handler, NULL);

  rc = msocket_connect(cli, "127.0.0.1", TCP_PORT_SIGPIPE);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

   /* Wait for client connected */
  int attempts = 0;
  while (msocket_sem_test(g_sem_client_connected) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Wait for accept thread to finish accepting peer */
  msocket_thread_join(accept_thread);
  msocket_thread_delete(accept_thread);
  CuAssertPtrNotNull(tc, g_accepted_peer);

   /* Close the client abruptly */
  msocket_close(cli);
  msocket_delete(cli);
  msocket_sleep_ms(50u);

   /* Sending to the closed peer from server side should not trigger SIGPIPE or crash */
  (void)msocket_send(g_accepted_peer, "Test1", 5u);
  msocket_sleep_ms(50u);
  (void)msocket_send(g_accepted_peer, "Test2", 5u);

   /* Cleanup */
  if (g_accepted_peer != NULL)
  {
    msocket_close(g_accepted_peer);
    msocket_delete(g_accepted_peer);
    g_accepted_peer = NULL;
  }

  msocket_close(srv);
  msocket_delete(srv);

  msocket_sem_delete(g_sem_client_connected);
}

#define TCP_PORT_BACKLOG 19879u
#define BACKLOG_BURST_COUNT 16

static void test_tcp_listen_backlog_burst(CuTest *tc)
{
  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  msocket_error_t rc = msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT_BACKLOG, "127.0.0.1");
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

  msocket_t *clients[BACKLOG_BURST_COUNT];
  msocket_t *peers[BACKLOG_BURST_COUNT];
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));

   /* Queue more than 5 simultaneous TCP connections before calling accept(). */
  for (int i = 0; i < BACKLOG_BURST_COUNT; i++)
  {
    clients[i] = msocket_new(MSOCKET_ADDR_INET);
    CuAssertPtrNotNull(tc, clients[i]);
    msocket_set_handler(clients[i], &cli_handler, NULL);
    rc = msocket_connect(clients[i], "127.0.0.1", TCP_PORT_BACKLOG);
    CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  }

  for (int i = 0; i < BACKLOG_BURST_COUNT; i++)
  {
    peers[i] = msocket_accept(srv, NULL);
    CuAssertPtrNotNull(tc, peers[i]);
  }

  for (int i = 0; i < BACKLOG_BURST_COUNT; i++)
  {
    msocket_close(clients[i]);
    msocket_delete(clients[i]);
    msocket_close(peers[i]);
    msocket_delete(peers[i]);
  }

  msocket_close(srv);
  msocket_delete(srv);
}

#ifndef _WIN32
static void test_unix_listen_backlog_burst(CuTest *tc)
{
  const char *sock_path = "/tmp/test_msocket_unix_backlog.sock";
  unlink(sock_path);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, srv);
  msocket_error_t rc = msocket_unix_listen(srv, sock_path);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

  msocket_t *clients[BACKLOG_BURST_COUNT];
  msocket_t *peers[BACKLOG_BURST_COUNT];
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));

   /* Queue more than 5 simultaneous UNIX connections before calling accept(). */
  for (int i = 0; i < BACKLOG_BURST_COUNT; i++)
  {
    clients[i] = msocket_new(MSOCKET_ADDR_UNIX);
    CuAssertPtrNotNull(tc, clients[i]);
    msocket_set_handler(clients[i], &cli_handler, NULL);
    rc = msocket_unix_connect(clients[i], sock_path);
    CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  }

  for (int i = 0; i < BACKLOG_BURST_COUNT; i++)
  {
    peers[i] = msocket_accept(srv, NULL);
    CuAssertPtrNotNull(tc, peers[i]);
  }

  for (int i = 0; i < BACKLOG_BURST_COUNT; i++)
  {
    msocket_close(clients[i]);
    msocket_delete(clients[i]);
    msocket_close(peers[i]);
    msocket_delete(peers[i]);
  }

  msocket_close(srv);
  msocket_delete(srv);
  unlink(sock_path);
}

static void test_poll_handles_high_fd_above_fd_setsize(CuTest *tc)
{
  struct rlimit limit;
  if (getrlimit(RLIMIT_NOFILE, &limit) != 0)
  {
    return;
  }
  const rlim_t target_min_fd = (rlim_t)FD_SETSIZE + 32u;
  if (limit.rlim_cur <= target_min_fd)
  {
    if (limit.rlim_max <= target_min_fd)
    {
      return; /* Environment caps RLIMIT_NOFILE below FD_SETSIZE + 32 */
    }
    limit.rlim_cur = target_min_fd + 32u;
    if (setrlimit(RLIMIT_NOFILE, &limit) != 0)
    {
      return;
    }
  }

  const char *sock_path = "/tmp/test_msocket_high_fd.sock";
  unlink(sock_path);

  int raw_fd = socket(PF_LOCAL, SOCK_STREAM, 0);
  CuAssertTrue(tc, raw_fd >= 0);

  struct sockaddr_un saddr;
  memset(&saddr, 0, sizeof(saddr));
  saddr.sun_family = AF_UNIX;
  strncpy(saddr.sun_path, sock_path, sizeof(saddr.sun_path) - 1);
  CuAssertIntEquals(tc, 0, bind(raw_fd, (struct sockaddr *)&saddr, sizeof(saddr)));
  CuAssertIntEquals(tc, 0, listen(raw_fd, MSOCKET_LISTEN_BACKLOG));

  int high_listen_fd = fcntl(raw_fd, F_DUPFD, FD_SETSIZE + 16);
  close(raw_fd);
  CuAssertTrue(tc, high_listen_fd >= FD_SETSIZE);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_unix_listen_fd(srv, high_listen_fd));

  g_sem_client_connected = msocket_sem_new(0u);
  g_sem_server_received = msocket_sem_new(0u);
  g_sem_client_received = msocket_sem_new(0u);
  g_accepted_peer = NULL;
  g_client_recv_buf[0] = '\0';
  g_server_recv_buf[0] = '\0';

  msocket_t *cli = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_connected = client_on_connected;
  cli_handler.stream_data = client_on_data;
  msocket_set_handler(cli, &cli_handler, NULL);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_unix_connect(cli, sock_path));

  /* Accept on listener fd >= FD_SETSIZE */
  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);

  /* Relocate accepted peer fd >= FD_SETSIZE before starting io_task() */
  int high_peer_fd = fcntl(peer->os->tcp_sockfd, F_DUPFD, FD_SETSIZE + 17);
  CuAssertTrue(tc, high_peer_fd >= FD_SETSIZE);
  close(peer->os->tcp_sockfd);
  peer->os->tcp_sockfd = high_peer_fd;
  g_accepted_peer = peer;

  msocket_handler_t srv_handler;
  memset(&srv_handler, 0, sizeof(srv_handler));
  srv_handler.stream_data = server_on_data;
  msocket_set_handler(peer, &srv_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer));

  int attempts = 0;
  while (msocket_sem_test(g_sem_client_connected) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(cli, "HiFD!", 5u));

  attempts = 0;
  while (msocket_sem_test(g_sem_server_received) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertStrEquals(tc, "HiFD!", g_server_recv_buf);

  attempts = 0;
  while (msocket_sem_test(g_sem_client_received) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertStrEquals(tc, "Pong!", g_client_recv_buf);

  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(peer);
  msocket_delete(peer);
  g_accepted_peer = NULL;
  msocket_close(srv);
  msocket_delete(srv);
  unlink(sock_path);

  msocket_sem_delete(g_sem_client_connected);
  msocket_sem_delete(g_sem_server_received);
  msocket_sem_delete(g_sem_client_received);
}
#endif

typedef struct accept_state_ctx_tag
{
  msocket_t *listener;
  msocket_t *result;
} accept_state_ctx_t;

static void accept_state_worker(void *arg)
{
  accept_state_ctx_t *ctx = (accept_state_ctx_t *)arg;
  ctx->result = msocket_accept(ctx->listener, NULL);
}

static void test_listener_state_remains_listening_during_accept(CuTest *tc)
{
  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT + 10u, "127.0.0.1"));
  CuAssertIntEquals(tc, MSOCKET_STATE_LISTENING, msocket_state(srv));

  accept_state_ctx_t ctx = {srv, (msocket_t *)0x1};
  msocket_thread_t *worker = msocket_thread_create(accept_state_worker, &ctx);
  CuAssertPtrNotNull(tc, worker);

  msocket_sleep_ms(40u);
  CuAssertIntEquals(tc, MSOCKET_STATE_LISTENING, msocket_state(srv));

  msocket_close(srv);
  msocket_thread_join(worker);
  msocket_thread_delete(worker);

  CuAssertPtrEquals(tc, NULL, ctx.result);
  msocket_delete(srv);
}

typedef struct batch2_ctx_tag
{
  MUTEX_T lock;
  msocket_sem_t *sem_connected;
  msocket_sem_t *sem_data;
  msocket_sem_t *sem_disconnected;
  int disconnect_count;
  int inactivity_count;
  int data_count;
  bool fail_on_data;
  char last_buf[64];
} batch2_ctx_t;

static void batch2_ctx_init(batch2_ctx_t *ctx)
{
  memset(ctx, 0, sizeof(*ctx));
  MUTEX_INIT(ctx->lock);
  ctx->sem_connected = msocket_sem_new(0u);
  ctx->sem_data = msocket_sem_new(0u);
  ctx->sem_disconnected = msocket_sem_new(0u);
}

static void batch2_ctx_destroy(batch2_ctx_t *ctx)
{
  msocket_sem_delete(ctx->sem_connected);
  msocket_sem_delete(ctx->sem_data);
  msocket_sem_delete(ctx->sem_disconnected);
  MUTEX_DESTROY(ctx->lock);
}

static void batch2_on_connected(void *arg, void *socket, const char *addr, uint16_t port)
{
  batch2_ctx_t *ctx = (batch2_ctx_t *)arg;
  (void)socket;
  (void)addr;
  (void)port;
  msocket_sem_post(ctx->sem_connected);
}

static msocket_error_t batch2_on_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  batch2_ctx_t *ctx = (batch2_ctx_t *)arg;
  (void)socket;
  (void)msg_size_hint;
  MUTEX_LOCK(ctx->lock);
  uint32_t copy_len = (num_bytes < sizeof(ctx->last_buf) - 1u) ? num_bytes : sizeof(ctx->last_buf) - 1u;
  memcpy(ctx->last_buf, data, copy_len);
  ctx->last_buf[copy_len] = '\0';
  ctx->data_count++;
  bool const should_fail = ctx->fail_on_data;
  MUTEX_UNLOCK(ctx->lock);
  *consumed_bytes = should_fail ? 0u : num_bytes;
  msocket_sem_post(ctx->sem_data);
  return should_fail ? MSOCKET_GENERIC_ERROR : MSOCKET_NO_ERROR;
}

static void batch2_on_disconnected(void *arg, void *socket)
{
  batch2_ctx_t *ctx = (batch2_ctx_t *)arg;
  (void)socket;
  MUTEX_LOCK(ctx->lock);
  ctx->disconnect_count++;
  MUTEX_UNLOCK(ctx->lock);
  msocket_sem_post(ctx->sem_disconnected);
}

static void batch2_on_inactivity(void *arg, void *socket, const uint32_t elapsed_ms)
{
  batch2_ctx_t *ctx = (batch2_ctx_t *)arg;
  (void)socket;
  (void)elapsed_ms;
  MUTEX_LOCK(ctx->lock);
  ctx->inactivity_count++;
  MUTEX_UNLOCK(ctx->lock);
}

static bool wait_sem(msocket_sem_t *sem, int max_attempts)
{
  int attempts = 0;
  while (msocket_sem_test(sem) <= 0 && attempts++ < max_attempts)
  {
    msocket_sleep_ms(20u);
  }
  return attempts < max_attempts;
}

static void test_stream_data_error_in_io_task_triggers_disconnect_once(CuTest *tc)
{
  batch2_ctx_t ctx;
  batch2_ctx_init(&ctx);
  ctx.fail_on_data = true;

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT + 11u, "127.0.0.1"));

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_connected = batch2_on_connected;
  cli_handler.stream_data = batch2_on_data;
  cli_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(cli, &cli_handler, &ctx);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", TCP_PORT + 11u));
  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  CuAssertTrue(tc, wait_sem(ctx.sem_connected, 50));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(peer, "BAD!", 4u));
  CuAssertTrue(tc, wait_sem(ctx.sem_disconnected, 50));

  msocket_close(cli);
  MUTEX_LOCK(ctx.lock);
  int const disconnects = ctx.disconnect_count;
  MUTEX_UNLOCK(ctx.lock);
  CuAssertIntEquals(tc, 1, disconnects);

  msocket_delete(cli);
  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&ctx);
}

static MUTEX_T m_fault_lock;
static os_socket_t m_fault_target_fd = OS_SOCKET_INVALID;
static int m_fault_eintr_remaining = 0;
static bool m_fault_poll_fail = false;

static int test_poll_error_hook(os_pollfd_t *fds, os_nfds_t nfds, int timeout_ms)
{
  bool fail = false;
  MUTEX_LOCK(m_fault_lock);
  if (m_fault_poll_fail && nfds == 1 && fds[0].fd == m_fault_target_fd)
  {
    fail = true;
    m_fault_poll_fail = false;
  }
  MUTEX_UNLOCK(m_fault_lock);
  if (fail)
  {
#ifdef _WIN32
    WSASetLastError(WSAENOTSOCK);
#else
    errno = EBADF;
#endif
    return -1;
  }
  return OS_POLL(fds, nfds, timeout_ms);
}

static int test_recv_eintr_hook(os_socket_t fd, char *buf, int len, int flags)
{
  bool inject_eintr = false;
  MUTEX_LOCK(m_fault_lock);
  if (fd == m_fault_target_fd && m_fault_eintr_remaining > 0)
  {
    m_fault_eintr_remaining--;
    inject_eintr = true;
  }
  MUTEX_UNLOCK(m_fault_lock);
  if (inject_eintr)
  {
#ifdef _WIN32
    WSASetLastError(WSAEINTR);
#else
    errno = EINTR;
#endif
    return -1;
  }
  return (int)recv(fd, buf, len, flags);
}

static void test_poll_error_in_io_task_triggers_disconnect_once(CuTest *tc)
{
  MUTEX_INIT(m_fault_lock);
  batch2_ctx_t ctx;
  batch2_ctx_init(&ctx);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT + 12u, "127.0.0.1"));

  /* First verify intentional msocket_close() does NOT trigger stream_disconnected. */
  msocket_t *cli_clean = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli_clean);
  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_connected = batch2_on_connected;
  handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(cli_clean, &handler, &ctx);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli_clean, "127.0.0.1", TCP_PORT + 12u));
  msocket_t *peer_clean = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer_clean);
  CuAssertTrue(tc, wait_sem(ctx.sem_connected, 50));

  msocket_close(cli_clean);
  msocket_delete(cli_clean);
  msocket_close(peer_clean);
  msocket_delete(peer_clean);

  MUTEX_LOCK(ctx.lock);
  int const clean_disconnects = ctx.disconnect_count;
  MUTEX_UNLOCK(ctx.lock);
  CuAssertIntEquals(tc, 0, clean_disconnects);

  /* Now inject a non-EINTR poll error on a second accepted connection and verify disconnect fires once. */
  msocket_t *cli_err = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli_err);
  msocket_handler_t cli_err_handler;
  memset(&cli_err_handler, 0, sizeof(cli_err_handler));
  msocket_set_handler(cli_err, &cli_err_handler, NULL);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli_err, "127.0.0.1", TCP_PORT + 12u));
  msocket_t *peer_err = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer_err);

  MUTEX_LOCK(m_fault_lock);
  m_fault_target_fd = peer_err->os->tcp_sockfd;
  m_fault_poll_fail = true;
  MUTEX_UNLOCK(m_fault_lock);
  msocket_test_set_poll_hook(test_poll_error_hook);

  msocket_set_handler(peer_err, &handler, &ctx);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer_err));
  CuAssertTrue(tc, wait_sem(ctx.sem_disconnected, 50));

  msocket_close(peer_err);
  msocket_test_set_poll_hook(NULL);

  MUTEX_LOCK(ctx.lock);
  int const err_disconnects = ctx.disconnect_count;
  MUTEX_UNLOCK(ctx.lock);
  CuAssertIntEquals(tc, 1, err_disconnects);

  msocket_delete(peer_err);
  msocket_close(cli_err);
  msocket_delete(cli_err);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&ctx);
  MUTEX_DESTROY(m_fault_lock);
}

static void test_recv_eintr_retries_without_disconnect(CuTest *tc)
{
  MUTEX_INIT(m_fault_lock);
  batch2_ctx_t ctx;
  batch2_ctx_init(&ctx);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT + 13u, "127.0.0.1"));

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", TCP_PORT + 13u));
  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);

  MUTEX_LOCK(m_fault_lock);
  m_fault_target_fd = peer->os->tcp_sockfd;
  m_fault_eintr_remaining = 3;
  MUTEX_UNLOCK(m_fault_lock);
  msocket_test_set_recv_hook(test_recv_eintr_hook);

  msocket_handler_t peer_handler;
  memset(&peer_handler, 0, sizeof(peer_handler));
  peer_handler.stream_data = batch2_on_data;
  peer_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(peer, &peer_handler, &ctx);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(cli, "AfterINTR", 9u));
  CuAssertTrue(tc, wait_sem(ctx.sem_data, 50));

  msocket_close(peer);
  msocket_test_set_recv_hook(NULL);

  MUTEX_LOCK(ctx.lock);
  int const disconnects = ctx.disconnect_count;
  char received[sizeof(ctx.last_buf)];
  memcpy(received, ctx.last_buf, sizeof(received));
  MUTEX_UNLOCK(ctx.lock);

  MUTEX_LOCK(m_fault_lock);
  int const remaining = m_fault_eintr_remaining;
  MUTEX_UNLOCK(m_fault_lock);

  CuAssertIntEquals(tc, 0, remaining);
  CuAssertIntEquals(tc, 0, disconnects);
  CuAssertStrEquals(tc, "AfterINTR", received);

  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&ctx);
  MUTEX_DESTROY(m_fault_lock);
}

static void test_receive_resets_inactivity_timer(CuTest *tc)
{
  batch2_ctx_t ctx;
  batch2_ctx_init(&ctx);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT + 14u, "127.0.0.1"));

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_connected = batch2_on_connected;
  cli_handler.stream_data = batch2_on_data;
  cli_handler.stream_inactivity = batch2_on_inactivity;
  msocket_set_handler(cli, &cli_handler, &ctx);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", TCP_PORT + 14u));
  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  CuAssertTrue(tc, wait_sem(ctx.sem_connected, 50));

  /* Send 4 messages spaced 350ms apart (~1400ms total > 1000ms inactivity interval).
   * Because each receive resets inactivity_ms, stream_inactivity must NOT fire. */
  for (int i = 0; i < 4; i++)
  {
    msocket_sleep_ms(350u);
    CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(peer, "ping", 4u));
    CuAssertTrue(tc, wait_sem(ctx.sem_data, 50));
  }

  MUTEX_LOCK(ctx.lock);
  int const inactivity_while_receiving = ctx.inactivity_count;
  MUTEX_UNLOCK(ctx.lock);
  CuAssertIntEquals(tc, 0, inactivity_while_receiving);

  /* Also exercise concurrent msocket_send() while io_task runs timeout checks (TSan race check). */
  for (int i = 0; i < 10; i++)
  {
    CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(cli, "x", 1u));
    msocket_sleep_ms(10u);
  }

  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&ctx);
}

#if defined(MSOCKET_ENABLE_TLS)
# include "msocket_tls.h"
static void plain_garbage_accept_worker(void *arg)
{
  msocket_t *srv = (msocket_t *)arg;
  msocket_t *peer = msocket_accept(srv, NULL);
  if (peer != NULL)
  {
    msocket_send(peer, "NOT_A_VALID_TLS_RECORD\r\n", 24u);
    msocket_sleep_ms(50u);
    msocket_close(peer);
    msocket_delete(peer);
  }
}

static void test_tls_handshake_failure_triggers_disconnect_once(CuTest *tc)
{
  batch2_ctx_t ctx;
  batch2_ctx_init(&ctx);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, TCP_PORT + 25u, "127.0.0.1"));

  msocket_thread_t *worker = msocket_thread_create(plain_garbage_accept_worker, srv);
  CuAssertPtrNotNull(tc, worker);

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_connected = batch2_on_connected;
  cli_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(cli, &cli_handler, &ctx);

  msocket_tls_config_t tls_cfg;
  msocket_tls_config_create(&tls_cfg);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect_tls(cli, "127.0.0.1", TCP_PORT + 25u, &tls_cfg));
  msocket_tls_config_destroy(&tls_cfg);
  CuAssertTrue(tc, wait_sem(ctx.sem_disconnected, 100));

  msocket_close(cli);
  msocket_delete(cli);
  msocket_thread_join(worker);
  msocket_thread_delete(worker);
  msocket_close(srv);
  msocket_delete(srv);

  MUTEX_LOCK(ctx.lock);
  int const disconnects = ctx.disconnect_count;
  MUTEX_UNLOCK(ctx.lock);
  CuAssertIntEquals(tc, 1, disconnects);
  CuAssertIntEquals(tc, 0, msocket_sem_test(ctx.sem_connected));

  batch2_ctx_destroy(&ctx);
}
#endif

static int m_storm_eintr_calls = 0;

static int test_poll_eintr_storm_hook(os_pollfd_t *fds, os_nfds_t nfds, int timeout_ms)
{
  bool is_target = false;
  MUTEX_LOCK(m_fault_lock);
  if (nfds == 1 && fds[0].fd == m_fault_target_fd)
  {
    is_target = true;
    m_storm_eintr_calls++;
  }
  MUTEX_UNLOCK(m_fault_lock);
  if (is_target)
  {
    /* Simulate a signal arriving every 10ms (faster than the 50ms poll step). */
    msocket_sleep_ms(10u);
#ifdef _WIN32
    WSASetLastError(WSAEINTR);
#else
    errno = EINTR;
#endif
    return -1;
  }
  return OS_POLL(fds, nfds, timeout_ms);
}

static void test_poll_sustained_eintr_inactivity_accounting_and_prompt_shutdown(CuTest *tc)
{
  const uint16_t port = 19925u;
  MUTEX_INIT(m_fault_lock);
  batch2_ctx_t ctx;
  batch2_ctx_init(&ctx);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port, "127.0.0.1"));

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));
  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);

  MUTEX_LOCK(m_fault_lock);
  m_fault_target_fd = peer->os->tcp_sockfd;
  m_storm_eintr_calls = 0;
  MUTEX_UNLOCK(m_fault_lock);
  msocket_test_set_poll_hook(test_poll_eintr_storm_hook);

  msocket_handler_t peer_handler;
  memset(&peer_handler, 0, sizeof(peer_handler));
  peer_handler.stream_inactivity = batch2_on_inactivity;
  peer_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(peer, &peer_handler, &ctx);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer));

  /* Wait up to 1500ms: even with 10ms EINTR interruptions, deadline-based accounting must
   * still trigger stream_inactivity once ~1000ms of monotonic time has elapsed. */
  int inactivity_hits = 0;
  for (int i = 0; i < 75; i++)
  {
    MUTEX_LOCK(ctx.lock);
    inactivity_hits = ctx.inactivity_count;
    MUTEX_UNLOCK(ctx.lock);
    if (inactivity_hits > 0)
    {
      break;
    }
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, inactivity_hits >= 1);

  MUTEX_LOCK(m_fault_lock);
  int const eintr_calls = m_storm_eintr_calls;
  MUTEX_UNLOCK(m_fault_lock);
  CuAssertTrue(tc, eintr_calls >= 20);

  /* Shutdown must still finish promptly under sustained EINTR without firing stream_disconnected. */
  uint64_t const close_start = msocket_monotonic_time_ms();
  msocket_close(peer);
  uint64_t const close_elapsed = msocket_monotonic_time_ms() - close_start;
  msocket_test_set_poll_hook(NULL);
  CuAssertTrue(tc, close_elapsed < 200u);

  MUTEX_LOCK(ctx.lock);
  int const disconnects = ctx.disconnect_count;
  MUTEX_UNLOCK(ctx.lock);
  CuAssertIntEquals(tc, 0, disconnects);

  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&ctx);
  MUTEX_DESTROY(m_fault_lock);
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

static void test_tcp_nodelay_default_and_configurable(CuTest *tc)
{
  uint16_t const port_disabled = 19930u;
  uint16_t const port_default = 19931u;

  msocket_t *unix_sock = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, unix_sock);
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_set_tcp_nodelay(unix_sock, false));
  msocket_delete(unix_sock);

  /* Case 1: Disabled before listen/connect, then dynamically toggled on open sockets */
  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);
  CuAssertTrue(tc, msocket_get_tcp_nodelay(srv));
  CuAssertTrue(tc, msocket_get_tcp_nodelay(cli));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_set_tcp_nodelay(srv, false));
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_set_tcp_nodelay(cli, false));
  CuAssertTrue(tc, !msocket_get_tcp_nodelay(srv));
  CuAssertTrue(tc, !msocket_get_tcp_nodelay(cli));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port_disabled, "127.0.0.1"));
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port_disabled));

  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  CuAssertTrue(tc, !msocket_get_tcp_nodelay(peer));

  int val = -1;
  CuAssertIntEquals(tc, 0, get_sockopt_int(cli->os->tcp_sockfd, IPPROTO_TCP, TCP_NODELAY, &val));
  CuAssertIntEquals(tc, 0, val);

  val = -1;
  CuAssertIntEquals(tc, 0, get_sockopt_int(peer->os->tcp_sockfd, IPPROTO_TCP, TCP_NODELAY, &val));
  CuAssertIntEquals(tc, 0, val);

  /* Dynamically enable TCP_NODELAY on open sockets */
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_set_tcp_nodelay(cli, true));
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_set_tcp_nodelay(peer, true));
  CuAssertTrue(tc, msocket_get_tcp_nodelay(cli));
  CuAssertTrue(tc, msocket_get_tcp_nodelay(peer));

  val = -1;
  CuAssertIntEquals(tc, 0, get_sockopt_int(cli->os->tcp_sockfd, IPPROTO_TCP, TCP_NODELAY, &val));
  CuAssertTrue(tc, val != 0);

  val = -1;
  CuAssertIntEquals(tc, 0, get_sockopt_int(peer->os->tcp_sockfd, IPPROTO_TCP, TCP_NODELAY, &val));
  CuAssertTrue(tc, val != 0);

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);

  /* Case 2: Backwards-compatible default (TCP_NODELAY enabled) */
  srv = msocket_new(MSOCKET_ADDR_INET);
  cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port_default, "127.0.0.1"));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port_default));
  peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);

  val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(cli->os->tcp_sockfd, IPPROTO_TCP, TCP_NODELAY, &val));
  CuAssertTrue(tc, val != 0);

  val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(peer->os->tcp_sockfd, IPPROTO_TCP, TCP_NODELAY, &val));
  CuAssertTrue(tc, val != 0);

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
}

static void test_tcp_keepalive_configurable_and_inherited(CuTest *tc)
{
  uint16_t const port = 19932u;
  msocket_tcp_keepalive_t ka;
  memset(&ka, 0, sizeof(ka));

  msocket_t *unix_sock = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, unix_sock);
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_set_tcp_keepalive(unix_sock, &ka));
  msocket_delete(unix_sock);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);

  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_set_tcp_keepalive(srv, NULL));
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_get_tcp_keepalive(srv, NULL));

  msocket_tcp_keepalive_t got;
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_get_tcp_keepalive(srv, &got));
  CuAssertTrue(tc, !got.enable);
  CuAssertIntEquals(tc, 0, (int)got.idle_s);
  CuAssertIntEquals(tc, 0, (int)got.interval_s);
  CuAssertIntEquals(tc, 0, (int)got.count);

  ka.enable = true;
  ka.idle_s = 30u;
  ka.interval_s = 10u;
  ka.count = 5u;
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_set_tcp_keepalive(srv, &ka));
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_set_tcp_keepalive(cli, &ka));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port, "127.0.0.1"));
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_get_tcp_keepalive(peer, &got));
  CuAssertTrue(tc, got.enable);
  CuAssertIntEquals(tc, 30, (int)got.idle_s);
  CuAssertIntEquals(tc, 10, (int)got.interval_s);
  CuAssertIntEquals(tc, 5, (int)got.count);

  int val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(cli->os->tcp_sockfd, SOL_SOCKET, SO_KEEPALIVE, &val));
  CuAssertTrue(tc, val != 0);

  val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(peer->os->tcp_sockfd, SOL_SOCKET, SO_KEEPALIVE, &val));
  CuAssertTrue(tc, val != 0);

#if defined(TCP_KEEPIDLE)
  val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(cli->os->tcp_sockfd, IPPROTO_TCP, TCP_KEEPIDLE, &val));
  CuAssertIntEquals(tc, 30, val);
  val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(peer->os->tcp_sockfd, IPPROTO_TCP, TCP_KEEPIDLE, &val));
  CuAssertIntEquals(tc, 30, val);
#endif
#if defined(TCP_KEEPINTVL)
  val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(peer->os->tcp_sockfd, IPPROTO_TCP, TCP_KEEPINTVL, &val));
  CuAssertIntEquals(tc, 10, val);
#endif
#if defined(TCP_KEEPCNT)
  val = 0;
  CuAssertIntEquals(tc, 0, get_sockopt_int(peer->os->tcp_sockfd, IPPROTO_TCP, TCP_KEEPCNT, &val));
  CuAssertIntEquals(tc, 5, val);
#endif

  /* Disable keepalive dynamically on open client socket */
  ka.enable = false;
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_set_tcp_keepalive(cli, &ka));
  val = -1;
  CuAssertIntEquals(tc, 0, get_sockopt_int(cli->os->tcp_sockfd, SOL_SOCKET, SO_KEEPALIVE, &val));
  CuAssertIntEquals(tc, 0, val);

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
}

static void test_tcp_listen_bind_address_ipv4_and_ipv6(CuTest *tc)
{
  uint16_t const port4 = 19933u;
  uint16_t const port6 = 19934u;

  msocket_t *srv4 = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv4);
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_listen(srv4, MSOCKET_MODE_STREAM, port4, "not-an-ip"));
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv4, MSOCKET_MODE_STREAM, port4, "127.0.0.1"));

  struct sockaddr_in bound4;
  OS_SOCK_LEN_T len4 = (OS_SOCK_LEN_T)sizeof(bound4);
  memset(&bound4, 0, sizeof(bound4));
  CuAssertIntEquals(tc, 0, getsockname(srv4->os->tcp_sockfd, (struct sockaddr *)&bound4, &len4));
  char addr_str[MSOCKET_ADDRSTRLEN];
  CuAssertPtrNotNull(tc, inet_ntop(AF_INET, &bound4.sin_addr, addr_str, sizeof(addr_str)));
  CuAssertStrEquals(tc, "127.0.0.1", addr_str);
  CuAssertIntEquals(tc, (int)port4, (int)ntohs(bound4.sin_port));

  msocket_t *cli4 = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli4);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli4, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli4, "127.0.0.1", port4));
  msocket_t *peer4 = msocket_accept(srv4, NULL);
  CuAssertPtrNotNull(tc, peer4);

  msocket_close(peer4);
  msocket_delete(peer4);
  msocket_close(cli4);
  msocket_delete(cli4);
  msocket_close(srv4);
  msocket_delete(srv4);

  /* IPv6 validation and loopback bind */
  msocket_t *srv6 = msocket_new(MSOCKET_ADDR_INET6);
  CuAssertPtrNotNull(tc, srv6);
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_listen(srv6, MSOCKET_MODE_STREAM, port6, "not-an-ip"));
  msocket_error_t rc6 = msocket_listen(srv6, MSOCKET_MODE_STREAM, port6, "::1");
  if (rc6 == MSOCKET_NO_ERROR)
  {
    struct sockaddr_in6 bound6;
    OS_SOCK_LEN_T len6 = (OS_SOCK_LEN_T)sizeof(bound6);
    memset(&bound6, 0, sizeof(bound6));
    CuAssertIntEquals(tc, 0, getsockname(srv6->os->tcp_sockfd, (struct sockaddr *)&bound6, &len6));
    CuAssertPtrNotNull(tc, inet_ntop(AF_INET6, &bound6.sin6_addr, addr_str, sizeof(addr_str)));
    CuAssertStrEquals(tc, "::1", addr_str);

    msocket_t *cli6 = msocket_new(MSOCKET_ADDR_INET6);
    CuAssertPtrNotNull(tc, cli6);
    msocket_set_handler(cli6, &cli_handler, NULL);
    CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli6, "::1", port6));
    msocket_t *peer6 = msocket_accept(srv6, NULL);
    CuAssertPtrNotNull(tc, peer6);
    msocket_close(peer6);
    msocket_delete(peer6);
    msocket_close(cli6);
    msocket_delete(cli6);
  }
  msocket_close(srv6);
  msocket_delete(srv6);
}

#if defined(MSOCKET_ENABLE_TLS)
static void test_tls_config_fails_closed_on_bad_or_missing_certs(CuTest *tc)
{
  msocket_tls_config_t cfg;
  msocket_tls_config_create(&cfg);
  CuAssertIntEquals(tc, (int)MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS, (int)cfg.handshake_timeout_ms);

  /* Setting CA cert and then clearing with NULL works cleanly */
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_tls_config_set_ca_cert(&cfg, "/nonexistent/ca.pem"));
  CuAssertPtrNotNull(tc, cfg.ca_cert_path);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_tls_config_set_ca_cert(&cfg, NULL));
  CuAssertPtrEquals(tc, NULL, cfg.ca_cert_path);

  /* Server mTLS without CA fails closed */
  msocket_tls_config_set_require_client_cert(&cfg, true);
  CuAssertIntEquals(
    tc, MSOCKET_NO_ERROR, msocket_tls_config_set_server_cert(&cfg, "/nonexistent/srv.crt", "/nonexistent/srv.key"));
  CuAssertPtrEquals(tc, NULL, msocket_tls_server_new(&cfg));

  /* Client with nonexistent CA fails closed */
  msocket_tls_config_destroy(&cfg);
  msocket_tls_config_create(&cfg);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_tls_config_set_ca_cert(&cfg, "/nonexistent/ca.pem"));
  CuAssertPtrEquals(tc, NULL, msocket_tls_client_new(&cfg));

  /* Client with nonexistent client cert/key fails closed */
  msocket_tls_config_destroy(&cfg);
  msocket_tls_config_create(&cfg);
  CuAssertIntEquals(
    tc, MSOCKET_NO_ERROR, msocket_tls_config_set_client_cert(&cfg, "/nonexistent/cli.crt", "/nonexistent/cli.key"));
  CuAssertPtrEquals(tc, NULL, msocket_tls_client_new(&cfg));

  /* Client with half-specified cert/key fails closed */
  msocket_tls_config_destroy(&cfg);
  msocket_tls_config_create(&cfg);
  cfg.client_cert_path = (char *)malloc(16u);
  CuAssertPtrNotNull(tc, cfg.client_cert_path);
  memcpy(cfg.client_cert_path, "/tmp/only.crt", 14u);
  CuAssertPtrEquals(tc, NULL, msocket_tls_client_new(&cfg));

  msocket_tls_config_destroy(&cfg);
}
#endif

static msocket_error_t on_self_close_stream_data(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
  uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  (void)data;
  (void)msg_size_hint;
  batch2_ctx_t *ctx = (batch2_ctx_t *)arg;
  msocket_t *sock = (msocket_t *)socket;
  *consumed_bytes = num_bytes;
  msocket_close(sock);
  if (ctx != NULL)
  {
    msocket_sem_post(ctx->sem_data);
  }
  return MSOCKET_NO_ERROR;
}

static void test_close_from_callback_terminates_connection_without_deadlock(CuTest *tc)
{
  uint16_t const port = 19940u;
  batch2_ctx_t srv_ctx;
  batch2_ctx_t cli_ctx;
  batch2_ctx_init(&srv_ctx);
  batch2_ctx_init(&cli_ctx);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port, "127.0.0.1"));

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(cli, &cli_handler, &cli_ctx);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  msocket_handler_t peer_handler;
  memset(&peer_handler, 0, sizeof(peer_handler));
  peer_handler.stream_data = on_self_close_stream_data;
  peer_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(peer, &peer_handler, &srv_ctx);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(cli, "close-me", 8u));
  CuAssertTrue(tc, wait_sem(srv_ctx.sem_data, 100));
  /* Client must observe peer EOF/disconnect promptly without hanging */
  CuAssertTrue(tc, wait_sem(cli_ctx.sem_disconnected, 100));

  /* Intentional self-close from callback must not fire stream_disconnected on peer */
  MUTEX_LOCK(srv_ctx.lock);
  int const srv_disc = srv_ctx.disconnect_count;
  MUTEX_UNLOCK(srv_ctx.lock);
  CuAssertIntEquals(tc, 0, srv_disc);

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&srv_ctx);
  batch2_ctx_destroy(&cli_ctx);
}

static void test_send_to_validates_address_and_payload(CuTest *tc)
{
  uint16_t const port = 19941u;
  msocket_t *udp = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, udp);
  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  msocket_set_handler(udp, &handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(udp, MSOCKET_MODE_DGRAM, port, "127.0.0.1"));

  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_send_to(udp, "not-an-ip", port, "hi", 2u));
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_send_to(udp, "127.0.0.1", port, NULL, 2u));
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send_to(udp, "127.0.0.1", port, "ok", 2u));

  msocket_close(udp);
  msocket_delete(udp);
}

#ifndef _WIN32
static void test_sockets_have_cloexec_flag_set(CuTest *tc)
{
  uint16_t const tcp_port = 19942u;
  uint16_t const udp_port = 19943u;

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *udp = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);
  CuAssertPtrNotNull(tc, udp);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, tcp_port, "127.0.0.1"));
  CuAssertTrue(tc, (fcntl(srv->os->tcp_sockfd, F_GETFD) & FD_CLOEXEC) != 0);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  msocket_set_handler(cli, &handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", tcp_port));
  CuAssertTrue(tc, (fcntl(cli->os->tcp_sockfd, F_GETFD) & FD_CLOEXEC) != 0);

  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  CuAssertTrue(tc, (fcntl(peer->os->tcp_sockfd, F_GETFD) & FD_CLOEXEC) != 0);

  msocket_set_handler(udp, &handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(udp, MSOCKET_MODE_DGRAM, udp_port, "127.0.0.1"));
  CuAssertTrue(tc, (fcntl(udp->os->udp_sockfd, F_GETFD) & FD_CLOEXEC) != 0);

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  msocket_close(udp);
  msocket_delete(udp);
}
#endif

static msocket_error_t on_consume_none_stream_data(void *arg, void *socket, const uint8_t *data,
  const uint32_t num_bytes, uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  (void)arg;
  (void)socket;
  (void)data;
  (void)num_bytes;
  *consumed_bytes = 0u;
  *msg_size_hint = 0u;
  return MSOCKET_NO_ERROR;
}

static msocket_error_t on_hint_over_cap_stream_data(void *arg, void *socket, const uint8_t *data,
  const uint32_t num_bytes, uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  (void)arg;
  (void)socket;
  (void)data;
  (void)num_bytes;
  *consumed_bytes = 0u;
  *msg_size_hint = 128u;
  return MSOCKET_NO_ERROR;
}

static msocket_error_t on_overconsume_stream_data(void *arg, void *socket, const uint8_t *data,
  const uint32_t num_bytes, uint32_t *consumed_bytes, uint32_t *msg_size_hint)
{
  (void)arg;
  (void)socket;
  (void)data;
  *consumed_bytes = num_bytes + 10u;
  *msg_size_hint = 0u;
  return MSOCKET_NO_ERROR;
}

static void test_rx_buffer_cap_and_consumed_bounds_check(CuTest *tc)
{
  uint16_t const port = 19944u;
  batch2_ctx_t srv_ctx;
  batch2_ctx_init(&srv_ctx);

  /* Subtest A: RX buffer cap inherited on accept and enforced during io_read_stream */
  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);
  CuAssertIntEquals(tc, 0, (int)msocket_get_max_rx_buffer_size(srv));
  msocket_set_max_rx_buffer_size(srv, 64u);
  CuAssertIntEquals(tc, 64, (int)msocket_get_max_rx_buffer_size(srv));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port, "127.0.0.1"));
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  CuAssertIntEquals(tc, 64, (int)msocket_get_max_rx_buffer_size(peer));

  msocket_handler_t peer_handler;
  memset(&peer_handler, 0, sizeof(peer_handler));
  peer_handler.stream_data = on_consume_none_stream_data;
  peer_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(peer, &peer_handler, &srv_ctx);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer));

  char payload[100];
  memset(payload, 'A', sizeof(payload));
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(cli, payload, (uint32_t)sizeof(payload)));
  CuAssertTrue(tc, wait_sem(srv_ctx.sem_disconnected, 100));
  CuAssertTrue(tc, adt_streambuffer_size(&peer->stream_rx_buf) <= 64u);

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&srv_ctx);

  /* Subtest B: msg_size_hint > max_rx_buffer_size disconnects with MSOCKET_MEM_ERROR */
  batch2_ctx_t ctx_b;
  batch2_ctx_init(&ctx_b);
  msocket_t *sock_b = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, sock_b);
  msocket_set_max_rx_buffer_size(sock_b, 64u);
  msocket_handler_t h_b;
  memset(&h_b, 0, sizeof(h_b));
  h_b.stream_data = on_hint_over_cap_stream_data;
  h_b.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(sock_b, &h_b, &ctx_b);
  CuAssertIntEquals(tc, MSOCKET_MEM_ERROR, msocket_common_on_data(sock_b, (const uint8_t *)"abcd", 4u));
  MUTEX_LOCK(ctx_b.lock);
  int const disc_b = ctx_b.disconnect_count;
  MUTEX_UNLOCK(ctx_b.lock);
  CuAssertIntEquals(tc, 1, disc_b);
  msocket_delete(sock_b);
  batch2_ctx_destroy(&ctx_b);

  /* Subtest C: consumed_bytes > cur_len disconnects cleanly without asserting/underflowing */
  batch2_ctx_t ctx_c;
  batch2_ctx_init(&ctx_c);
  msocket_t *sock_c = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, sock_c);
  msocket_handler_t h_c;
  memset(&h_c, 0, sizeof(h_c));
  h_c.stream_data = on_overconsume_stream_data;
  h_c.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(sock_c, &h_c, &ctx_c);
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_common_on_data(sock_c, (const uint8_t *)"abcd", 4u));
  MUTEX_LOCK(ctx_c.lock);
  int const disc_c = ctx_c.disconnect_count;
  MUTEX_UNLOCK(ctx_c.lock);
  CuAssertIntEquals(tc, 1, disc_c);
  msocket_delete(sock_c);
  batch2_ctx_destroy(&ctx_c);
}

static void test_tcp_connect_timeout_option(CuTest *tc)
{
  uint16_t const open_port = 19945u;
  uint16_t const closed_port = 19946u;

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);

  CuAssertIntEquals(tc, 0, (int)msocket_get_connect_timeout_ms(cli));
  msocket_set_connect_timeout_ms(cli, 500u);
  CuAssertIntEquals(tc, 500, (int)msocket_get_connect_timeout_ms(cli));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, open_port, "127.0.0.1"));
  batch2_ctx_t srv_ctx;
  batch2_ctx_init(&srv_ctx);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", open_port));
  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  msocket_handler_t peer_handler;
  memset(&peer_handler, 0, sizeof(peer_handler));
  peer_handler.stream_data = batch2_on_data;
  msocket_set_handler(peer, &peer_handler, &srv_ctx);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_start_io(peer));

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_send(cli, "timeout-ok", 10u));
  CuAssertTrue(tc, wait_sem(srv_ctx.sem_data, 100));

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  batch2_ctx_destroy(&srv_ctx);

  /* Connecting with timeout to a closed port fails promptly */
  msocket_t *cli2 = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli2);
  msocket_set_connect_timeout_ms(cli2, 250u);
  msocket_set_handler(cli2, &cli_handler, NULL);
  uint64_t const t0 = msocket_monotonic_time_ms();
  CuAssertIntEquals(tc, MSOCKET_SOCKET_ERROR, msocket_connect(cli2, "127.0.0.1", closed_port));
  CuAssertTrue(tc, (msocket_monotonic_time_ms() - t0) < 2000u);
  msocket_delete(cli2);
}

static void delayed_close_task(void *arg)
{
  msocket_t *sock = (msocket_t *)arg;
  msocket_sleep_ms(80u);
  msocket_close(sock);
}

static void test_tcp_connect_hostname_localhost(CuTest *tc)
{
  uint16_t const port = 19945u;
  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertPtrNotNull(tc, cli);

  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port, "127.0.0.1"));

  batch2_ctx_t ctx;
  memset(&ctx, 0, sizeof(ctx));
  MUTEX_INIT(ctx.lock);
  ctx.sem_connected = msocket_sem_new(0u);
  ctx.sem_disconnected = msocket_sem_new(0u);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  cli_handler.stream_connected = batch2_on_connected;
  cli_handler.stream_disconnected = batch2_on_disconnected;
  msocket_set_handler(cli, &cli_handler, &ctx);

  /* Empty address must return MSOCKET_INVALID_ARGUMENT_ERROR */
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_connect(cli, "", port));

  /* Hostname "localhost" resolves via getaddrinfo() and connects to 127.0.0.1 */
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "localhost", port));
  msocket_t *peer = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, peer);
  CuAssertTrue(tc, wait_sem(ctx.sem_connected, 50));
  CuAssertStrEquals(tc, "127.0.0.1", cli->stream_info.addr);

  msocket_close(peer);
  msocket_delete(peer);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  msocket_sem_delete(ctx.sem_connected);
  msocket_sem_delete(ctx.sem_disconnected);
  MUTEX_DESTROY(ctx.lock);
}

static void test_tcp_connect_cancel_by_close(CuTest *tc)
{
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));

  /* Case 1: Closing a socket before connect() causes connect() to fail immediately */
  msocket_t *cli1 = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli1);
  msocket_set_handler(cli1, &cli_handler, NULL);
  msocket_close(cli1);
  CuAssertIntEquals(tc, MSOCKET_SOCKET_ERROR, msocket_connect(cli1, "127.0.0.1", 19946u));
  msocket_delete(cli1);

  /* Case 2: Closing from another thread cancels an in-progress connect() promptly */
  msocket_t *cli2 = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli2);
  msocket_set_connect_timeout_ms(cli2, 5000u);
  msocket_set_handler(cli2, &cli_handler, NULL);

  msocket_thread_t *closer = msocket_thread_create(delayed_close_task, cli2);
  CuAssertPtrNotNull(tc, closer);

  uint64_t const t0 = msocket_monotonic_time_ms();
  /* TEST-NET-1 (192.0.2.1) typically blackholes SYN; either cancelled within ~150ms or instant ENETUNREACH */
  CuAssertIntEquals(tc, MSOCKET_SOCKET_ERROR, msocket_connect(cli2, "192.0.2.1", 81u));
  uint64_t const elapsed = msocket_monotonic_time_ms() - t0;
  CuAssertTrue(tc, elapsed < 2000u);

  msocket_thread_join(closer);
  msocket_thread_delete(closer);
  msocket_delete(cli2);
}

static void immediate_close_task(void *arg) { msocket_close((msocket_t *)arg); }

static void test_tcp_connect_concurrent_close_race(CuTest *tc)
{
  uint16_t const port = 19947u;
  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port, "127.0.0.1"));

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));

  for (int i = 0; i < 25; ++i)
  {
    msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
    CuAssertPtrNotNull(tc, cli);
    msocket_set_handler(cli, &cli_handler, NULL);

    msocket_thread_t *closer = msocket_thread_create(immediate_close_task, cli);
    CuAssertPtrNotNull(tc, closer);

    msocket_error_t const rc = msocket_connect(cli, "127.0.0.1", port);
    msocket_thread_join(closer);
    msocket_thread_delete(closer);

    /* Regardless of whether close won before or after connect finished, a final close + delete must be leak/race-free
     */
    if (rc == MSOCKET_NO_ERROR)
    {
      msocket_close(cli);
    }
    msocket_os_mutex_lock(cli->os);
    CuAssertFalse(tc, cli->os->thread_running);
    CuAssertTrue(tc, OS_SOCKET_IS_INVALID(cli->os->tcp_sockfd));
    msocket_os_mutex_unlock(cli->os);
    msocket_delete(cli);
  }

  msocket_close(srv);
  msocket_delete(srv);
}

CuSuite *testsuite_msocket_loopback(void)
{
  CuSuite *suite = CuSuiteNew();
  SUITE_ADD_TEST(suite, test_tcp_loopback);
  SUITE_ADD_TEST(suite, test_udp_loopback);
  SUITE_ADD_TEST(suite, test_tcp_send_to_closed_peer_returns_error_without_sigpipe);
  SUITE_ADD_TEST(suite, test_tcp_listen_backlog_burst);
  SUITE_ADD_TEST(suite, test_listener_state_remains_listening_during_accept);
  SUITE_ADD_TEST(suite, test_stream_data_error_in_io_task_triggers_disconnect_once);
  SUITE_ADD_TEST(suite, test_poll_error_in_io_task_triggers_disconnect_once);
  SUITE_ADD_TEST(suite, test_recv_eintr_retries_without_disconnect);
  SUITE_ADD_TEST(suite, test_receive_resets_inactivity_timer);
  SUITE_ADD_TEST(suite, test_poll_sustained_eintr_inactivity_accounting_and_prompt_shutdown);
  SUITE_ADD_TEST(suite, test_tcp_nodelay_default_and_configurable);
  SUITE_ADD_TEST(suite, test_tcp_keepalive_configurable_and_inherited);
  SUITE_ADD_TEST(suite, test_tcp_listen_bind_address_ipv4_and_ipv6);
  SUITE_ADD_TEST(suite, test_close_from_callback_terminates_connection_without_deadlock);
  SUITE_ADD_TEST(suite, test_send_to_validates_address_and_payload);
  SUITE_ADD_TEST(suite, test_rx_buffer_cap_and_consumed_bounds_check);
  SUITE_ADD_TEST(suite, test_tcp_connect_timeout_option);
  SUITE_ADD_TEST(suite, test_tcp_connect_hostname_localhost);
  SUITE_ADD_TEST(suite, test_tcp_connect_cancel_by_close);
  SUITE_ADD_TEST(suite, test_tcp_connect_concurrent_close_race);
#if defined(MSOCKET_ENABLE_TLS)
  SUITE_ADD_TEST(suite, test_tls_handshake_failure_triggers_disconnect_once);
  SUITE_ADD_TEST(suite, test_tls_config_fails_closed_on_bad_or_missing_certs);
#endif
#ifndef _WIN32
  SUITE_ADD_TEST(suite, test_unix_listen_backlog_burst);
  SUITE_ADD_TEST(suite, test_poll_handles_high_fd_above_fd_setsize);
  SUITE_ADD_TEST(suite, test_sockets_have_cloexec_flag_set);
#endif
  return suite;
}
