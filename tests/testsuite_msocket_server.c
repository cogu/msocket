/*****************************************************************************
 * \file      testsuite_msocket_server.c
 * \author    Conny Gustafsson
 * \date      2026-09-10
 * \brief     Unit tests for msocket_server accept loop and cleanup queue
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

#include "msocket_internal.h"
#include "msocket_server.h"
#include "test_common.h"
#include <errno.h>
#include <string.h>

#define SERVER_TEST_PORT 19878u

static msocket_sem_t *m_sem_accepted = NULL;
static msocket_sem_t *m_sem_cleaned_up = NULL;
static msocket_sem_t *m_sem_disconnected = NULL;
static int m_cleanup_count = 0;
static msocket_t *m_accepted_socket = NULL;

typedef struct custom_conn_tag
{
  msocket_t *sock;
  msocket_server_t *srv;
  int custom_id;
} custom_conn_t;

static void on_custom_destructor(void *arg)
{
  msocket_t *sock = (msocket_t *)arg;
  if (sock != NULL)
  {
    msocket_delete(sock);
    m_cleanup_count++;
    msocket_sem_post(m_sem_cleaned_up);
  }
}

static void on_server_accept_cleanup(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  (void)srv;
  msocket_t *child = (msocket_t *)socket;
  if (child != NULL)
  {
    msocket_sem_post(m_sem_accepted);
      /* Queue for asynchronous destruction */
    msocket_server_cleanup_connection(srv, child);
  }
}

static void test_msocket_server_cleanup(CuTest *tc)
{
  m_sem_accepted = msocket_sem_new(0u);
  m_sem_cleaned_up = msocket_sem_new(0u);
  m_cleanup_count = 0;

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, on_custom_destructor);
  CuAssertPtrNotNull(tc, srv);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_cleanup;
  msocket_server_set_handler(srv, &handler, NULL);

  msocket_server_start(srv, NULL, 0u, SERVER_TEST_PORT);

   /* Connect client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_connect(cli, "127.0.0.1", SERVER_TEST_PORT);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);

   /* Wait for server accept */
  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Wait for asynchronous cleanup queue to run destructor */
  attempts = 0;
  while (msocket_sem_test(m_sem_cleaned_up) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertIntEquals(tc, 1, m_cleanup_count);

  msocket_close(cli);
  msocket_delete(cli);
  msocket_server_delete(srv);

  msocket_sem_delete(m_sem_accepted);
  msocket_sem_delete(m_sem_cleaned_up);
}

static void on_server_accept_auto(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  msocket_t *child = (msocket_t *)socket;
  if (child != NULL)
  {
    msocket_set_server(child, srv);
    msocket_handler_t child_handler;
    memset(&child_handler, 0, sizeof(child_handler));
    msocket_set_handler(child, &child_handler, NULL);
    msocket_start_io(child);
    msocket_sem_post(m_sem_accepted);
  }
}

static void test_msocket_server_auto_reap(CuTest *tc)
{
  m_sem_accepted = msocket_sem_new(0u);
  m_sem_cleaned_up = msocket_sem_new(0u);
  m_cleanup_count = 0;

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, on_custom_destructor);
  CuAssertPtrNotNull(tc, srv);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_auto;
  msocket_server_set_handler(srv, &handler, NULL);

  msocket_server_start(srv, NULL, 0u, SERVER_TEST_PORT + 1u);

   /* Connect client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_connect(cli, "127.0.0.1", SERVER_TEST_PORT + 1u);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  msocket_start_io(cli);

   /* Wait for server accept */
  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Disconnect client */
  msocket_close(cli);
  msocket_delete(cli);

   /* Wait for automatic cleanup queue to run destructor */
  attempts = 0;
  while (msocket_sem_test(m_sem_cleaned_up) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertIntEquals(tc, 1, m_cleanup_count);

  msocket_server_delete(srv);

  msocket_sem_delete(m_sem_accepted);
  msocket_sem_delete(m_sem_cleaned_up);
}

static void on_child_disconnected_default(void *arg, void *socket)
{
  (void)arg;
  (void)socket;
  msocket_sem_post(m_sem_disconnected);
}

static void on_server_accept_default(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  (void)srv;
  msocket_t *child = (msocket_t *)socket;
  if (child != NULL)
  {
    msocket_handler_t child_handler;
    memset(&child_handler, 0, sizeof(child_handler));
    child_handler.stream_disconnected = on_child_disconnected_default;
    msocket_set_handler(child, &child_handler, NULL);
    msocket_start_io(child);
    msocket_sem_post(m_sem_accepted);
  }
}

static void test_msocket_server_default_auto_reap(CuTest *tc)
{
  m_sem_accepted = msocket_sem_new(0u);
  m_sem_disconnected = msocket_sem_new(0u);

   /* Server with default destructor (msocket_vdelete) automatically attaches accepted sockets */
  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_default;
  msocket_server_set_handler(srv, &handler, NULL);

  msocket_server_start(srv, NULL, 0u, SERVER_TEST_PORT + 2u);

   /* Connect client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_connect(cli, "127.0.0.1", SERVER_TEST_PORT + 2u);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  msocket_start_io(cli);

   /* Wait for server accept */
  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Disconnect client - auto-reap should handle child socket without error */
  msocket_close(cli);
  msocket_delete(cli);

   /* Wait for child socket to detect disconnection */
  attempts = 0;
  while (msocket_sem_test(m_sem_disconnected) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Give server cleanup queue a moment to process the reaped socket */
  msocket_sleep_ms(20u);

  msocket_server_delete(srv);
  msocket_sem_delete(m_sem_accepted);
  msocket_sem_delete(m_sem_disconnected);
}

static void on_custom_conn_delete(void *arg)
{
  custom_conn_t *conn = (custom_conn_t *)arg;
  if (conn != NULL)
  {
    if (conn->sock != NULL)
    {
      msocket_delete(conn->sock);
      conn->sock = NULL;
    }
    free(conn);
    m_cleanup_count++;
    msocket_sem_post(m_sem_cleaned_up);
  }
}

static void on_wrapper_client_disconnected(void *arg, void *socket)
{
  (void)socket;
  custom_conn_t *conn = (custom_conn_t *)arg;
  if (conn != NULL && conn->srv != NULL)
  {
    msocket_server_cleanup_connection(conn->srv, conn);
  }
}

static void on_server_accept_custom_wrapper(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  msocket_t *child = (msocket_t *)socket;
  if (child != NULL)
  {
    custom_conn_t *conn = (custom_conn_t *)malloc(sizeof(custom_conn_t));
    if (conn != NULL)
    {
      conn->sock = child;
      conn->srv = srv;
      conn->custom_id = 42;
      msocket_handler_t child_handler;
      memset(&child_handler, 0, sizeof(child_handler));
      child_handler.stream_disconnected = on_wrapper_client_disconnected;
      msocket_set_handler(child, &child_handler, (void *)conn);
      msocket_start_io(child);
      msocket_sem_post(m_sem_accepted);
    }
  }
}

static void test_msocket_server_custom_wrapper(CuTest *tc)
{
  m_sem_accepted = msocket_sem_new(0u);
  m_sem_cleaned_up = msocket_sem_new(0u);
  m_cleanup_count = 0;

   /* Server with custom wrapper destructor (e.g. c-apx json_server_connection_vdelete pattern) */
  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, on_custom_conn_delete);
  CuAssertPtrNotNull(tc, srv);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_custom_wrapper;
  msocket_server_set_handler(srv, &handler, NULL);

  msocket_server_start(srv, NULL, 0u, SERVER_TEST_PORT + 3u);

   /* Connect client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_connect(cli, "127.0.0.1", SERVER_TEST_PORT + 3u);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  msocket_start_io(cli);

   /* Wait for server accept */
  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Disconnect client - wrapper disconnect callback invokes msocket_server_cleanup_connection */
  msocket_close(cli);
  msocket_delete(cli);

   /* Wait for custom destructor to execute */
  attempts = 0;
  while (msocket_sem_test(m_sem_cleaned_up) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertIntEquals(tc, 1, m_cleanup_count);

  msocket_server_delete(srv);
  msocket_sem_delete(m_sem_accepted);
  msocket_sem_delete(m_sem_cleaned_up);
}

static void on_child_disconnected_cleanup(void *arg, void *socket)
{
  msocket_server_t *srv = (msocket_server_t *)arg;
  msocket_t *child = (msocket_t *)socket;
  if (srv != NULL && child != NULL)
  {
    msocket_server_cleanup_connection(srv, child);
    msocket_sem_post(m_sem_disconnected);
  }
}

static void on_server_accept_manual_default(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  msocket_t *child = (msocket_t *)socket;
  if (child != NULL)
  {
    msocket_handler_t child_handler;
    memset(&child_handler, 0, sizeof(child_handler));
    child_handler.stream_disconnected = on_child_disconnected_cleanup;
    msocket_set_handler(child, &child_handler, (void *)srv);
    msocket_start_io(child);
    msocket_sem_post(m_sem_accepted);
  }
}

static void test_msocket_server_manual_cleanup_default(CuTest *tc)
{
  m_sem_accepted = msocket_sem_new(0u);
  m_sem_disconnected = msocket_sem_new(0u);

   /* Server with default destructor */
  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_manual_default;
  msocket_server_set_handler(srv, &handler, NULL);

  msocket_server_start(srv, NULL, 0u, SERVER_TEST_PORT + 4u);

   /* Connect client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_connect(cli, "127.0.0.1", SERVER_TEST_PORT + 4u);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  msocket_start_io(cli);

   /* Wait for server accept */
  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Disconnect client - on_child_disconnected_cleanup calls msocket_server_cleanup_connection.
   * It unsets child->server, so when io_task finishes it will not double reap. */
  msocket_close(cli);
  msocket_delete(cli);

   /* Wait for disconnect callback to execute and enqueue cleanup */
  attempts = 0;
  while (msocket_sem_test(m_sem_disconnected) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Give cleanup thread a brief moment to finish destruction */
  msocket_sleep_ms(20u);

  msocket_server_delete(srv);
  msocket_sem_delete(m_sem_accepted);
  msocket_sem_delete(m_sem_disconnected);
}

static void on_disabled_client_disconnected(void *arg, void *socket)
{
  (void)arg;
  (void)socket;
  msocket_sem_post(m_sem_disconnected);
}

static void on_server_accept_disabled(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  (void)srv;
  msocket_t *child = (msocket_t *)socket;
  if (child != NULL)
  {
    m_accepted_socket = child;
    msocket_handler_t child_handler;
    memset(&child_handler, 0, sizeof(child_handler));
    child_handler.stream_disconnected = on_disabled_client_disconnected;
    msocket_set_handler(child, &child_handler, NULL);
    msocket_start_io(child);
    msocket_sem_post(m_sem_accepted);
  }
}

static void test_msocket_server_disable_cleanup(CuTest *tc)
{
  m_sem_accepted = msocket_sem_new(0u);
  m_sem_disconnected = msocket_sem_new(0u);
  m_accepted_socket = NULL;

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);

   /* Disable automatic cleanup (as in apx_socket_extension) */
  msocket_server_disable_cleanup(srv);
  CuAssertFnPtrEquals(tc, NULL, srv->destructor);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_disabled;
  msocket_server_set_handler(srv, &handler, NULL);

  msocket_server_start(srv, NULL, 0u, SERVER_TEST_PORT + 5u);

   /* Connect client */
  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_connect(cli, "127.0.0.1", SERVER_TEST_PORT + 5u);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  msocket_start_io(cli);

   /* Wait for server accept */
  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertPtrNotNull(tc, m_accepted_socket);

   /* Disconnect client */
  msocket_close(cli);
  msocket_delete(cli);

   /* Wait for disconnect event on accepted socket before manual deletion */
  attempts = 0;
  while (msocket_sem_test(m_sem_disconnected) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

   /* Application manually manages child socket lifecycle */
  msocket_delete(m_accepted_socket);

  msocket_server_delete(srv);
  msocket_sem_delete(m_sem_accepted);
  msocket_sem_delete(m_sem_disconnected);
}

#ifndef _WIN32
# include <sys/socket.h>
# include <sys/un.h>
# include <unistd.h>

static void on_server_accept_unix_fd(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  (void)srv;
  m_accepted_socket = (msocket_t *)socket;
  msocket_sem_post(m_sem_accepted);
}

static void test_msocket_server_unix_start_fd(CuTest *tc)
{
  m_sem_accepted = msocket_sem_new(0u);
  m_accepted_socket = NULL;

  const char *test_sock_path = "/tmp/test_msocket_server_fd.sock";
  unlink(test_sock_path);

  int raw_fd = socket(PF_LOCAL, SOCK_STREAM, 0);
  CuAssertTrue(tc, raw_fd >= 0);

  struct sockaddr_un saddr;
  memset(&saddr, 0, sizeof(saddr));
  saddr.sun_family = AF_UNIX;
  strncpy(saddr.sun_path, test_sock_path, sizeof(saddr.sun_path) - 1);

  int rc_bind = bind(raw_fd, (struct sockaddr *)&saddr, sizeof(saddr));
  CuAssertIntEquals(tc, 0, rc_bind);

  int rc_listen = listen(raw_fd, 5);
  CuAssertIntEquals(tc, 0, rc_listen);

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_UNIX, NULL);
  CuAssertPtrNotNull(tc, srv);
  msocket_server_disable_cleanup(srv);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_unix_fd;
  msocket_server_set_handler(srv, &handler, NULL);

  msocket_server_unix_start_fd(srv, raw_fd);

  msocket_t *cli = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_unix_connect(cli, test_sock_path);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  msocket_start_io(cli);

  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertPtrNotNull(tc, m_accepted_socket);

  msocket_close(cli);
  msocket_delete(cli);

  msocket_close(m_accepted_socket);
  msocket_delete(m_accepted_socket);

  msocket_server_delete(srv);
  msocket_sem_delete(m_sem_accepted);
  unlink(test_sock_path);
}

static void test_msocket_unix_peer_credentials(CuTest *tc)
{
  const char *test_sock_path = "/tmp/test_msocket_peer_cred.sock";
  unlink(test_sock_path);

  m_sem_accepted = msocket_sem_new(0u);
  m_accepted_socket = NULL;

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_UNIX, NULL);
  CuAssertPtrNotNull(tc, srv);
  msocket_server_disable_cleanup(srv);

  msocket_handler_t srv_handler;
  memset(&srv_handler, 0, sizeof(srv_handler));
  srv_handler.stream_accept = on_server_accept_unix_fd;
  msocket_server_set_handler(srv, &srv_handler, NULL);

  msocket_server_unix_start(srv, test_sock_path);

  msocket_sleep_ms(50u);

  msocket_t *cli = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, cli);

  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);

  msocket_error_t rc = msocket_unix_connect(cli, test_sock_path);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
  msocket_start_io(cli);

  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);
  CuAssertPtrNotNull(tc, m_accepted_socket);

  msocket_credentials_t creds;
  msocket_error_t cred_rc = msocket_get_peer_credentials(m_accepted_socket, &creds);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, cred_rc);
  CuAssertIntEquals(tc, (int)getpid(), creds.pid);
  CuAssertIntEquals(tc, (int)getuid(), creds.uid);
  CuAssertIntEquals(tc, (int)getgid(), creds.gid);

  msocket_close(cli);
  msocket_delete(cli);

  msocket_close(m_accepted_socket);
  msocket_delete(m_accepted_socket);

  msocket_server_delete(srv);
  msocket_sem_delete(m_sem_accepted);
  unlink(test_sock_path);
}
#endif

static void on_rapid_shutdown_accept(void *arg, msocket_server_t *srv, void *socket)
{
  (void)arg;
  (void)srv;
  if (socket != NULL)
  {
    msocket_close((msocket_t *)socket);
    msocket_delete((msocket_t *)socket);
  }
}

static void test_msocket_server_rapid_accept_shutdown(CuTest *tc)
{
  const uint16_t base_port = 19890u;
  for (int i = 0; i < 20; i++)
  {
    uint16_t port = (uint16_t)(base_port + (uint16_t)i);
    msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
    CuAssertPtrNotNull(tc, srv);
    msocket_server_disable_cleanup(srv);

    msocket_handler_t srv_handler;
    memset(&srv_handler, 0, sizeof(srv_handler));
    srv_handler.stream_accept = on_rapid_shutdown_accept;
    msocket_server_set_handler(srv, &srv_handler, NULL);

    msocket_server_start(srv, NULL, 0u, port);

    msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
    CuAssertPtrNotNull(tc, cli);
    msocket_handler_t cli_handler;
    memset(&cli_handler, 0, sizeof(cli_handler));
    msocket_set_handler(cli, &cli_handler, NULL);

    msocket_error_t rc = msocket_connect(cli, "127.0.0.1", port);
    CuAssertIntEquals(tc, MSOCKET_NO_ERROR, rc);
    msocket_close(cli);
    msocket_delete(cli);

      /* Immediately destroy server while accept_task is racing back to msocket_accept() */
    msocket_server_delete(srv);
  }
}

static MUTEX_T m_accept_fault_lock;
static int m_accept_fault_errors[8];
static int m_accept_fault_index = 0;
static int m_accept_fault_count = 0;
static bool m_accept_fault_persistent = false;
static int m_accept_fault_persistent_err = 0;
static int m_accept_fault_calls = 0;

static os_socket_t accept_fault_hook(os_socket_t fd, struct sockaddr *addr, OS_SOCK_LEN_T *addrlen)
{
  bool inject = false;
  int err_to_set = 0;
  MUTEX_LOCK(m_accept_fault_lock);
  m_accept_fault_calls++;
  if (m_accept_fault_persistent)
  {
    inject = true;
    err_to_set = m_accept_fault_persistent_err;
  }
  else if (m_accept_fault_index < m_accept_fault_count)
  {
    inject = true;
    err_to_set = m_accept_fault_errors[m_accept_fault_index++];
  }
  MUTEX_UNLOCK(m_accept_fault_lock);

  if (inject)
  {
    OS_SOCKET_SET_LAST_ERROR(err_to_set);
    return OS_SOCKET_INVALID;
  }
  return accept(fd, addr, addrlen);
}

static void test_msocket_accept_preserves_errno_on_failure(CuTest *tc)
{
  const uint16_t port = 19920u;
  MUTEX_INIT(m_accept_fault_lock);
  MUTEX_LOCK(m_accept_fault_lock);
  m_accept_fault_persistent = false;
  m_accept_fault_index = 0;
  m_accept_fault_count = 1;
  m_accept_fault_calls = 0;
#ifdef _WIN32
  int const expected_err = WSAEACCES;
#else
  int const expected_err = EACCES;
#endif
  m_accept_fault_errors[0] = expected_err;
  MUTEX_UNLOCK(m_accept_fault_lock);

  msocket_t *srv = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_listen(srv, MSOCKET_MODE_STREAM, port, "127.0.0.1"));

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  msocket_test_set_accept_hook(accept_fault_hook);
  msocket_t *child = msocket_accept(srv, NULL);
  int const observed_err = OS_SOCKET_GET_LAST_ERROR();
  msocket_test_set_accept_hook(NULL);

  CuAssertPtrEquals(tc, NULL, child);
  CuAssertIntEquals(tc, expected_err, observed_err);

  /* Subsequent real accept must still succeed. */
  msocket_t *real_child = msocket_accept(srv, NULL);
  CuAssertPtrNotNull(tc, real_child);

  msocket_close(real_child);
  msocket_delete(real_child);
  msocket_close(cli);
  msocket_delete(cli);
  msocket_close(srv);
  msocket_delete(srv);
  MUTEX_DESTROY(m_accept_fault_lock);
}

static void test_msocket_server_accept_recoverable_errors_survive(CuTest *tc)
{
  const uint16_t port = 19921u;
  MUTEX_INIT(m_accept_fault_lock);
  m_sem_accepted = msocket_sem_new(0u);
  m_sem_disconnected = msocket_sem_new(0u);

  MUTEX_LOCK(m_accept_fault_lock);
  m_accept_fault_persistent = false;
  m_accept_fault_index = 0;
  m_accept_fault_calls = 0;
#ifdef _WIN32
  m_accept_fault_errors[0] = WSAEINTR;
  m_accept_fault_errors[1] = WSAECONNRESET;
  m_accept_fault_errors[2] = WSAEACCES;
  m_accept_fault_errors[3] = WSAEMFILE;
  m_accept_fault_count = 4;
#else
  m_accept_fault_errors[0] = EINTR;
  m_accept_fault_errors[1] = ECONNABORTED;
  m_accept_fault_errors[2] = EPERM;
  m_accept_fault_errors[3] = EACCES;
  m_accept_fault_errors[4] = EMFILE;
  m_accept_fault_count = 5;
#endif
  MUTEX_UNLOCK(m_accept_fault_lock);

  msocket_test_set_accept_hook(accept_fault_hook);

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);
  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_default;
  msocket_server_set_handler(srv, &handler, NULL);
  msocket_server_start(srv, NULL, 0u, port);

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  /* Backoff for 3 recoverable errors (50+100+200=350ms) then real accept succeeds. */
  int attempts = 0;
  while (msocket_sem_test(m_sem_accepted) <= 0 && attempts++ < 100)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 100);

  MUTEX_LOCK(m_accept_fault_lock);
  int const injected = m_accept_fault_index;
  int const expected = m_accept_fault_count;
  MUTEX_UNLOCK(m_accept_fault_lock);
  CuAssertIntEquals(tc, expected, injected);

  msocket_close(cli);
  msocket_delete(cli);

  attempts = 0;
  while (msocket_sem_test(m_sem_disconnected) <= 0 && attempts++ < 50)
  {
    msocket_sleep_ms(20u);
  }
  CuAssertTrue(tc, attempts < 50);

  uint64_t const stop_start = msocket_monotonic_time_ms();
  msocket_server_delete(srv);
  uint64_t const stop_elapsed = msocket_monotonic_time_ms() - stop_start;
  msocket_test_set_accept_hook(NULL);
  CuAssertTrue(tc, stop_elapsed < 300u);

  msocket_sem_delete(m_sem_accepted);
  msocket_sem_delete(m_sem_disconnected);
  MUTEX_DESTROY(m_accept_fault_lock);
}

static void test_msocket_server_accept_persistent_eperm_backs_off_and_shuts_down_promptly(CuTest *tc)
{
  const uint16_t port = 19922u;
  MUTEX_INIT(m_accept_fault_lock);
  MUTEX_LOCK(m_accept_fault_lock);
  m_accept_fault_persistent = true;
#ifdef _WIN32
  m_accept_fault_persistent_err = WSAEACCES;
#else
  m_accept_fault_persistent_err = EPERM;
#endif
  m_accept_fault_calls = 0;
  MUTEX_UNLOCK(m_accept_fault_lock);

  msocket_test_set_accept_hook(accept_fault_hook);

  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);
  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_default;
  msocket_server_set_handler(srv, &handler, NULL);
  msocket_server_start(srv, NULL, 0u, port);

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  /* Wait 300ms under continuous EPERM: backoff must avoid spinning (at most a handful of retries). */
  msocket_sleep_ms(300u);
  MUTEX_LOCK(m_accept_fault_lock);
  int const calls = m_accept_fault_calls;
  MUTEX_UNLOCK(m_accept_fault_lock);
  CuAssertTrue(tc, calls >= 1);
  CuAssertTrue(tc, calls <= 8);

  /* Shutdown must terminate promptly even while backing off. */
  uint64_t const stop_start = msocket_monotonic_time_ms();
  msocket_server_delete(srv);
  uint64_t const stop_elapsed = msocket_monotonic_time_ms() - stop_start;
  msocket_test_set_accept_hook(NULL);
  CuAssertTrue(tc, stop_elapsed < 300u);

  msocket_close(cli);
  msocket_delete(cli);
  MUTEX_DESTROY(m_accept_fault_lock);
}

typedef struct server_opt_capture_tag
{
  msocket_sem_t *sem;
  bool accepted_nodelay;
  int sock_nodelay;
  int sock_keepalive;
  int sock_keepidle;
  int sock_keepintvl;
  int sock_keepcnt;
} server_opt_capture_t;

static bool wait_sem(msocket_sem_t *sem, uint32_t timeout_ms)
{
  uint64_t const start = msocket_monotonic_time_ms();
  while ((msocket_monotonic_time_ms() - start) < (uint64_t)timeout_ms)
  {
    if (msocket_sem_test(sem) > 0)
    {
      return true;
    }
    msocket_sleep_ms(10u);
  }
  return msocket_sem_test(sem) > 0;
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

static void on_server_accept_capture_opts(void *arg, msocket_server_t *srv, void *socket)
{
  (void)srv;
  server_opt_capture_t *cap = (server_opt_capture_t *)arg;
  msocket_t *child = (msocket_t *)socket;
  if ((cap != NULL) && (child != NULL))
  {
    cap->accepted_nodelay = msocket_get_tcp_nodelay(child);
    (void)get_sockopt_int(child->os->tcp_sockfd, IPPROTO_TCP, TCP_NODELAY, &cap->sock_nodelay);
    (void)get_sockopt_int(child->os->tcp_sockfd, SOL_SOCKET, SO_KEEPALIVE, &cap->sock_keepalive);
#if defined(TCP_KEEPIDLE)
    (void)get_sockopt_int(child->os->tcp_sockfd, IPPROTO_TCP, TCP_KEEPIDLE, &cap->sock_keepidle);
#endif
#if defined(TCP_KEEPINTVL)
    (void)get_sockopt_int(child->os->tcp_sockfd, IPPROTO_TCP, TCP_KEEPINTVL, &cap->sock_keepintvl);
#endif
#if defined(TCP_KEEPCNT)
    (void)get_sockopt_int(child->os->tcp_sockfd, IPPROTO_TCP, TCP_KEEPCNT, &cap->sock_keepcnt);
#endif
    msocket_handler_t child_handler;
    memset(&child_handler, 0, sizeof(child_handler));
    msocket_set_handler(child, &child_handler, NULL);
    msocket_start_io(child);
    msocket_sem_post(cap->sem);
  }
}

static void test_msocket_server_tcp_bind_address_and_options(CuTest *tc)
{
  uint16_t const port = 19935u;
  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);

  CuAssertTrue(tc, msocket_server_get_tcp_nodelay(srv));
  CuAssertPtrEquals(tc, NULL, (void *)msocket_server_get_tcp_address(srv));

  msocket_tcp_keepalive_t ka;
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_server_get_tcp_keepalive(srv, &ka));
  CuAssertTrue(tc, !ka.enable);

  /* Invalid bind address is rejected without mutating stored address */
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_server_set_tcp_address(srv, "999.999.999.999"));
  CuAssertPtrEquals(tc, NULL, (void *)msocket_server_get_tcp_address(srv));
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_server_start_tcp(srv, "invalid-addr", port));

  ka.enable = true;
  ka.idle_s = 20u;
  ka.interval_s = 5u;
  ka.count = 4u;
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_server_set_tcp_nodelay(srv, false));
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_server_set_tcp_keepalive(srv, &ka));
  CuAssertTrue(tc, !msocket_server_get_tcp_nodelay(srv));

  server_opt_capture_t cap;
  memset(&cap, 0, sizeof(cap));
  cap.sock_nodelay = -1;
  cap.sem = msocket_sem_new(0u);
  CuAssertPtrNotNull(tc, cap.sem);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_capture_opts;
  msocket_server_set_handler(srv, &handler, &cap);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_server_start_tcp(srv, "127.0.0.1", port));
  CuAssertStrEquals(tc, "127.0.0.1", msocket_server_get_tcp_address(srv));

  /* Verify listening socket is bound specifically to 127.0.0.1 */
  struct sockaddr_in bound;
  OS_SOCK_LEN_T bound_len = (OS_SOCK_LEN_T)sizeof(bound);
  memset(&bound, 0, sizeof(bound));
  CuAssertIntEquals(tc, 0, getsockname(srv->accept_socket->os->tcp_sockfd, (struct sockaddr *)&bound, &bound_len));
  char addr_str[MSOCKET_ADDRSTRLEN];
  CuAssertPtrNotNull(tc, inet_ntop(AF_INET, &bound.sin_addr, addr_str, sizeof(addr_str)));
  CuAssertStrEquals(tc, "127.0.0.1", addr_str);
  CuAssertIntEquals(tc, (int)port, (int)ntohs(bound.sin_port));

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));

  CuAssertTrue(tc, wait_sem(cap.sem, 2000u));
  CuAssertTrue(tc, !cap.accepted_nodelay);
  CuAssertIntEquals(tc, 0, cap.sock_nodelay);
  CuAssertTrue(tc, cap.sock_keepalive != 0);
#if defined(TCP_KEEPIDLE)
  CuAssertIntEquals(tc, 20, cap.sock_keepidle);
#endif
#if defined(TCP_KEEPINTVL)
  CuAssertIntEquals(tc, 5, cap.sock_keepintvl);
#endif
#if defined(TCP_KEEPCNT)
  CuAssertIntEquals(tc, 4, cap.sock_keepcnt);
#endif

  msocket_close(cli);
  msocket_delete(cli);
  msocket_sleep_ms(100u);
  msocket_server_delete(srv);
  msocket_sem_delete(cap.sem);
}

static void test_msocket_server_start_uses_addr_for_tcp_when_udp_disabled(CuTest *tc)
{
  uint16_t const port = 19936u;
  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);

  server_opt_capture_t cap;
  memset(&cap, 0, sizeof(cap));
  cap.sem = msocket_sem_new(0u);
  CuAssertPtrNotNull(tc, cap.sem);

  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  handler.stream_accept = on_server_accept_capture_opts;
  msocket_server_set_handler(srv, &handler, &cap);
  msocket_server_start(srv, "127.0.0.1", 0u, port);
  CuAssertPtrNotNull(tc, srv->accept_socket);
  CuAssertStrEquals(tc, "127.0.0.1", msocket_server_get_tcp_address(srv));

  struct sockaddr_in bound;
  OS_SOCK_LEN_T bound_len = (OS_SOCK_LEN_T)sizeof(bound);
  memset(&bound, 0, sizeof(bound));
  CuAssertIntEquals(tc, 0, getsockname(srv->accept_socket->os->tcp_sockfd, (struct sockaddr *)&bound, &bound_len));
  char addr_str[MSOCKET_ADDRSTRLEN];
  CuAssertPtrNotNull(tc, inet_ntop(AF_INET, &bound.sin_addr, addr_str, sizeof(addr_str)));
  CuAssertStrEquals(tc, "127.0.0.1", addr_str);

  msocket_t *cli = msocket_new(MSOCKET_ADDR_INET);
  CuAssertPtrNotNull(tc, cli);
  msocket_handler_t cli_handler;
  memset(&cli_handler, 0, sizeof(cli_handler));
  msocket_set_handler(cli, &cli_handler, NULL);
  CuAssertIntEquals(tc, MSOCKET_NO_ERROR, msocket_connect(cli, "127.0.0.1", port));
  CuAssertTrue(tc, wait_sem(cap.sem, 2000u));

  msocket_close(cli);
  msocket_delete(cli);
  msocket_sleep_ms(100u);
  msocket_server_delete(srv);
  msocket_sem_delete(cap.sem);
}

static void test_msocket_server_max_rx_buffer_size_setting(CuTest *tc)
{
  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_INET, NULL);
  CuAssertPtrNotNull(tc, srv);
  CuAssertIntEquals(tc, 0, (int)msocket_server_get_max_rx_buffer_size(srv));
  msocket_server_set_max_rx_buffer_size(srv, 4096u);
  CuAssertIntEquals(tc, 4096, (int)msocket_server_get_max_rx_buffer_size(srv));
  msocket_server_delete(srv);
}

#ifndef _WIN32
static void test_unix_path_length_validation_and_safe_unlink(CuTest *tc)
{
  char oversized[128];
  memset(oversized, 'a', sizeof(oversized) - 1u);
  oversized[0] = '/';
  oversized[sizeof(oversized) - 1u] = '\0';

  msocket_t *sock = msocket_new(MSOCKET_ADDR_UNIX);
  CuAssertPtrNotNull(tc, sock);
  msocket_handler_t handler;
  memset(&handler, 0, sizeof(handler));
  msocket_set_handler(sock, &handler, NULL);

  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_unix_listen(sock, oversized));
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_unix_connect(sock, oversized));

  /* Empty abstract name ("\0\0") must be rejected */
  char empty_abstract[2] = {'\0', '\0'};
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_unix_listen(sock, empty_abstract));
  CuAssertIntEquals(tc, MSOCKET_INVALID_ARGUMENT_ERROR, msocket_unix_connect(sock, empty_abstract));
  msocket_delete(sock);

  /* Failed UNIX bind must leave unix_path_bound == false so destroy does not unlink */
  msocket_server_t *srv = msocket_server_new(MSOCKET_ADDR_UNIX, NULL);
  CuAssertPtrNotNull(tc, srv);
  msocket_server_unix_start(srv, "/nonexistent_dir_msocket_test/socket.sock");
  CuAssertPtrEquals(tc, NULL, srv->accept_socket);
  CuAssertTrue(tc, !srv->unix_path_bound);
  msocket_server_delete(srv);
}
#endif

CuSuite *testsuite_msocket_server(void)
{
  CuSuite *suite = CuSuiteNew();
  SUITE_ADD_TEST(suite, test_msocket_server_cleanup);
  SUITE_ADD_TEST(suite, test_msocket_server_auto_reap);
  SUITE_ADD_TEST(suite, test_msocket_server_default_auto_reap);
  SUITE_ADD_TEST(suite, test_msocket_server_custom_wrapper);
  SUITE_ADD_TEST(suite, test_msocket_server_manual_cleanup_default);
  SUITE_ADD_TEST(suite, test_msocket_server_disable_cleanup);
  SUITE_ADD_TEST(suite, test_msocket_server_rapid_accept_shutdown);
  SUITE_ADD_TEST(suite, test_msocket_accept_preserves_errno_on_failure);
  SUITE_ADD_TEST(suite, test_msocket_server_accept_recoverable_errors_survive);
  SUITE_ADD_TEST(suite, test_msocket_server_accept_persistent_eperm_backs_off_and_shuts_down_promptly);
  SUITE_ADD_TEST(suite, test_msocket_server_tcp_bind_address_and_options);
  SUITE_ADD_TEST(suite, test_msocket_server_start_uses_addr_for_tcp_when_udp_disabled);
  SUITE_ADD_TEST(suite, test_msocket_server_max_rx_buffer_size_setting);
#ifndef _WIN32
  SUITE_ADD_TEST(suite, test_msocket_server_unix_start_fd);
  SUITE_ADD_TEST(suite, test_msocket_unix_peer_credentials);
  SUITE_ADD_TEST(suite, test_unix_path_length_validation_and_safe_unlink);
#endif
  return suite;
}
