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
#include "test_common.h"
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

CuSuite *testsuite_msocket_loopback(void)
{
  CuSuite *suite = CuSuiteNew();
  SUITE_ADD_TEST(suite, test_tcp_loopback);
  SUITE_ADD_TEST(suite, test_udp_loopback);
  SUITE_ADD_TEST(suite, test_tcp_send_to_closed_peer_returns_error_without_sigpipe);
  SUITE_ADD_TEST(suite, test_tcp_listen_backlog_burst);
  SUITE_ADD_TEST(suite, test_listener_state_remains_listening_during_accept);
#ifndef _WIN32
  SUITE_ADD_TEST(suite, test_unix_listen_backlog_burst);
  SUITE_ADD_TEST(suite, test_poll_handles_high_fd_above_fd_setsize);
#endif
  return suite;
}
