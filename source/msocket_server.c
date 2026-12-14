/*****************************************************************************
 * \file      msocket_server.c
 * \author    Conny Gustafsson
 * \date      2014-12-18
 * \brief     msocket server connection and cleanup manager
 *
 * Copyright (c) 2014-2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "msocket_server.h"
#include "msocket_internal.h"
#include "msocket_tls.h"
#include "msocket_tls_internal.h"
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ACCEPT_BACKOFF_MIN_MS 50u
#define ACCEPT_BACKOFF_MAX_MS 500u
#define ACCEPT_BACKOFF_STEP_MS 50u


//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////
static bool is_tcp_server_family(uint8_t address_family);
static void accept_task(void *arg);
static void cleanup_task(void *arg);
static msocket_error_t msocket_server_start_threads(msocket_server_t *self);

//////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTIONS
//////////////////////////////////////////////////////////////////////////////

void msocket_server_create(msocket_server_t *self, uint8_t address_family, void (*destructor)(void *))
{
  if (self != NULL)
  {
    self->tcp_port = 0u;
    self->udp_port = 0u;
    self->tcp_addr = NULL;
    self->udp_addr = NULL;
    self->socket_path = NULL;
    self->unix_path_bound = false;
    self->unix_fd = -1;
    self->vsock_cid = 0u;
    self->vsock_port = 0u;
    self->accept_socket = NULL;
    self->cleanup_stop = 0u;
    memset(&self->handler_table, 0, sizeof(self->handler_table));
    self->handler_arg = NULL;
    self->address_family = address_family;
    self->tcp_nodelay = true;
    memset(&self->tcp_keepalive, 0, sizeof(self->tcp_keepalive));
    self->max_rx_buffer_size = 0u;
    self->destructor = (destructor != NULL) ? destructor : msocket_vdelete;
    self->tls_server = NULL;

    adt_ary_create(&self->cleanup_items, NULL);

    self->os = (msocket_server_os_t *)malloc(sizeof(msocket_server_os_t));
    if (self->os != NULL)
    {
      self->os->accept_thread = NULL;
      self->os->cleanup_thread = NULL;
      MUTEX_INIT(self->os->mutex);
      COND_INIT(self->os->cond);
    }
  }
}

void msocket_server_stop_accepting(msocket_server_t *self)
{
  if (self != NULL && self->os != NULL)
  {
    MUTEX_LOCK(self->os->mutex);
    msocket_t *accept_socket = self->accept_socket;
    if (accept_socket != NULL)
    {
      msocket_close(accept_socket);
    }
    MUTEX_UNLOCK(self->os->mutex);

    if (self->os->accept_thread != NULL)
    {
      msocket_thread_join(self->os->accept_thread);
      msocket_thread_delete(self->os->accept_thread);
      self->os->accept_thread = NULL;
    }
  }
}

void msocket_server_destroy(msocket_server_t *self)
{
  if (self != NULL && self->os != NULL)
  {
    msocket_server_stop_accepting(self);
    MUTEX_LOCK(self->os->mutex);
    self->cleanup_stop = 1u;
    COND_BROADCAST(self->os->cond);
    MUTEX_UNLOCK(self->os->mutex);

    if (self->os->cleanup_thread != NULL)
    {
      msocket_thread_join(self->os->cleanup_thread);
      msocket_thread_delete(self->os->cleanup_thread);
      self->os->cleanup_thread = NULL;
    }

    adt_ary_destroy(&self->cleanup_items);
    COND_DESTROY(self->os->cond);
    MUTEX_DESTROY(self->os->mutex);

    if (self->tcp_addr != NULL)
    {
      free(self->tcp_addr);
      self->tcp_addr = NULL;
    }
    if (self->udp_addr != NULL)
    {
      free(self->udp_addr);
      self->udp_addr = NULL;
    }
    if (self->socket_path != NULL)
    {
#ifndef _WIN32
      if (self->unix_path_bound && (*self->socket_path != '\0'))
      {
        unlink(self->socket_path);
      }
#endif
      free(self->socket_path);
      self->socket_path = NULL;
      self->unix_path_bound = false;
    }
    self->unix_fd = -1;

#if defined(MSOCKET_ENABLE_TLS)
    if (self->tls_server != NULL)
    {
      msocket_tls_server_delete(self->tls_server);
      self->tls_server = NULL;
    }
#endif
    free(self->os);
    self->os = NULL;
  }
}

msocket_server_t *msocket_server_new(uint8_t address_family, void (*destructor)(void *))
{
  msocket_server_t *self = (msocket_server_t *)malloc(sizeof(msocket_server_t));
  if (self != NULL)
  {
    msocket_server_create(self, address_family, destructor);
  }
  return self;
}

void msocket_server_delete(msocket_server_t *self)
{
  if (self != NULL)
  {
    msocket_server_destroy(self);
    free(self);
  }
}

void msocket_server_set_handler(msocket_server_t *self, const msocket_handler_t *handler, void *handler_arg)
{
  if ((self != NULL) && (self->os != NULL))
  {
    MUTEX_LOCK(self->os->mutex);
    if (handler != NULL)
    {
      memcpy(&self->handler_table, handler, sizeof(msocket_handler_t));
      self->handler_arg = handler_arg;
    }
    else
    {
      memset(&self->handler_table, 0, sizeof(msocket_handler_t));
      self->handler_arg = NULL;
    }
    MUTEX_UNLOCK(self->os->mutex);
  }
}

msocket_error_t msocket_server_set_tcp_address(msocket_server_t *self, const char *addr)
{
  if ((self == NULL) || !is_tcp_server_family(self->address_family))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if ((addr == NULL) || (addr[0] == '\0'))
  {
    if (self->tcp_addr != NULL)
    {
      free(self->tcp_addr);
      self->tcp_addr = NULL;
    }
    return MSOCKET_NO_ERROR;
  }
  if (self->address_family == MSOCKET_ADDR_INET6)
  {
    struct in6_addr tmp6;
    if (inet_pton(AF_INET6, addr, &tmp6) != 1)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
  }
  else
  {
    struct in_addr tmp4;
    if (inet_pton(AF_INET, addr, &tmp4) != 1)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
  }
  size_t len = strlen(addr) + 1u;
  char *copy = (char *)malloc(len);
  if (copy == NULL)
  {
    return MSOCKET_MEM_ERROR;
  }
  memcpy(copy, addr, len);
  if (self->tcp_addr != NULL)
  {
    free(self->tcp_addr);
  }
  self->tcp_addr = copy;
  return MSOCKET_NO_ERROR;
}

const char *msocket_server_get_tcp_address(const msocket_server_t *self)
{
  if (self == NULL)
  {
    return NULL;
  }
  return self->tcp_addr;
}

msocket_error_t msocket_server_set_tcp_nodelay(msocket_server_t *self, bool enable)
{
  if ((self == NULL) || (self->os == NULL) || !is_tcp_server_family(self->address_family))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  MUTEX_LOCK(self->os->mutex);
  if (self->accept_socket != NULL)
  {
    msocket_error_t rc = msocket_set_tcp_nodelay(self->accept_socket, enable);
    if (rc != MSOCKET_NO_ERROR)
    {
      MUTEX_UNLOCK(self->os->mutex);
      return rc;
    }
  }
  self->tcp_nodelay = enable;
  MUTEX_UNLOCK(self->os->mutex);
  return MSOCKET_NO_ERROR;
}

bool msocket_server_get_tcp_nodelay(const msocket_server_t *self)
{
  if ((self == NULL) || (self->os == NULL))
  {
    return false;
  }
  MUTEX_LOCK(self->os->mutex);
  bool value = self->tcp_nodelay;
  MUTEX_UNLOCK(self->os->mutex);
  return value;
}

msocket_error_t msocket_server_set_tcp_keepalive(msocket_server_t *self, const msocket_tcp_keepalive_t *config)
{
  if ((self == NULL) || (self->os == NULL) || (config == NULL) || !is_tcp_server_family(self->address_family))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (config->enable &&
    ((config->idle_s > (uint32_t)INT_MAX) || (config->interval_s > (uint32_t)INT_MAX) ||
      (config->count > (uint32_t)INT_MAX)))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  MUTEX_LOCK(self->os->mutex);
  if (self->accept_socket != NULL)
  {
    msocket_error_t rc = msocket_set_tcp_keepalive(self->accept_socket, config);
    if (rc != MSOCKET_NO_ERROR)
    {
      MUTEX_UNLOCK(self->os->mutex);
      return rc;
    }
  }
  self->tcp_keepalive = *config;
  MUTEX_UNLOCK(self->os->mutex);
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_server_get_tcp_keepalive(const msocket_server_t *self, msocket_tcp_keepalive_t *config)
{
  if ((self == NULL) || (self->os == NULL) || (config == NULL))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  MUTEX_LOCK(self->os->mutex);
  *config = self->tcp_keepalive;
  MUTEX_UNLOCK(self->os->mutex);
  return MSOCKET_NO_ERROR;
}

void msocket_server_set_max_rx_buffer_size(msocket_server_t *self, uint32_t max_bytes)
{
  if ((self != NULL) && (self->os != NULL))
  {
    MUTEX_LOCK(self->os->mutex);
    self->max_rx_buffer_size = max_bytes;
    if (self->accept_socket != NULL)
    {
      msocket_set_max_rx_buffer_size(self->accept_socket, max_bytes);
    }
    MUTEX_UNLOCK(self->os->mutex);
  }
}

uint32_t msocket_server_get_max_rx_buffer_size(const msocket_server_t *self)
{
  if ((self == NULL) || (self->os == NULL))
  {
    return 0u;
  }
  MUTEX_LOCK(self->os->mutex);
  uint32_t val = self->max_rx_buffer_size;
  MUTEX_UNLOCK(self->os->mutex);
  return val;
}

void msocket_server_start(msocket_server_t *self, const char *udp_addr, uint16_t udp_port, uint16_t tcp_port)
{
  if (self != NULL)
  {
    self->tcp_port = tcp_port;
    self->udp_port = udp_port;
    self->unix_fd = -1;
    if ((udp_port == 0u) && (tcp_port != 0u) && (udp_addr != NULL) && (udp_addr[0] != '\0') && (self->tcp_addr == NULL))
    {
      if (msocket_server_set_tcp_address(self, udp_addr) != MSOCKET_NO_ERROR)
      {
        fprintf(stderr, "[MSOCKET_SERVER] Invalid TCP bind address: %s\n", udp_addr);
        return;
      }
    }
    else if (udp_addr != NULL)
    {
      size_t len = strlen(udp_addr) + 1u;
      char *copy = (char *)malloc(len);
      if (copy != NULL)
      {
        memcpy(copy, udp_addr, len);
        if (self->udp_addr != NULL)
        {
          free(self->udp_addr);
        }
        self->udp_addr = copy;
      }
    }
    (void)msocket_server_start_threads(self);
  }
}

msocket_error_t msocket_server_start_tcp(msocket_server_t *self, const char *tcp_addr, uint16_t tcp_port)
{
  if ((self == NULL) || (tcp_port == 0u) || !is_tcp_server_family(self->address_family))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (tcp_addr != NULL)
  {
    msocket_error_t rc = msocket_server_set_tcp_address(self, tcp_addr);
    if (rc != MSOCKET_NO_ERROR)
    {
      return rc;
    }
  }
  self->tcp_port = tcp_port;
  self->udp_port = 0u;
  self->unix_fd = -1;
  return msocket_server_start_threads(self);
}

void msocket_server_unix_start(msocket_server_t *self, const char *socket_path)
{
  if (self != NULL && socket_path != NULL)
  {
    self->tcp_port = 0u;
    self->udp_port = 0u;
    self->unix_fd = -1;
    self->unix_path_bound = false;
    size_t len = (*socket_path == '\0') ? (strlen(socket_path + 1) + 2u) : (strlen(socket_path) + 1u);
    char *copy = (char *)malloc(len);
    if (copy == NULL)
    {
      return;
    }
    memcpy(copy, socket_path, len);
    if (self->socket_path != NULL)
    {
      free(self->socket_path);
    }
    self->socket_path = copy;
    (void)msocket_server_start_threads(self);
  }
}

void msocket_server_unix_start_fd(msocket_server_t *self, int fd)
{
  if (self != NULL && fd >= 0)
  {
    self->tcp_port = 0u;
    self->udp_port = 0u;
    self->unix_fd = fd;
    (void)msocket_server_start_threads(self);
  }
}

void msocket_server_vsock_start(msocket_server_t *self, uint32_t cid, uint32_t port)
{
  if (self != NULL && port != 0u)
  {
    self->tcp_port = 0u;
    self->udp_port = 0u;
    self->unix_fd = -1;
    self->vsock_cid = cid;
    self->vsock_port = port;
    (void)msocket_server_start_threads(self);
  }
}

msocket_error_t msocket_server_start_tls(
  msocket_server_t *self, uint16_t tcp_port, const struct msocket_tls_config_tag *tls_config)
{
#if defined(MSOCKET_ENABLE_TLS)
  if ((self == NULL) || (tls_config == NULL) || (tcp_port == 0u) || !is_tcp_server_family(self->address_family))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  self->tls_server = msocket_tls_server_new(tls_config);
  if (self->tls_server == NULL)
  {
    return MSOCKET_TLS_ERROR;
  }
  self->tcp_port = tcp_port;
  self->udp_port = 0u;
  self->unix_fd = -1;
  msocket_error_t rc = msocket_server_start_threads(self);
  if (rc != MSOCKET_NO_ERROR)
  {
    msocket_tls_server_delete(self->tls_server);
    self->tls_server = NULL;
    return rc;
  }
  return MSOCKET_NO_ERROR;
#else
  (void)self;
  (void)tcp_port;
  (void)tls_config;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
#endif
}

void msocket_server_disable_cleanup(msocket_server_t *self)
{
  if (self != NULL)
  {
    self->destructor = NULL;
  }
}

void msocket_server_reap_connection(msocket_server_t *self, void *arg)
{
  if (self != NULL && self->os != NULL && arg != NULL)
  {
    MUTEX_LOCK(self->os->mutex);
    if (self->cleanup_stop == 0u)
    {
      adt_ary_push(&self->cleanup_items, arg);
      COND_SIGNAL(self->os->cond);
    }
    MUTEX_UNLOCK(self->os->mutex);
  }
}

void msocket_server_cleanup_connection(msocket_server_t *self, void *arg)
{
  if (self != NULL && arg != NULL && self->destructor == msocket_vdelete)
  {
    msocket_set_server((msocket_t *)arg, NULL);
  }
  msocket_server_reap_connection(self, arg);
}

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTIONS
//////////////////////////////////////////////////////////////////////////////

static bool is_tcp_server_family(uint8_t address_family)
{
  return (address_family == MSOCKET_ADDR_INET) || (address_family == MSOCKET_ADDR_INET6);
}

static msocket_error_t msocket_server_bind(msocket_server_t *self)
{
  self->accept_socket = msocket_new(self->address_family);
  if (self->accept_socket == NULL)
  {
    return MSOCKET_MEM_ERROR;
  }

  msocket_set_max_rx_buffer_size(self->accept_socket, self->max_rx_buffer_size);

  if (is_tcp_server_family(self->address_family))
  {
    (void)msocket_set_tcp_nodelay(self->accept_socket, self->tcp_nodelay);
    if (self->tcp_keepalive.enable)
    {
      (void)msocket_set_tcp_keepalive(self->accept_socket, &self->tcp_keepalive);
    }
  }

  msocket_error_t rc;
  if (self->udp_port != 0u)
  {
    rc = msocket_listen(self->accept_socket, MSOCKET_MODE_DGRAM, self->udp_port, self->udp_addr);
    if (rc != MSOCKET_NO_ERROR)
    {
      fprintf(stderr, "[MSOCKET_SERVER] Failed to bind UDP port %u\n", self->udp_port);
      msocket_delete(self->accept_socket);
      self->accept_socket = NULL;
      return rc;
    }
  }

  if (self->tcp_port != 0u)
  {
    rc = msocket_listen(self->accept_socket, MSOCKET_MODE_STREAM, self->tcp_port, self->tcp_addr);
    if (rc != MSOCKET_NO_ERROR)
    {
      fprintf(stderr, "[MSOCKET_SERVER] Failed to bind TCP port %u\n", self->tcp_port);
      msocket_delete(self->accept_socket);
      self->accept_socket = NULL;
      return rc;
    }
  }

  if (self->socket_path != NULL)
  {
    rc = msocket_unix_listen(self->accept_socket, self->socket_path);
    if (rc != MSOCKET_NO_ERROR)
    {
      fprintf(stderr, "[MSOCKET_SERVER] Failed to bind UNIX path %s\n", self->socket_path);
      msocket_delete(self->accept_socket);
      self->accept_socket = NULL;
      return rc;
    }
    self->unix_path_bound = true;
  }

  if (self->unix_fd >= 0)
  {
    rc = msocket_unix_listen_fd(self->accept_socket, self->unix_fd);
    if (rc != MSOCKET_NO_ERROR)
    {
      fprintf(stderr, "[MSOCKET_SERVER] Failed to adopt UNIX fd %d\n", self->unix_fd);
      msocket_delete(self->accept_socket);
      self->accept_socket = NULL;
      return rc;
    }
  }

  if (self->vsock_port != 0u)
  {
    rc = msocket_vsock_listen(self->accept_socket, self->vsock_cid, self->vsock_port);
    if (rc != MSOCKET_NO_ERROR)
    {
      fprintf(stderr, "[MSOCKET_SERVER] Failed to bind VSOCK port %u (CID %u)\n", self->vsock_port, self->vsock_cid);
      msocket_delete(self->accept_socket);
      self->accept_socket = NULL;
      return rc;
    }
  }

  return MSOCKET_NO_ERROR;
}

static msocket_error_t msocket_server_start_threads(msocket_server_t *self)
{
  msocket_error_t rc = msocket_server_bind(self);
  if (rc != MSOCKET_NO_ERROR)
  {
    return rc;
  }
  self->os->accept_thread = msocket_thread_create(accept_task, (void *)self);
  if (self->os->accept_thread == NULL)
  {
    msocket_delete(self->accept_socket);
    self->accept_socket = NULL;
    return MSOCKET_MEM_ERROR;
  }
  if (self->destructor != NULL)
  {
    self->os->cleanup_thread = msocket_thread_create(cleanup_task, (void *)self);
  }
  return MSOCKET_NO_ERROR;
}

static void accept_task(void *arg)
{
  msocket_server_t *self = (msocket_server_t *)arg;
  if (self == NULL || self->accept_socket == NULL)
  {
    return;
  }

  uint32_t backoff_ms = 0u;

  while (1)
  {
    msocket_t *child = msocket_accept(self->accept_socket, NULL);
    if (child == NULL)
    {
      int const accept_err = OS_SOCKET_GET_LAST_ERROR();
      MUTEX_LOCK(self->os->mutex);
      bool const stopping = (self->cleanup_stop != 0u);
      MUTEX_UNLOCK(self->os->mutex);

      if (stopping || (msocket_state(self->accept_socket) != MSOCKET_STATE_LISTENING))
      {
        break;
      }

      if (msocket_accept_error_is_backoff_recoverable(accept_err))
      {
        backoff_ms = (backoff_ms == 0u) ? ACCEPT_BACKOFF_MIN_MS : (backoff_ms * 2u);
        if (backoff_ms > ACCEPT_BACKOFF_MAX_MS)
        {
          backoff_ms = ACCEPT_BACKOFF_MAX_MS;
        }
        uint32_t slept_ms = 0u;
        while (slept_ms < backoff_ms)
        {
          MUTEX_LOCK(self->os->mutex);
          bool const stop_now = (self->cleanup_stop != 0u);
          MUTEX_UNLOCK(self->os->mutex);
          if (stop_now || (msocket_state(self->accept_socket) != MSOCKET_STATE_LISTENING))
          {
            break;
          }
          uint32_t const step =
            ((backoff_ms - slept_ms) < ACCEPT_BACKOFF_STEP_MS) ? (backoff_ms - slept_ms) : ACCEPT_BACKOFF_STEP_MS;
          msocket_sleep_ms(step);
          slept_ms += step;
        }
        continue;
      }

      fprintf(stderr, "[MSOCKET_SERVER] Fatal accept error (%d), stopping listener\n", accept_err);
      break;
    }

    backoff_ms = 0u;
#if defined(MSOCKET_ENABLE_TLS)
    if (self->tls_server != NULL)
    {
      struct msocket_tls_tag *tls = msocket_tls_server_accept(self->tls_server, child->os->tcp_sockfd);
      if (tls == NULL)
      {
        msocket_delete(child);
        continue;
      }
      msocket_set_tls(child, tls);
    }
#endif
    if (self->destructor == msocket_vdelete)
    {
      msocket_set_server(child, self);
    }
    void (*on_accept)(void *, msocket_server_t *, void *) = NULL;
    void *handler_arg = NULL;
    MUTEX_LOCK(self->os->mutex);
    on_accept = self->handler_table.stream_accept;
    handler_arg = self->handler_arg;
    MUTEX_UNLOCK(self->os->mutex);

    if (on_accept != NULL)
    {
      on_accept(handler_arg, self, (void *)child);
    }
    else
    {
      msocket_set_server(child, NULL);
      msocket_delete(child);
    }
  }

  MUTEX_LOCK(self->os->mutex);
  if (self->accept_socket != NULL)
  {
    msocket_delete(self->accept_socket);
    self->accept_socket = NULL;
  }
  MUTEX_UNLOCK(self->os->mutex);
}

static void cleanup_task(void *arg)
{
  msocket_server_t *self = (msocket_server_t *)arg;
  if (self == NULL || self->destructor == NULL)
  {
    return;
  }

  while (1)
  {
    void *item = NULL;
    MUTEX_LOCK(self->os->mutex);
    while (adt_ary_length(&self->cleanup_items) == 0 && self->cleanup_stop == 0u)
    {
      COND_WAIT(self->os->cond, self->os->mutex);
    }
    if (adt_ary_length(&self->cleanup_items) > 0)
    {
      item = adt_ary_shift(&self->cleanup_items);
    }
    else if (self->cleanup_stop != 0u)
    {
      MUTEX_UNLOCK(self->os->mutex);
      break;
    }
    MUTEX_UNLOCK(self->os->mutex);

    if (item != NULL && self->destructor != NULL)
    {
      self->destructor(item);
    }
  }
}
