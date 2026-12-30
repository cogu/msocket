/*****************************************************************************
 * \file:    msocket_common.c
 * \author:  Conny Gustafsson
 * \date:    2014-10-01
 * \brief:   Platform-independent socket handling and state management
 *
 * Copyright (c) 2014-2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "msocket.h"
#include "msocket_internal.h"
#include "msocket_server.h"
#include "msocket_tls.h"
#include "msocket_tls_internal.h"
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//////////////////////////////////////////////////////////////////////////////
// PRIVATE CONSTANTS AND DATA TYPES
//////////////////////////////////////////////////////////////////////////////
#define TIMEOUT_CALL_INTERVAL_MS 1000u
#define TIMEOUT_STEP_MS 50u
#define MSG_BUF_SIZE 2048

//////////////////////////////////////////////////////////////////////////////
// PRIVATE VARIABLES
//////////////////////////////////////////////////////////////////////////////
#ifdef MSOCKET_UNIT_TEST
# ifdef _WIN32
static SRWLOCK m_test_hook_lock = SRWLOCK_INIT;
# else
static MUTEX_T m_test_hook_lock = PTHREAD_MUTEX_INITIALIZER;
# endif
static msocket_test_poll_hook_t m_test_poll_hook = NULL;
static msocket_test_recv_hook_t m_test_recv_hook = NULL;
static msocket_test_accept_hook_t m_test_accept_hook = NULL;
#endif

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////
static int do_poll(os_pollfd_t *fds, os_nfds_t nfds, int timeout_ms);
static int do_recv(os_socket_t fd, char *buf, int len, int flags);
static os_socket_t do_accept(os_socket_t fd, struct sockaddr *addr, OS_SOCK_LEN_T *addrlen);
static bool accept_error_is_immediate_retry(int err);
static bool is_tcp_address_family(uint8_t address_family);
static void apply_tcp_socket_options(os_socket_t sockfd, bool tcp_nodelay, const msocket_tcp_keepalive_t *keepalive);
static bool is_connect_cancelled(msocket_t *self);
static int connect_with_timeout(
  msocket_t *self, os_socket_t sockfd, const struct sockaddr *addr, OS_SOCK_LEN_T addrlen, uint32_t timeout_ms);
static msocket_error_t connect_tcp_endpoint(msocket_t *self, const char *addr, uint16_t port,
  uint32_t connect_timeout_ms, os_socket_t *out_sockfd, char *peer_ip, size_t peer_ip_size);
static bool prepare_rx_read_window(msocket_t *self, uint8_t **buf_out, uint32_t *read_len_out);
static void msocket_timeout_reset(msocket_t *self);
static void msocket_common_on_timeout_elapsed(msocket_t *self, uint32_t elapsed_ms);
static void destroy_or_delete_child(msocket_t *child, bool placement_new);
static msocket_error_t msocket_start_io_thread(msocket_t *self);
static void io_task(void *arg);
static bool io_read_dgram(msocket_t *self);
static bool io_read_stream(msocket_t *self);

//////////////////////////////////////////////////////////////////////////////
// PLATFORM SOCKET MANAGEMENT
//////////////////////////////////////////////////////////////////////////////

msocket_os_t *msocket_os_new(void)
{
  msocket_os_init();
  msocket_os_t *os = (msocket_os_t *)malloc(sizeof(msocket_os_t));
  if (os != NULL)
  {
    os->tcp_sockfd = OS_SOCKET_INVALID;
    os->udp_sockfd = OS_SOCKET_INVALID;
    os->io_thread = NULL;
    os->thread_running = false;
    os->new_connection = false;
    os->connect_cancelled = false;
    MUTEX_INIT(os->mutex);
  }
  return os;
}

void msocket_os_delete(msocket_os_t *os)
{
  if (os != NULL)
  {
    MUTEX_DESTROY(os->mutex);
    free(os);
    msocket_os_cleanup();
  }
}

void msocket_os_mutex_lock(msocket_os_t *os)
{
  if (os != NULL)
  {
    MUTEX_LOCK(os->mutex);
  }
}

void msocket_os_mutex_unlock(msocket_os_t *os)
{
  if (os != NULL)
  {
    MUTEX_UNLOCK(os->mutex);
  }
}

//////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTIONS
//////////////////////////////////////////////////////////////////////////////

msocket_error_t msocket_create(msocket_t *self, uint8_t address_family)
{
  if (self == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  switch (address_family)
  {
  case MSOCKET_ADDR_INET:
#if defined(AF_INET) && (AF_INET != MSOCKET_ADDR_INET)
  case AF_INET:
#endif
    self->address_family = MSOCKET_ADDR_INET;
    break;
  case MSOCKET_ADDR_INET6:
#if defined(AF_INET6) && (AF_INET6 != MSOCKET_ADDR_INET6)
  case AF_INET6:
#endif
    self->address_family = MSOCKET_ADDR_INET6;
    break;
  case MSOCKET_ADDR_UNIX:
#if defined(AF_LOCAL) && (AF_LOCAL != MSOCKET_ADDR_UNIX)
  case AF_LOCAL:
#endif
    self->address_family = MSOCKET_ADDR_UNIX;
    break;
  case MSOCKET_ADDR_VSOCK:
#if defined(AF_VSOCK) && (AF_VSOCK != MSOCKET_ADDR_VSOCK)
  case AF_VSOCK:
#endif
    self->address_family = MSOCKET_ADDR_VSOCK;
    break;
  default:
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  memset(&self->stream_info, 0, sizeof(msocket_addr_info_t));
  memset(&self->udp_info, 0, sizeof(msocket_addr_info_t));
  self->handler_table = NULL;
  self->handler_arg = NULL;
  self->server = NULL;
  self->socket_mode = MSOCKET_MODE_NONE;
  self->state = MSOCKET_STATE_NONE;
  self->tcp_nodelay = true;
  memset(&self->tcp_keepalive, 0, sizeof(self->tcp_keepalive));
  self->max_rx_buffer_size = 0u;
  self->connect_timeout_ms = 0u;
  self->tls = NULL;

  msocket_timeout_reset(self);
  adt_streambuffer_create(&self->stream_rx_buf, 0u, 0u);

  self->os = msocket_os_new();
  if (self->os == NULL)
  {
    adt_streambuffer_destroy(&self->stream_rx_buf);
    return MSOCKET_MEM_ERROR;
  }

  return MSOCKET_NO_ERROR;
}

void msocket_destroy(msocket_t *self)
{
  if (self != NULL)
  {
    msocket_close(self);
#if defined(MSOCKET_ENABLE_TLS)
    if (self->tls != NULL)
    {
      msocket_tls_delete(self->tls);
      self->tls = NULL;
    }
#endif
    adt_streambuffer_destroy(&self->stream_rx_buf);
    if (self->handler_table != NULL)
    {
      free(self->handler_table);
      self->handler_table = NULL;
    }
    if (self->os != NULL)
    {
      msocket_os_delete(self->os);
      self->os = NULL;
    }
  }
}

msocket_t *msocket_new(uint8_t address_family)
{
  msocket_t *self = (msocket_t *)malloc(sizeof(msocket_t));
  if (self != NULL)
  {
    msocket_error_t rc = msocket_create(self, address_family);
    if (rc != MSOCKET_NO_ERROR)
    {
      free(self);
      return NULL;
    }
  }
  return self;
}

void msocket_delete(msocket_t *self)
{
  if (self != NULL)
  {
    msocket_destroy(self);
    free(self);
  }
}

void msocket_vdelete(void *arg) { msocket_delete((msocket_t *)arg); }

void msocket_set_handler(msocket_t *self, const msocket_handler_t *handler_table, void *handler_arg)
{
  if (self != NULL)
  {
    if (self->handler_table != NULL)
    {
      free(self->handler_table);
      self->handler_table = NULL;
    }
    if (handler_table != NULL)
    {
      self->handler_table = (msocket_handler_t *)malloc(sizeof(msocket_handler_t));
      if (self->handler_table != NULL)
      {
        memcpy(self->handler_table, handler_table, sizeof(msocket_handler_t));
      }
    }
    self->handler_arg = handler_arg;
  }
}

void msocket_set_server(msocket_t *self, msocket_server_t *server)
{
  if (self != NULL && self->os != NULL)
  {
    msocket_os_mutex_lock(self->os);
    self->server = server;
    msocket_os_mutex_unlock(self->os);
  }
}

bool msocket_is_io_thread(const msocket_t *self)
{
  if ((self == NULL) || (self->os == NULL))
  {
    return false;
  }
  msocket_os_mutex_lock(self->os);
  bool const result = self->os->thread_running && msocket_thread_is_current(self->os->io_thread);
  msocket_os_mutex_unlock(self->os);
  return result;
}

msocket_state_t msocket_state(msocket_t *self)
{
  if (self != NULL && self->os != NULL)
  {
    msocket_os_mutex_lock(self->os);
    msocket_state_t state = self->state;
    msocket_os_mutex_unlock(self->os);
    return state;
  }
  return MSOCKET_STATE_NONE;
}

msocket_error_t msocket_set_tcp_nodelay(msocket_t *self, bool enable)
{
  if ((self == NULL) || (self->os == NULL) || !is_tcp_address_family(self->address_family))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  msocket_os_mutex_lock(self->os);
  if (OS_SOCKET_IS_VALID(self->os->tcp_sockfd))
  {
    msocket_error_t rc = msocket_os_apply_tcp_nodelay(self->os->tcp_sockfd, enable);
    if (rc != MSOCKET_NO_ERROR)
    {
      msocket_os_mutex_unlock(self->os);
      return rc;
    }
  }
  self->tcp_nodelay = enable;
  msocket_os_mutex_unlock(self->os);
  return MSOCKET_NO_ERROR;
}

bool msocket_get_tcp_nodelay(const msocket_t *self)
{
  if ((self == NULL) || (self->os == NULL))
  {
    return false;
  }
  msocket_os_mutex_lock(self->os);
  bool value = self->tcp_nodelay;
  msocket_os_mutex_unlock(self->os);
  return value;
}

msocket_error_t msocket_set_tcp_keepalive(msocket_t *self, const msocket_tcp_keepalive_t *config)
{
  if ((self == NULL) || (self->os == NULL) || (config == NULL) || !is_tcp_address_family(self->address_family))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (config->enable &&
    ((config->idle_s > (uint32_t)INT_MAX) || (config->interval_s > (uint32_t)INT_MAX) ||
      (config->count > (uint32_t)INT_MAX)))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  msocket_os_mutex_lock(self->os);
  if (OS_SOCKET_IS_VALID(self->os->tcp_sockfd))
  {
    msocket_error_t rc = msocket_os_apply_tcp_keepalive(self->os->tcp_sockfd, config);
    if (rc != MSOCKET_NO_ERROR)
    {
      msocket_os_mutex_unlock(self->os);
      return rc;
    }
  }
  self->tcp_keepalive = *config;
  msocket_os_mutex_unlock(self->os);
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_get_tcp_keepalive(const msocket_t *self, msocket_tcp_keepalive_t *config)
{
  if ((self == NULL) || (self->os == NULL) || (config == NULL))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  msocket_os_mutex_lock(self->os);
  *config = self->tcp_keepalive;
  msocket_os_mutex_unlock(self->os);
  return MSOCKET_NO_ERROR;
}

void msocket_set_max_rx_buffer_size(msocket_t *self, uint32_t max_bytes)
{
  if ((self != NULL) && (self->os != NULL))
  {
    msocket_os_mutex_lock(self->os);
    self->max_rx_buffer_size = max_bytes;
    msocket_os_mutex_unlock(self->os);
  }
}

uint32_t msocket_get_max_rx_buffer_size(const msocket_t *self)
{
  if ((self == NULL) || (self->os == NULL))
  {
    return 0u;
  }
  msocket_os_mutex_lock(self->os);
  uint32_t val = self->max_rx_buffer_size;
  msocket_os_mutex_unlock(self->os);
  return val;
}

void msocket_set_connect_timeout_ms(msocket_t *self, uint32_t timeout_ms)
{
  if ((self != NULL) && (self->os != NULL))
  {
    msocket_os_mutex_lock(self->os);
    self->connect_timeout_ms = timeout_ms;
    msocket_os_mutex_unlock(self->os);
  }
}

uint32_t msocket_get_connect_timeout_ms(const msocket_t *self)
{
  if ((self == NULL) || (self->os == NULL))
  {
    return 0u;
  }
  msocket_os_mutex_lock(self->os);
  uint32_t val = self->connect_timeout_ms;
  msocket_os_mutex_unlock(self->os);
  return val;
}

msocket_error_t msocket_listen(msocket_t *self, uint8_t mode, uint16_t port, const char *addr)
{
  if (self == NULL || (mode != MSOCKET_MODE_DGRAM && mode != MSOCKET_MODE_STREAM))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->os == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  int rc;
  int one = 1;
  struct sockaddr_in saddr;
  struct sockaddr_in6 saddr6;

  if (self->address_family == MSOCKET_ADDR_INET6)
  {
    memset(&saddr6, 0, sizeof(saddr6));
    saddr6.sin6_family = AF_INET6;
    if ((mode == MSOCKET_MODE_STREAM) && (addr != NULL) && (addr[0] != '\0'))
    {
      if (inet_pton(AF_INET6, addr, &saddr6.sin6_addr) != 1)
      {
        return MSOCKET_INVALID_ARGUMENT_ERROR;
      }
    }
    else
    {
      saddr6.sin6_addr = in6addr_any;
    }
    saddr6.sin6_port = htons(port);
  }
  else
  {
    memset(&saddr, 0, sizeof(saddr));
    saddr.sin_family = AF_INET;
    if ((addr == NULL) || (addr[0] == '\0'))
    {
      saddr.sin_addr.s_addr = INADDR_ANY;
    }
    else
    {
      if (inet_pton(AF_INET, addr, &saddr.sin_addr) != 1)
      {
        return MSOCKET_INVALID_ARGUMENT_ERROR;
      }
    }
    saddr.sin_port = htons(port);
  }

  if (mode == MSOCKET_MODE_DGRAM)
  {
    os_socket_t sockudp;
    self->udp_info.port = port;
    if (self->address_family == MSOCKET_ADDR_INET6)
    {
      sockudp = socket(PF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    }
    else
    {
      sockudp = socket(PF_INET, SOCK_DGRAM, IPPROTO_UDP);
    }
    if (OS_SOCKET_IS_INVALID(sockudp))
    {
      return MSOCKET_SOCKET_ERROR;
    }
    msocket_os_set_cloexec(sockudp);

    setsockopt(sockudp, SOL_SOCKET, SO_REUSEADDR, OS_SOCKOPT_CAST(&one), sizeof(one));
    if (self->address_family == MSOCKET_ADDR_INET6)
    {
      if ((addr != NULL) && (addr[0] != '\0'))
      {
        struct ipv6_mreq mreq;
        if (inet_pton(AF_INET6, addr, &(mreq.ipv6mr_multiaddr)) != 1)
        {
          OS_SOCKET_CLOSE(sockudp);
          return MSOCKET_INVALID_ARGUMENT_ERROR;
        }
        mreq.ipv6mr_interface = 0;
        setsockopt(sockudp, IPPROTO_IPV6, IPV6_JOIN_GROUP, OS_SOCKOPT_CAST(&mreq), sizeof(mreq));
      }
      rc = bind(sockudp, (struct sockaddr *)&saddr6, sizeof(saddr6));
    }
    else
    {
      setsockopt(sockudp, SOL_SOCKET, SO_BROADCAST, OS_SOCKOPT_CAST(&one), sizeof(one));
      rc = bind(sockudp, (struct sockaddr *)&saddr, sizeof(saddr));
    }

    if (rc < 0)
    {
      OS_SOCKET_CLOSE(sockudp);
      return MSOCKET_SOCKET_ERROR;
    }

    self->os->udp_sockfd = sockudp;
    self->socket_mode |= mode;
    return msocket_start_io_thread(self);
  }
  else
  {
    os_socket_t socktcp;
    bool tcp_nodelay = true;
    msocket_tcp_keepalive_t tcp_keepalive;
    msocket_os_mutex_lock(self->os);
    tcp_nodelay = self->tcp_nodelay;
    tcp_keepalive = self->tcp_keepalive;
    msocket_os_mutex_unlock(self->os);

    self->stream_info.port = port;
    if (self->address_family == MSOCKET_ADDR_INET6)
    {
      socktcp = socket(PF_INET6, SOCK_STREAM, IPPROTO_TCP);
    }
    else
    {
      socktcp = socket(PF_INET, SOCK_STREAM, IPPROTO_TCP);
    }
    if (OS_SOCKET_IS_INVALID(socktcp))
    {
      return MSOCKET_SOCKET_ERROR;
    }
    msocket_os_set_cloexec(socktcp);

    setsockopt(socktcp, SOL_SOCKET, SO_REUSEADDR, OS_SOCKOPT_CAST(&one), sizeof(one));
    apply_tcp_socket_options(socktcp, tcp_nodelay, &tcp_keepalive);

    if (self->address_family == MSOCKET_ADDR_INET6)
    {
      rc = bind(socktcp, (struct sockaddr *)&saddr6, sizeof(saddr6));
    }
    else
    {
      rc = bind(socktcp, (struct sockaddr *)&saddr, sizeof(saddr));
    }

    if (rc < 0)
    {
      OS_SOCKET_CLOSE(socktcp);
      return MSOCKET_SOCKET_ERROR;
    }

    if (port == 0u)
    {
      if (self->address_family == MSOCKET_ADDR_INET6)
      {
        struct sockaddr_in6 bound6;
        OS_SOCK_LEN_T bound_len = (OS_SOCK_LEN_T)sizeof(bound6);
        if (getsockname(socktcp, (struct sockaddr *)&bound6, &bound_len) == 0)
        {
          self->stream_info.port = ntohs(bound6.sin6_port);
        }
      }
      else
      {
        struct sockaddr_in bound;
        OS_SOCK_LEN_T bound_len = (OS_SOCK_LEN_T)sizeof(bound);
        if (getsockname(socktcp, (struct sockaddr *)&bound, &bound_len) == 0)
        {
          self->stream_info.port = ntohs(bound.sin_port);
        }
      }
    }

    rc = listen(socktcp, MSOCKET_LISTEN_BACKLOG);
    if (rc < 0)
    {
      OS_SOCKET_CLOSE(socktcp);
      return MSOCKET_SOCKET_ERROR;
    }

    msocket_os_mutex_lock(self->os);
    self->os->tcp_sockfd = socktcp;
    self->state = MSOCKET_STATE_LISTENING;
    self->socket_mode |= mode;
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_NO_ERROR;
  }
}

msocket_error_t msocket_unix_listen(msocket_t *self, const char *socket_path)
{
  if (self == NULL || socket_path == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  return msocket_os_unix_listen(self, socket_path);
}

msocket_error_t msocket_unix_listen_fd(msocket_t *self, int fd)
{
  if (self == NULL || fd < 0)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  return msocket_os_unix_listen_fd(self, fd);
}

msocket_error_t msocket_vsock_listen(msocket_t *self, uint32_t cid, uint32_t port)
{
  if (self == NULL || self->address_family != MSOCKET_ADDR_VSOCK || port == 0u)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  return msocket_os_vsock_listen(self, cid, port);
}

msocket_t *msocket_accept(msocket_t *self, msocket_t *child)
{
  if (self == NULL || self->os == NULL)
  {
    return NULL;
  }

  msocket_os_mutex_lock(self->os);
  if (self->state != MSOCKET_STATE_LISTENING)
  {
    msocket_os_mutex_unlock(self->os);
    return NULL;
  }
  os_socket_t accept_fd = self->os->tcp_sockfd;
  if (OS_SOCKET_IS_INVALID(accept_fd))
  {
    msocket_os_mutex_unlock(self->os);
    return NULL;
  }
  msocket_os_mutex_unlock(self->os);

  bool placement_new = false;
  if (child == NULL)
  {
    child = msocket_new(self->address_family);
  }
  else
  {
    placement_new = true;
    msocket_create(child, self->address_family);
  }

  if (child == NULL)
  {
    return NULL;
  }

  while (1)
  {
    os_pollfd_t pfd;
    pfd.fd = accept_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int activity = do_poll(&pfd, 1, (int)TIMEOUT_STEP_MS);
    if (activity > 0)
    {
      msocket_state_t state;
      msocket_os_mutex_lock(self->os);
      state = self->state;
      msocket_os_mutex_unlock(self->os);

      if ((state != MSOCKET_STATE_LISTENING) || ((pfd.revents & POLLNVAL) != 0))
      {
        destroy_or_delete_child(child, placement_new);
        return NULL;
      }
    }
    else if (activity == 0)
    {
      msocket_state_t state;
      msocket_os_mutex_lock(self->os);
      state = self->state;
      msocket_os_mutex_unlock(self->os);

      if (state != MSOCKET_STATE_LISTENING)
      {
        destroy_or_delete_child(child, placement_new);
        return NULL;
      }
      continue;
    }
    else
    {
      int const poll_err = OS_SOCKET_GET_LAST_ERROR();
      if (OS_SOCKET_ERRNO_IS_INTR())
      {
        if (msocket_state(self) != MSOCKET_STATE_LISTENING)
        {
          destroy_or_delete_child(child, placement_new);
          OS_SOCKET_SET_LAST_ERROR(poll_err);
          return NULL;
        }
        continue;
      }
      destroy_or_delete_child(child, placement_new);
      OS_SOCKET_SET_LAST_ERROR(poll_err);
      return NULL;
    }

    os_socket_t sockfd = OS_SOCKET_INVALID;
    msocket_error_t result = MSOCKET_NO_ERROR;
    int accept_err = 0;

    if (self->address_family == MSOCKET_ADDR_UNIX)
    {
      sockfd = do_accept(accept_fd, NULL, NULL);
      if (OS_SOCKET_IS_INVALID(sockfd))
      {
        accept_err = OS_SOCKET_GET_LAST_ERROR();
        result = MSOCKET_SOCKET_ERROR;
      }
      else
      {
        child->os->tcp_sockfd = sockfd;
        strcpy(child->stream_info.addr, "local");
        child->stream_info.port = 0;
      }
    }
    else if (self->address_family == MSOCKET_ADDR_INET6)
    {
      struct sockaddr_in6 cli_addr6;
      OS_SOCK_LEN_T cli_len = (OS_SOCK_LEN_T)sizeof(cli_addr6);
      memset(&cli_addr6, 0, sizeof(cli_addr6));
      sockfd = do_accept(accept_fd, (struct sockaddr *)&cli_addr6, &cli_len);
      if (OS_SOCKET_IS_INVALID(sockfd))
      {
        accept_err = OS_SOCKET_GET_LAST_ERROR();
        result = MSOCKET_SOCKET_ERROR;
      }
      else if (inet_ntop(AF_INET6, &(cli_addr6.sin6_addr), child->stream_info.addr, MSOCKET_ADDRSTRLEN) == NULL)
      {
        accept_err = OS_SOCKET_GET_LAST_ERROR();
        OS_SOCKET_CLOSE(sockfd);
        result = MSOCKET_SOCKET_ERROR;
      }
      else
      {
        bool tcp_nodelay = true;
        msocket_tcp_keepalive_t tcp_keepalive;
        msocket_os_mutex_lock(self->os);
        tcp_nodelay = self->tcp_nodelay;
        tcp_keepalive = self->tcp_keepalive;
        msocket_os_mutex_unlock(self->os);

        child->stream_info.port = ntohs(cli_addr6.sin6_port);
        child->tcp_nodelay = tcp_nodelay;
        child->tcp_keepalive = tcp_keepalive;
        apply_tcp_socket_options(sockfd, tcp_nodelay, &tcp_keepalive);
        child->os->tcp_sockfd = sockfd;
      }
    }
    else if (self->address_family == MSOCKET_ADDR_VSOCK)
    {
#if defined(__linux__) && defined(AF_VSOCK)
      struct sockaddr_vm cli_addr_vm;
      OS_SOCK_LEN_T cli_len = (OS_SOCK_LEN_T)sizeof(cli_addr_vm);
      memset(&cli_addr_vm, 0, sizeof(cli_addr_vm));
      sockfd = do_accept(accept_fd, (struct sockaddr *)&cli_addr_vm, &cli_len);
      if (OS_SOCKET_IS_INVALID(sockfd))
      {
        accept_err = OS_SOCKET_GET_LAST_ERROR();
        result = MSOCKET_SOCKET_ERROR;
      }
      else
      {
        snprintf(child->stream_info.addr, MSOCKET_ADDRSTRLEN, "cid:%u", cli_addr_vm.svm_cid);
        child->stream_info.port = (uint16_t)(cli_addr_vm.svm_port & 0xFFFF);
        child->os->tcp_sockfd = sockfd;
      }
#else
      result = MSOCKET_NOT_IMPLEMENTED_ERROR;
#endif
    }
    else
    {
      struct sockaddr_in cli_addr;
      OS_SOCK_LEN_T cli_len = (OS_SOCK_LEN_T)sizeof(cli_addr);
      memset(&cli_addr, 0, sizeof(cli_addr));
      sockfd = do_accept(accept_fd, (struct sockaddr *)&cli_addr, &cli_len);
      if (OS_SOCKET_IS_INVALID(sockfd))
      {
        accept_err = OS_SOCKET_GET_LAST_ERROR();
        result = MSOCKET_SOCKET_ERROR;
      }
      else if (inet_ntop(AF_INET, &(cli_addr.sin_addr), child->stream_info.addr, MSOCKET_ADDRSTRLEN) == NULL)
      {
        accept_err = OS_SOCKET_GET_LAST_ERROR();
        OS_SOCKET_CLOSE(sockfd);
        result = MSOCKET_SOCKET_ERROR;
      }
      else
      {
        bool tcp_nodelay = true;
        msocket_tcp_keepalive_t tcp_keepalive;
        msocket_os_mutex_lock(self->os);
        tcp_nodelay = self->tcp_nodelay;
        tcp_keepalive = self->tcp_keepalive;
        msocket_os_mutex_unlock(self->os);

        child->stream_info.port = ntohs(cli_addr.sin_port);
        child->tcp_nodelay = tcp_nodelay;
        child->tcp_keepalive = tcp_keepalive;
        apply_tcp_socket_options(sockfd, tcp_nodelay, &tcp_keepalive);
        child->os->tcp_sockfd = sockfd;
      }
    }

    if (result == MSOCKET_NO_ERROR)
    {
      msocket_os_set_cloexec(sockfd);
      break;
    }

    /* Retry immediately on interrupted or aborted-peer accept errors if still listening. */
    if ((result == MSOCKET_SOCKET_ERROR) && accept_error_is_immediate_retry(accept_err) &&
      (msocket_state(self) == MSOCKET_STATE_LISTENING))
    {
      continue;
    }

    destroy_or_delete_child(child, placement_new);
    OS_SOCKET_SET_LAST_ERROR(accept_err);
    return NULL;
  }

  uint32_t const inherited_max_rx = msocket_get_max_rx_buffer_size(self);
  msocket_os_mutex_lock(child->os);
  child->max_rx_buffer_size = inherited_max_rx;
  child->state = MSOCKET_STATE_ESTABLISHED;
  child->socket_mode = MSOCKET_MODE_STREAM;
  msocket_os_mutex_unlock(child->os);

  return child;
}

static msocket_error_t msocket_start_io_thread_locked(msocket_t *self)
{
  if (self->os->connect_cancelled || self->state == MSOCKET_STATE_CLOSING || self->state == MSOCKET_STATE_CLOSED)
  {
    return MSOCKET_SOCKET_ERROR;
  }
  if (!self->os->thread_running)
  {
    self->os->thread_running = true;
    self->os->io_thread = msocket_thread_create(io_task, self);
    if (self->os->io_thread == NULL)
    {
      self->os->thread_running = false;
      return MSOCKET_MEM_ERROR;
    }
  }
  return MSOCKET_NO_ERROR;
}

static msocket_error_t msocket_start_io_thread(msocket_t *self)
{
  if (self == NULL || self->os == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  msocket_os_mutex_lock(self->os);
  msocket_error_t const rc = msocket_start_io_thread_locked(self);
  msocket_os_mutex_unlock(self->os);
  return rc;
}

msocket_error_t msocket_common_finish_stream_connect(msocket_t *self, os_socket_t sockfd, const char *peer_addr,
  uint16_t peer_port, struct msocket_tls_tag *tls, bool apply_tcp_opts)
{
  if ((self == NULL) || (self->os == NULL) || OS_SOCKET_IS_INVALID(sockfd))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  msocket_os_mutex_lock(self->os);
  if (self->os->connect_cancelled || self->state == MSOCKET_STATE_CLOSING || self->state == MSOCKET_STATE_CLOSED)
  {
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }

  if (apply_tcp_opts)
  {
    apply_tcp_socket_options(sockfd, self->tcp_nodelay, &self->tcp_keepalive);
  }

  if (peer_addr != NULL)
  {
    strncpy(self->stream_info.addr, peer_addr, MSOCKET_ADDRSTRLEN - 1);
    self->stream_info.addr[MSOCKET_ADDRSTRLEN - 1] = '\0';
  }
  else
  {
    self->stream_info.addr[0] = '\0';
  }
  self->stream_info.port = peer_port;
  self->os->tcp_sockfd = sockfd;
  self->socket_mode |= MSOCKET_MODE_STREAM;
  self->state = MSOCKET_STATE_ESTABLISHED;
  self->os->new_connection = true;
#if defined(MSOCKET_ENABLE_TLS)
  self->tls = tls;
#else
  (void)tls;
#endif

  msocket_error_t const io_rc = msocket_start_io_thread_locked(self);
  if (io_rc != MSOCKET_NO_ERROR)
  {
    self->os->tcp_sockfd = OS_SOCKET_INVALID;
    self->socket_mode &= (uint8_t)(~MSOCKET_MODE_STREAM);
    self->state = MSOCKET_STATE_CLOSED;
    self->os->new_connection = false;
#if defined(MSOCKET_ENABLE_TLS)
    self->tls = NULL;
#endif
    msocket_os_mutex_unlock(self->os);
    return io_rc;
  }

  msocket_os_mutex_unlock(self->os);
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_start_io(msocket_t *self)
{
  if (self == NULL || self->os == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->handler_table == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  return msocket_start_io_thread(self);
}

msocket_error_t msocket_connect(msocket_t *self, const char *addr, uint16_t port)
{
  if (self == NULL || addr == NULL || *addr == '\0' || self->handler_table == NULL || self->os == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  msocket_os_mutex_lock(self->os);
  if ((self->socket_mode & MSOCKET_MODE_STREAM) != 0)
  {
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->os->connect_cancelled || self->state == MSOCKET_STATE_CLOSING || self->state == MSOCKET_STATE_CLOSED)
  {
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }
  self->state = MSOCKET_STATE_PENDING;
  uint32_t const connect_timeout_ms = self->connect_timeout_ms;
  msocket_os_mutex_unlock(self->os);

  os_socket_t sockfd = OS_SOCKET_INVALID;
  char peer_ip[MSOCKET_ADDRSTRLEN];
  peer_ip[0] = '\0';
  msocket_error_t conn_rc =
    connect_tcp_endpoint(self, addr, port, connect_timeout_ms, &sockfd, peer_ip, sizeof(peer_ip));
  if (conn_rc != MSOCKET_NO_ERROR)
  {
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return conn_rc;
  }

  msocket_os_set_cloexec(sockfd);
  msocket_error_t const finish_rc =
    msocket_common_finish_stream_connect(self, sockfd, (peer_ip[0] != '\0') ? peer_ip : addr, port, NULL, true);
  if (finish_rc != MSOCKET_NO_ERROR)
  {
    OS_SOCKET_CLOSE(sockfd);
    return finish_rc;
  }
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_unix_connect(msocket_t *self, const char *socket_path)
{
  if (self == NULL || socket_path == NULL || self->handler_table == NULL || self->os == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  msocket_os_mutex_lock(self->os);
  bool const already_stream = (self->socket_mode & MSOCKET_MODE_STREAM) != 0;
  msocket_os_mutex_unlock(self->os);
  if (already_stream)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  return msocket_os_unix_connect(self, socket_path);
}

msocket_error_t msocket_get_peer_credentials(const msocket_t *self, msocket_credentials_t *credentials)
{
  if (self == NULL || credentials == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->address_family != MSOCKET_ADDR_UNIX)
  {
    return MSOCKET_NOT_IMPLEMENTED_ERROR;
  }
  return msocket_os_get_peer_credentials(self, credentials);
}

msocket_error_t msocket_vsock_connect(msocket_t *self, uint32_t cid, uint32_t port)
{
  if (self == NULL || port == 0u || self->handler_table == NULL || self->os == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  msocket_os_mutex_lock(self->os);
  bool const already_stream = (self->socket_mode & MSOCKET_MODE_STREAM) != 0;
  msocket_os_mutex_unlock(self->os);
  if (already_stream)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  return msocket_os_vsock_connect(self, cid, port);
}

msocket_error_t msocket_send(msocket_t *self, const void *msg_data, uint32_t msg_len)
{
  if ((self == NULL) || (self->os == NULL) || ((msg_len > 0u) && (msg_data == NULL)))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  msocket_os_mutex_lock(self->os);
  uint8_t const mode = self->socket_mode;
  os_socket_t const fd = self->os->tcp_sockfd;
#if defined(MSOCKET_ENABLE_TLS)
  msocket_tls_t *const tls = self->tls;
#endif
  msocket_os_mutex_unlock(self->os);

  if ((mode & MSOCKET_MODE_STREAM) == 0u)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (OS_SOCKET_IS_INVALID(fd))
  {
    return MSOCKET_NOT_CONNECTED_ERROR;
  }

  if (msg_len > 0u)
  {
#if defined(MSOCKET_ENABLE_TLS)
    if (tls != NULL)
    {
      int n = msocket_tls_write(tls, (const uint8_t *)msg_data, msg_len);
      if (n < 0 || (uint32_t)n != msg_len)
      {
        return MSOCKET_SOCKET_ERROR;
      }
    }
    else
#endif
    {
      const char *p = (const char *)msg_data;
      uint32_t remain = msg_len;
      while (remain > 0u)
      {
        int chunk = (remain > (uint32_t)INT_MAX) ? INT_MAX : (int)remain;
        int n = (int)send(fd, p, chunk, MSG_NOSIGNAL);
        if (n < 0)
        {
          if (OS_SOCKET_ERRNO_IS_INTR())
          {
            continue;
          }
          return MSOCKET_SOCKET_ERROR;
        }
        if (n == 0)
        {
          return MSOCKET_SOCKET_ERROR;
        }
        remain -= (uint32_t)n;
        p += n;
      }
    }
  }

  msocket_os_mutex_lock(self->os);
  msocket_timeout_reset(self);
  msocket_os_mutex_unlock(self->os);

  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_send_to(
  msocket_t *self, const char *addr, uint16_t port, const void *msg_data, uint32_t msg_len)
{
  if ((self == NULL) || (self->os == NULL) || (addr == NULL) || ((msg_len > 0u) && (msg_data == NULL)))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  msocket_os_mutex_lock(self->os);
  uint8_t const mode = self->socket_mode;
  os_socket_t const udp_fd = self->os->udp_sockfd;
  msocket_os_mutex_unlock(self->os);

  if ((mode & MSOCKET_MODE_DGRAM) == 0u)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (OS_SOCKET_IS_INVALID(udp_fd))
  {
    return MSOCKET_NOT_CONNECTED_ERROR;
  }

  int rc = -1;
  if (self->address_family == MSOCKET_ADDR_INET6)
  {
    struct sockaddr_in6 saddr6;
    memset(&saddr6, 0, sizeof(saddr6));
    saddr6.sin6_family = AF_INET6;
    saddr6.sin6_port = htons(port);
    if (inet_pton(AF_INET6, addr, &(saddr6.sin6_addr)) != 1)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    do
    {
      rc = (int)sendto(udp_fd, (const char *)msg_data, (int)msg_len, 0, (struct sockaddr *)&saddr6, sizeof(saddr6));
    }
    while ((rc < 0) && OS_SOCKET_ERRNO_IS_INTR());
  }
  else
  {
    struct sockaddr_in saddr;
    memset(&saddr, 0, sizeof(saddr));
    saddr.sin_family = AF_INET;
    saddr.sin_port = htons(port);
    if (inet_pton(AF_INET, addr, &(saddr.sin_addr)) != 1)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    do
    {
      rc = (int)sendto(udp_fd, (const char *)msg_data, (int)msg_len, 0, (struct sockaddr *)&saddr, sizeof(saddr));
    }
    while ((rc < 0) && OS_SOCKET_ERRNO_IS_INTR());
  }

  if (rc >= 0)
  {
    msocket_os_mutex_lock(self->os);
    msocket_timeout_reset(self);
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_NO_ERROR;
  }
  return MSOCKET_SOCKET_ERROR;
}

void msocket_close(msocket_t *self)
{
  if (self == NULL || self->os == NULL)
  {
    return;
  }

  msocket_os_mutex_lock(self->os);
  bool const is_io_thread = self->os->thread_running && msocket_thread_is_current(self->os->io_thread);
  self->os->connect_cancelled = true;
  self->state = MSOCKET_STATE_CLOSING;
  os_socket_t const tcp_fd = self->os->tcp_sockfd;
#if defined(MSOCKET_ENABLE_TLS)
  msocket_tls_t *const tls = self->tls;
#endif
  msocket_thread_t *io_thread = NULL;
  if (!is_io_thread && self->os->thread_running)
  {
    io_thread = self->os->io_thread;
    self->os->io_thread = NULL;
    self->os->thread_running = false;
  }
  msocket_os_mutex_unlock(self->os);

#if defined(MSOCKET_ENABLE_TLS)
  if (tls != NULL)
  {
    msocket_tls_close(tls);
  }
#endif
  if (OS_SOCKET_IS_VALID(tcp_fd))
  {
    OS_SOCKET_SHUTDOWN(tcp_fd);
  }

  /* Prevent joining I/O thread from within itself; state=CLOSING + shutdown lets io_task exit cleanly. */
  if (is_io_thread)
  {
    return;
  }

  if (io_thread != NULL)
  {
    msocket_thread_join(io_thread);
    msocket_thread_delete(io_thread);
  }

  msocket_os_mutex_lock(self->os);
  if (OS_SOCKET_IS_VALID(self->os->tcp_sockfd))
  {
    OS_SOCKET_CLOSE(self->os->tcp_sockfd);
    self->os->tcp_sockfd = OS_SOCKET_INVALID;
  }
  if (OS_SOCKET_IS_VALID(self->os->udp_sockfd))
  {
    OS_SOCKET_CLOSE(self->os->udp_sockfd);
    self->os->udp_sockfd = OS_SOCKET_INVALID;
  }
  msocket_common_reset(self);
  msocket_os_mutex_unlock(self->os);
}

//////////////////////////////////////////////////////////////////////////////
// INTERNAL PLATFORM CALLBACKS
//////////////////////////////////////////////////////////////////////////////

void msocket_common_on_connected(msocket_t *self)
{
  if (self != NULL && self->handler_table != NULL && self->handler_table->stream_connected != NULL)
  {
    self->handler_table->stream_connected(
      self->handler_arg, (void *)self, self->stream_info.addr, self->stream_info.port);
  }
}

void msocket_common_on_disconnected(msocket_t *self)
{
  if (self != NULL)
  {
    bool trigger = false;
    msocket_os_mutex_lock(self->os);
    if (self->state != MSOCKET_STATE_CLOSING)
    {
      self->state = MSOCKET_STATE_CLOSING;
      trigger = true;
    }
    msocket_os_mutex_unlock(self->os);

    if (trigger && self->handler_table != NULL && self->handler_table->stream_disconnected != NULL)
    {
      self->handler_table->stream_disconnected(self->handler_arg, (void *)self);
    }
  }
}

msocket_error_t msocket_common_process_stream_data(msocket_t *self)
{
  if (self == NULL || self->handler_table == NULL || self->handler_table->stream_data == NULL)
  {
    return MSOCKET_NO_ERROR;
  }

  while (1)
  {
    uint32_t cur_len = 0u;
    const uint8_t *data = adt_streambuffer_read_begin(&self->stream_rx_buf, &cur_len);
    if (data == NULL || cur_len == 0u)
    {
      break;
    }

    uint32_t consumed_bytes = 0u;
    uint32_t msg_size_hint = 0u;
    msocket_error_t rc =
      self->handler_table->stream_data(self->handler_arg, (void *)self, data, cur_len, &consumed_bytes, &msg_size_hint);
    if (rc != MSOCKET_NO_ERROR)
    {
      msocket_common_on_disconnected(self);
      return rc;
    }
    if (consumed_bytes == 0u)
    {
      if (msg_size_hint > 0u)
      {
        uint32_t const max_rx = msocket_get_max_rx_buffer_size(self);
        if ((max_rx > 0u) && (msg_size_hint > max_rx))
        {
          msocket_common_on_disconnected(self);
          return MSOCKET_MEM_ERROR;
        }
        adt_error_t err = adt_streambuffer_reserve(&self->stream_rx_buf, msg_size_hint);
        if (err != ADT_NO_ERROR)
        {
          msocket_common_on_disconnected(self);
          return MSOCKET_MEM_ERROR;
        }
      }
      break;
    }
    if (consumed_bytes > cur_len)
    {
      msocket_common_on_disconnected(self);
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    adt_streambuffer_read_commit(&self->stream_rx_buf, consumed_bytes);
  }

  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_common_on_data(msocket_t *self, const uint8_t *data_buf, uint32_t data_len)
{
  if (self == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  if (self->handler_table == NULL || self->handler_table->stream_data == NULL)
  {
    return MSOCKET_NO_ERROR;
  }

  if (data_buf != NULL && data_len > 0u)
  {
    uint32_t const max_rx = msocket_get_max_rx_buffer_size(self);
    uint32_t const buffered = adt_streambuffer_size(&self->stream_rx_buf);
    if ((max_rx > 0u) && ((data_len > max_rx) || (buffered > (max_rx - data_len))))
    {
      msocket_common_on_disconnected(self);
      return MSOCKET_MEM_ERROR;
    }
    uint32_t avail_bytes = 0u;
    uint8_t *dest = adt_streambuffer_write_begin(&self->stream_rx_buf, data_len, &avail_bytes);
    if (dest == NULL)
    {
      return MSOCKET_MEM_ERROR;
    }
    memcpy(dest, data_buf, data_len);
    if (adt_streambuffer_write_commit(&self->stream_rx_buf, data_len) != ADT_NO_ERROR)
    {
      return MSOCKET_MEM_ERROR;
    }
  }

  return msocket_common_process_stream_data(self);
}

void msocket_common_on_udp_msg(
  msocket_t *self, const char *addr, uint16_t port, const uint8_t *data_buf, uint32_t data_len)
{
  if (self != NULL && self->handler_table != NULL && self->handler_table->datagram_msg != NULL)
  {
    self->handler_table->datagram_msg(self->handler_arg, (void *)self, addr, port, data_buf, data_len);
  }
}

void msocket_common_on_timeout(msocket_t *self) { msocket_common_on_timeout_elapsed(self, TIMEOUT_STEP_MS); }

bool msocket_accept_error_is_backoff_recoverable(int err)
{
#ifdef _WIN32
  switch (err)
  {
  case WSAEMFILE:
  case WSAENOBUFS:
  case WSAEACCES:
    return true;
  default:
    return false;
  }
#else
  switch (err)
  {
  case EMFILE:
  case ENFILE:
  case ENOBUFS:
  case ENOMEM:
  case EACCES:
  case EPERM:
    return true;
  default:
    return false;
  }
#endif
}

void msocket_common_reset(msocket_t *self)
{
  if (self != NULL)
  {
    self->state = MSOCKET_STATE_NONE;
    self->socket_mode = MSOCKET_MODE_NONE;
    msocket_timeout_reset(self);
    adt_streambuffer_clear(&self->stream_rx_buf);
  }
}

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTIONS
//////////////////////////////////////////////////////////////////////////////

#ifdef MSOCKET_UNIT_TEST
static void lock_test_hooks(void)
{
# ifdef _WIN32
  AcquireSRWLockExclusive(&m_test_hook_lock);
# else
  MUTEX_LOCK(m_test_hook_lock);
# endif
}

static void unlock_test_hooks(void)
{
# ifdef _WIN32
  ReleaseSRWLockExclusive(&m_test_hook_lock);
# else
  MUTEX_UNLOCK(m_test_hook_lock);
# endif
}

void msocket_test_set_poll_hook(msocket_test_poll_hook_t hook)
{
  lock_test_hooks();
  m_test_poll_hook = hook;
  unlock_test_hooks();
}

void msocket_test_set_recv_hook(msocket_test_recv_hook_t hook)
{
  lock_test_hooks();
  m_test_recv_hook = hook;
  unlock_test_hooks();
}

void msocket_test_set_accept_hook(msocket_test_accept_hook_t hook)
{
  lock_test_hooks();
  m_test_accept_hook = hook;
  unlock_test_hooks();
}
#endif

static int do_poll(os_pollfd_t *fds, os_nfds_t nfds, int timeout_ms)
{
#ifdef MSOCKET_UNIT_TEST
  lock_test_hooks();
  msocket_test_poll_hook_t hook = m_test_poll_hook;
  unlock_test_hooks();
  if (hook != NULL)
  {
    return hook(fds, nfds, timeout_ms);
  }
#endif
  return OS_POLL(fds, nfds, timeout_ms);
}

static int do_recv(os_socket_t fd, char *buf, int len, int flags)
{
#ifdef MSOCKET_UNIT_TEST
  lock_test_hooks();
  msocket_test_recv_hook_t hook = m_test_recv_hook;
  unlock_test_hooks();
  if (hook != NULL)
  {
    return hook(fd, buf, len, flags);
  }
#endif
  return (int)recv(fd, buf, len, flags);
}

static os_socket_t do_accept(os_socket_t fd, struct sockaddr *addr, OS_SOCK_LEN_T *addrlen)
{
#ifdef MSOCKET_UNIT_TEST
  lock_test_hooks();
  msocket_test_accept_hook_t hook = m_test_accept_hook;
  unlock_test_hooks();
  if (hook != NULL)
  {
    return hook(fd, addr, addrlen);
  }
#endif
  return accept(fd, addr, addrlen);
}

static bool accept_error_is_immediate_retry(int err)
{
#ifdef _WIN32
  switch (err)
  {
  case WSAEINTR:
  case WSAEWOULDBLOCK:
  case WSAECONNRESET:
    return true;
  default:
    return false;
  }
#else
  switch (err)
  {
  case EINTR:
  case EAGAIN:
# if defined(EWOULDBLOCK) && (EWOULDBLOCK != EAGAIN)
  case EWOULDBLOCK:
# endif
  case ECONNABORTED:
# ifdef EPROTO
  case EPROTO:
# endif
    return true;
  default:
    return false;
  }
#endif
}

static void msocket_common_on_timeout_elapsed(msocket_t *self, uint32_t elapsed_ms)
{
  if (self != NULL && elapsed_ms > 0u)
  {
    bool trigger = false;
    uint32_t inactivity_ms = 0u;
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_ESTABLISHED)
    {
      self->inactivity_ms += elapsed_ms;
      if (self->inactivity_ms >= self->inactivity_call_ms)
      {
        while (self->inactivity_call_ms <= self->inactivity_ms)
        {
          self->inactivity_call_ms += TIMEOUT_CALL_INTERVAL_MS;
        }
        inactivity_ms = self->inactivity_ms;
        trigger = true;
      }
    }
    msocket_os_mutex_unlock(self->os);

    if (trigger && self->handler_table != NULL && self->handler_table->stream_inactivity != NULL)
    {
      self->handler_table->stream_inactivity(self->handler_arg, (void *)self, inactivity_ms);
    }
  }
}

static void msocket_timeout_reset(msocket_t *self)
{
  if (self != NULL)
  {
    self->inactivity_ms = 0u;
    self->inactivity_call_ms = TIMEOUT_CALL_INTERVAL_MS;
  }
}

static bool is_tcp_address_family(uint8_t address_family)
{
  return (address_family == MSOCKET_ADDR_INET) || (address_family == MSOCKET_ADDR_INET6);
}

static void apply_tcp_socket_options(os_socket_t sockfd, bool tcp_nodelay, const msocket_tcp_keepalive_t *keepalive)
{
  (void)msocket_os_apply_tcp_nodelay(sockfd, tcp_nodelay);
  if ((keepalive != NULL) && keepalive->enable)
  {
    (void)msocket_os_apply_tcp_keepalive(sockfd, keepalive);
  }
}

static bool is_connect_cancelled(msocket_t *self)
{
  if (self == NULL || self->os == NULL)
  {
    return false;
  }
  msocket_os_mutex_lock(self->os);
  bool const cancelled =
    self->os->connect_cancelled || (self->state == MSOCKET_STATE_CLOSING) || (self->state == MSOCKET_STATE_CLOSED);
  msocket_os_mutex_unlock(self->os);
  return cancelled;
}

static int connect_with_timeout(
  msocket_t *self, os_socket_t sockfd, const struct sockaddr *addr, OS_SOCK_LEN_T addrlen, uint32_t timeout_ms)
{
  if (is_connect_cancelled(self))
  {
#ifdef _WIN32
    OS_SOCKET_SET_LAST_ERROR(WSAEINTR);
#else
    OS_SOCKET_SET_LAST_ERROR(ECANCELED);
#endif
    return -1;
  }

  if (!msocket_os_set_nonblocking(sockfd, true))
  {
    return -1;
  }

  int rc = connect(sockfd, addr, addrlen);
  if (rc == 0)
  {
    return msocket_os_set_nonblocking(sockfd, false) ? 0 : -1;
  }

  int const err = OS_SOCKET_GET_LAST_ERROR();
#ifdef _WIN32
  bool const in_progress = (err == WSAEWOULDBLOCK) || (err == WSAEINPROGRESS);
#else
  bool const in_progress = (err == EINPROGRESS);
#endif
  if (!in_progress)
  {
    (void)msocket_os_set_nonblocking(sockfd, false);
    OS_SOCKET_SET_LAST_ERROR(err);
    return -1;
  }

  uint64_t const deadline_ms = (timeout_ms > 0u) ? (msocket_monotonic_time_ms() + (uint64_t)timeout_ms) : 0u;
  while (1)
  {
    if (is_connect_cancelled(self))
    {
      (void)msocket_os_set_nonblocking(sockfd, false);
#ifdef _WIN32
      OS_SOCKET_SET_LAST_ERROR(WSAEINTR);
#else
      OS_SOCKET_SET_LAST_ERROR(ECANCELED);
#endif
      return -1;
    }

    int wait_ms = 50;
    if (timeout_ms > 0u)
    {
      uint64_t const now_ms = msocket_monotonic_time_ms();
      if (now_ms >= deadline_ms)
      {
        (void)msocket_os_set_nonblocking(sockfd, false);
#ifdef _WIN32
        OS_SOCKET_SET_LAST_ERROR(WSAETIMEDOUT);
#else
        OS_SOCKET_SET_LAST_ERROR(ETIMEDOUT);
#endif
        return -1;
      }
      uint64_t const rem_ms = deadline_ms - now_ms;
      if (rem_ms < (uint64_t)wait_ms)
      {
        wait_ms = (int)rem_ms;
      }
    }

    os_pollfd_t pfd;
    pfd.fd = sockfd;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    int prc = OS_POLL(&pfd, 1, wait_ms);
    if (prc < 0)
    {
      if (OS_SOCKET_ERRNO_IS_INTR())
      {
        continue;
      }
      int const poll_err = OS_SOCKET_GET_LAST_ERROR();
      (void)msocket_os_set_nonblocking(sockfd, false);
      OS_SOCKET_SET_LAST_ERROR(poll_err);
      return -1;
    }
    if (prc == 0)
    {
      continue;
    }

    int so_err = 0;
    OS_SOCK_LEN_T so_len = (OS_SOCK_LEN_T)sizeof(so_err);
    if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, (char *)&so_err, &so_len) != 0)
    {
      int const opt_err = OS_SOCKET_GET_LAST_ERROR();
      (void)msocket_os_set_nonblocking(sockfd, false);
      OS_SOCKET_SET_LAST_ERROR(opt_err);
      return -1;
    }
    if (so_err != 0)
    {
      (void)msocket_os_set_nonblocking(sockfd, false);
      OS_SOCKET_SET_LAST_ERROR(so_err);
      return -1;
    }

    return msocket_os_set_nonblocking(sockfd, false) ? 0 : -1;
  }
}

static msocket_error_t connect_tcp_endpoint(msocket_t *self, const char *addr, uint16_t port,
  uint32_t connect_timeout_ms, os_socket_t *out_sockfd, char *peer_ip, size_t peer_ip_size)
{
  if (self == NULL || addr == NULL || *addr == '\0' || out_sockfd == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  *out_sockfd = OS_SOCKET_INVALID;

  /* Fast-path for numeric IPv4/IPv6 literals matching socket address_family. */
  if (self->address_family == MSOCKET_ADDR_INET6)
  {
    struct sockaddr_in6 saddr6;
    memset(&saddr6, 0, sizeof(saddr6));
    if (inet_pton(AF_INET6, addr, &(saddr6.sin6_addr)) == 1)
    {
      saddr6.sin6_family = AF_INET6;
      saddr6.sin6_port = htons(port);
      os_socket_t sockfd = socket(PF_INET6, SOCK_STREAM, IPPROTO_TCP);
      if (OS_SOCKET_IS_INVALID(sockfd))
      {
        return MSOCKET_SOCKET_ERROR;
      }
      if (connect_with_timeout(
            self, sockfd, (struct sockaddr *)&saddr6, (OS_SOCK_LEN_T)sizeof(saddr6), connect_timeout_ms) < 0)
      {
        OS_SOCKET_CLOSE(sockfd);
        return MSOCKET_SOCKET_ERROR;
      }
      if (peer_ip != NULL && peer_ip_size > 0u)
      {
        strncpy(peer_ip, addr, peer_ip_size - 1u);
        peer_ip[peer_ip_size - 1u] = '\0';
      }
      *out_sockfd = sockfd;
      return MSOCKET_NO_ERROR;
    }
  }
  else
  {
    struct sockaddr_in saddr;
    memset(&saddr, 0, sizeof(saddr));
    if (inet_pton(AF_INET, addr, &(saddr.sin_addr)) == 1)
    {
      saddr.sin_family = AF_INET;
      saddr.sin_port = htons(port);
      os_socket_t sockfd = socket(PF_INET, SOCK_STREAM, IPPROTO_TCP);
      if (OS_SOCKET_IS_INVALID(sockfd))
      {
        return MSOCKET_SOCKET_ERROR;
      }
      if (connect_with_timeout(
            self, sockfd, (struct sockaddr *)&saddr, (OS_SOCK_LEN_T)sizeof(saddr), connect_timeout_ms) < 0)
      {
        OS_SOCKET_CLOSE(sockfd);
        return MSOCKET_SOCKET_ERROR;
      }
      if (peer_ip != NULL && peer_ip_size > 0u)
      {
        strncpy(peer_ip, addr, peer_ip_size - 1u);
        peer_ip[peer_ip_size - 1u] = '\0';
      }
      *out_sockfd = sockfd;
      return MSOCKET_NO_ERROR;
    }
  }

  /* Hostname resolution via getaddrinfo() constrained to socket address_family. */
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = (self->address_family == MSOCKET_ADDR_INET6) ? AF_INET6 : AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;

  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%u", (unsigned int)port);

  struct addrinfo *res = NULL;
  if (getaddrinfo(addr, port_str, &hints, &res) != 0 || res == NULL)
  {
    return MSOCKET_SOCKET_ERROR;
  }

  uint64_t const deadline_ms =
    (connect_timeout_ms > 0u) ? (msocket_monotonic_time_ms() + (uint64_t)connect_timeout_ms) : 0u;
  os_socket_t connected_fd = OS_SOCKET_INVALID;

  for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next)
  {
    if (is_connect_cancelled(self))
    {
      break;
    }
    uint32_t attempt_timeout_ms = 0u;
    if (connect_timeout_ms > 0u)
    {
      uint64_t const now_ms = msocket_monotonic_time_ms();
      if (now_ms >= deadline_ms)
      {
        break;
      }
      uint64_t const rem_ms = deadline_ms - now_ms;
      attempt_timeout_ms = (rem_ms > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)rem_ms;
    }

    os_socket_t sockfd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (OS_SOCKET_IS_INVALID(sockfd))
    {
      continue;
    }
    if (connect_with_timeout(self, sockfd, ai->ai_addr, (OS_SOCK_LEN_T)ai->ai_addrlen, attempt_timeout_ms) == 0)
    {
      connected_fd = sockfd;
      if (peer_ip != NULL && peer_ip_size > 0u)
      {
        peer_ip[0] = '\0';
        if (ai->ai_family == AF_INET)
        {
          struct sockaddr_in const *in4 = (struct sockaddr_in const *)ai->ai_addr;
          (void)inet_ntop(AF_INET, &in4->sin_addr, peer_ip, (OS_SOCK_LEN_T)peer_ip_size);
        }
        else if (ai->ai_family == AF_INET6)
        {
          struct sockaddr_in6 const *in6 = (struct sockaddr_in6 const *)ai->ai_addr;
          (void)inet_ntop(AF_INET6, &in6->sin6_addr, peer_ip, (OS_SOCK_LEN_T)peer_ip_size);
        }
      }
      break;
    }
    OS_SOCKET_CLOSE(sockfd);
  }

  freeaddrinfo(res);
  if (OS_SOCKET_IS_INVALID(connected_fd))
  {
    return MSOCKET_SOCKET_ERROR;
  }
  *out_sockfd = connected_fd;
  return MSOCKET_NO_ERROR;
}

static bool prepare_rx_read_window(msocket_t *self, uint8_t **buf_out, uint32_t *read_len_out)
{
  uint32_t const max_rx = msocket_get_max_rx_buffer_size(self);
  uint32_t req_bytes = (uint32_t)MSG_BUF_SIZE;
  uint32_t remaining_cap = 0u;

  if (max_rx > 0u)
  {
    uint32_t const buffered = adt_streambuffer_size(&self->stream_rx_buf);
    if (buffered >= max_rx)
    {
      return false;
    }
    remaining_cap = max_rx - buffered;
    if (remaining_cap < req_bytes)
    {
      req_bytes = remaining_cap;
    }
  }

  uint32_t avail_bytes = 0u;
  uint8_t *buf = adt_streambuffer_write_begin(&self->stream_rx_buf, req_bytes, &avail_bytes);
  if (buf == NULL || avail_bytes == 0u)
  {
    return false;
  }
  if ((max_rx > 0u) && (avail_bytes > remaining_cap))
  {
    avail_bytes = remaining_cap;
  }
  *buf_out = buf;
  *read_len_out = avail_bytes;
  return true;
}

static void destroy_or_delete_child(msocket_t *child, bool placement_new)
{
  if (child != NULL)
  {
    if (placement_new)
    {
      msocket_destroy(child);
    }
    else
    {
      msocket_delete(child);
    }
  }
}

static bool io_read_dgram(msocket_t *self)
{
  char peer_addr[MSOCKET_ADDRSTRLEN];
  uint16_t peer_port = 0;
  int rc;
  uint32_t avail_bytes = 0u;
  uint8_t *buf = adt_streambuffer_write_begin(&self->stream_rx_buf, MSG_BUF_SIZE, &avail_bytes);
  if (buf == NULL)
  {
    return false;
  }

  if (self->address_family == MSOCKET_ADDR_INET6)
  {
    struct sockaddr_in6 sock_addr6;
    OS_SOCK_LEN_T len = (OS_SOCK_LEN_T)sizeof(sock_addr6);
    memset(&sock_addr6, 0, sizeof(sock_addr6));
    rc = (int)recvfrom(self->os->udp_sockfd, (char *)buf, avail_bytes, 0, (struct sockaddr *)&sock_addr6, &len);
    if (rc >= 0)
    {
      peer_port = ntohs(sock_addr6.sin6_port);
      inet_ntop(AF_INET6, &(sock_addr6.sin6_addr), peer_addr, MSOCKET_ADDRSTRLEN);
    }
  }
  else
  {
    struct sockaddr_in sock_addr4;
    OS_SOCK_LEN_T len = (OS_SOCK_LEN_T)sizeof(sock_addr4);
    memset(&sock_addr4, 0, sizeof(sock_addr4));
    rc = (int)recvfrom(self->os->udp_sockfd, (char *)buf, avail_bytes, 0, (struct sockaddr *)&sock_addr4, &len);
    if (rc >= 0)
    {
      peer_port = ntohs(sock_addr4.sin_port);
      inet_ntop(AF_INET, &(sock_addr4.sin_addr), peer_addr, MSOCKET_ADDRSTRLEN);
    }
  }

  if (rc >= 0)
  {
    msocket_os_mutex_lock(self->os);
    msocket_timeout_reset(self);
    msocket_os_mutex_unlock(self->os);
    msocket_common_on_udp_msg(self, peer_addr, peer_port, buf, (uint32_t)rc);
  }
  return true;
}

static bool io_read_stream(msocket_t *self)
{
  uint8_t *buf = NULL;
  uint32_t read_len = 0u;
  if (!prepare_rx_read_window(self, &buf, &read_len))
  {
    return false;
  }
  int rc;
#if defined(MSOCKET_ENABLE_TLS)
  if (self->tls != NULL)
  {
    rc = msocket_tls_read(self->tls, buf, read_len);
    if (rc == MSOCKET_TLS_READ_WANT_READ)
    {
      return true;
    }
  }
  else
#endif
  {
    rc = do_recv(self->os->tcp_sockfd, (char *)buf, (int)read_len, 0);
    if ((rc < 0) && OS_SOCKET_ERRNO_IS_INTR())
    {
      return true;
    }
  }
  if (rc > 0)
  {
    msocket_os_mutex_lock(self->os);
    msocket_timeout_reset(self);
    msocket_os_mutex_unlock(self->os);
    if (adt_streambuffer_write_commit(&self->stream_rx_buf, (uint32_t)rc) != ADT_NO_ERROR)
    {
      return false;
    }
    if (msocket_common_process_stream_data(self) != MSOCKET_NO_ERROR)
    {
      return false;
    }
    if (msocket_state(self) == MSOCKET_STATE_CLOSING)
    {
      return false;
    }
#if defined(MSOCKET_ENABLE_TLS)
    while (self->tls != NULL && msocket_tls_has_pending(self->tls))
    {
      if (!prepare_rx_read_window(self, &buf, &read_len))
      {
        return false;
      }
      rc = msocket_tls_read(self->tls, buf, read_len);
      if (rc == MSOCKET_TLS_READ_WANT_READ)
      {
        return true;
      }
      if (rc > 0)
      {
        msocket_os_mutex_lock(self->os);
        msocket_timeout_reset(self);
        msocket_os_mutex_unlock(self->os);
        if (adt_streambuffer_write_commit(&self->stream_rx_buf, (uint32_t)rc) != ADT_NO_ERROR)
        {
          return false;
        }
        if (msocket_common_process_stream_data(self) != MSOCKET_NO_ERROR)
        {
          return false;
        }
        if (msocket_state(self) == MSOCKET_STATE_CLOSING)
        {
          return false;
        }
      }
      else
      {
        return false;
      }
    }
#endif
  }
  else
  {
    return false;
  }
  return true;
}

static void io_task(void *arg)
{
  msocket_t *self = (msocket_t *)arg;
  if (self == NULL || self->os == NULL)
  {
    return;
  }

  bool notify_connected = false;
  msocket_os_mutex_lock(self->os);
  if (self->os->new_connection)
  {
    self->os->new_connection = false;
    notify_connected = true;
  }
  msocket_os_mutex_unlock(self->os);

#if defined(MSOCKET_ENABLE_TLS)
  if (self->tls != NULL)
  {
    msocket_error_t tls_err = msocket_tls_handshake(self->tls);
    if (tls_err != MSOCKET_NO_ERROR)
    {
      goto io_task_exit;
    }
  }
#endif

  if (notify_connected)
  {
    msocket_common_on_connected(self);
    if (msocket_state(self) == MSOCKET_STATE_CLOSING)
    {
      goto io_task_exit;
    }
  }

  uint64_t last_tick_ms = msocket_monotonic_time_ms();
  uint64_t next_tick_ms = last_tick_ms + (uint64_t)TIMEOUT_STEP_MS;

  while (1)
  {
#if defined(MSOCKET_ENABLE_TLS)
    if (self->tls != NULL && msocket_tls_has_pending(self->tls))
    {
      if (!io_read_stream(self))
      {
        break;
      }
      last_tick_ms = msocket_monotonic_time_ms();
      next_tick_ms = last_tick_ms + (uint64_t)TIMEOUT_STEP_MS;
    }
#endif
    os_pollfd_t pfd;
    bool is_dgram = false;

    if ((self->socket_mode & MSOCKET_MODE_DGRAM) && OS_SOCKET_IS_VALID(self->os->udp_sockfd))
    {
      pfd.fd = self->os->udp_sockfd;
      is_dgram = true;
    }
    else if ((self->socket_mode & MSOCKET_MODE_STREAM) && OS_SOCKET_IS_VALID(self->os->tcp_sockfd))
    {
      pfd.fd = self->os->tcp_sockfd;
    }
    else
    {
      break;
    }
    pfd.events = POLLIN;
    pfd.revents = 0;

    uint64_t now_ms = msocket_monotonic_time_ms();
    int poll_timeout_ms = (now_ms < next_tick_ms) ? (int)(next_tick_ms - now_ms) : 0;

    int activity = do_poll(&pfd, 1, poll_timeout_ms);
    if (activity > 0)
    {
      if ((pfd.revents & POLLNVAL) != 0)
      {
        break;
      }
      if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0)
      {
        if (is_dgram)
        {
          if (!io_read_dgram(self))
          {
            break;
          }
        }
        else
        {
          if (!io_read_stream(self))
          {
            break;
          }
        }
        last_tick_ms = msocket_monotonic_time_ms();
        next_tick_ms = last_tick_ms + (uint64_t)TIMEOUT_STEP_MS;
      }
    }
    else if (activity == 0 || OS_SOCKET_ERRNO_IS_INTR())
    {
      if (msocket_state(self) == MSOCKET_STATE_CLOSING)
      {
        break;
      }
      now_ms = msocket_monotonic_time_ms();
      if (now_ms >= next_tick_ms)
      {
        uint32_t elapsed_ms = (uint32_t)(now_ms - last_tick_ms);
        last_tick_ms = now_ms;
        next_tick_ms = now_ms + (uint64_t)TIMEOUT_STEP_MS;
        msocket_common_on_timeout_elapsed(self, elapsed_ms);
        if (msocket_state(self) == MSOCKET_STATE_CLOSING)
        {
          break;
        }
      }
    }
    else
    {
      break;
    }
  }

io_task_exit:
  if ((self->socket_mode & MSOCKET_MODE_STREAM) != 0u)
  {
    msocket_common_on_disconnected(self);
  }
  {
    msocket_server_t *server = NULL;
    msocket_os_mutex_lock(self->os);
    if (OS_SOCKET_IS_VALID(self->os->tcp_sockfd))
    {
      OS_SOCKET_SHUTDOWN(self->os->tcp_sockfd);
    }
    self->state = MSOCKET_STATE_CLOSING;
    server = self->server;
    self->server = NULL;
    msocket_os_mutex_unlock(self->os);

    if (server != NULL)
    {
      msocket_server_reap_connection(server, (void *)self);
    }
  }
}

//////////////////////////////////////////////////////////////////////////////
// ENDPOINT PARSING
//////////////////////////////////////////////////////////////////////////////

static bool verify_ipv4_address(const char *p_begin, const char *p_end)
{
  if ((p_begin == NULL) || (p_end == NULL) || (p_begin >= p_end))
  {
    return false;
  }
  const char *p_next = p_begin;
  int number_base = 10;
  int number_in_group = 0;
  int group_length = 0;
  int group_count = 1;

  while (p_next < p_end)
  {
    char c = *p_next++;
    if (c == '.')
    {
      if (group_length > 0)
      {
        ++group_count;
        number_in_group = 0;
        group_length = 0;
      }
      else
      {
        return false;
      }
    }
    else if (c >= '0' && c <= '9')
    {
      group_length++;
      number_in_group = number_in_group * number_base + (c - '0');
      if (number_in_group > 255)
      {
        return false;
      }
    }
    else
    {
      return false;
    }
  }
  return (group_count == 4 && group_length > 0);
}

static bool verify_name(const char *p_begin, const char *p_end)
{
  if ((p_begin == NULL) || (p_end == NULL) || (p_begin > p_end))
  {
    return false;
  }
  if (p_begin == p_end)
  {
    return true;
  }
  bool first = true;
  const char *p_next = p_begin;
  while (p_next < p_end)
  {
    char c = *p_next++;
    if (first)
    {
      first = false;
      if ((c != '.') && (c != '_') && (c != '-') && (c != '~') && !isalpha((unsigned char)c))
      {
        return false;
      }
    }
    else
    {
      if ((c != '.') && (c != '_') && (c != '-') && (c != '~') && !isalnum((unsigned char)c))
      {
        return false;
      }
    }
  }
  return true;
}

static bool parse_u32_decimal(const char *begin, const char *end, uint32_t *out_val)
{
  if (begin == NULL || end == NULL || begin >= end || out_val == NULL)
  {
    return false;
  }
  uint64_t acc = 0u;
  for (const char *p = begin; p < end; ++p)
  {
    if (*p < '0' || *p > '9')
    {
      return false;
    }
    acc = (acc * 10u) + (uint64_t)(*p - '0');
    if (acc > (uint64_t)UINT32_MAX)
    {
      return false;
    }
  }
  *out_val = (uint32_t)acc;
  return true;
}

msocket_error_t msocket_parse_vsock_endpoint(const char *text, uint32_t *cid, uint32_t *port)
{
  if (text == NULL || cid == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (port != NULL)
  {
    *port = 0u;
  }

  const char *body = text;
  if (strncmp(body, "vsock://", 8u) == 0)
  {
    body += 8u;
  }
  if (*body == '\0')
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  const char *colon = strchr(body, ':');
  const char *cid_end = (colon != NULL) ? colon : (body + strlen(body));
  size_t const cid_len = (size_t)(cid_end - body);
  if (cid_len == 0u)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  uint32_t parsed_cid = 0u;
  if (cid_len == 3u && strncmp(body, "any", 3u) == 0)
  {
    parsed_cid = MSOCKET_VMADDR_CID_ANY;
  }
  else if (cid_len == 4u && strncmp(body, "host", 4u) == 0)
  {
    parsed_cid = MSOCKET_VMADDR_CID_HOST;
  }
  else if (cid_len == 5u && strncmp(body, "local", 5u) == 0)
  {
    parsed_cid = MSOCKET_VMADDR_CID_LOCAL;
  }
  else if (cid_len == 10u && strncmp(body, "hypervisor", 10u) == 0)
  {
    parsed_cid = MSOCKET_VMADDR_CID_HYPERVISOR;
  }
  else if (!parse_u32_decimal(body, cid_end, &parsed_cid))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  uint32_t parsed_port = 0u;
  if (colon != NULL)
  {
    const char *port_begin = colon + 1;
    const char *port_end = port_begin + strlen(port_begin);
    if (!parse_u32_decimal(port_begin, port_end, &parsed_port) || parsed_port == 0u)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
  }

  *cid = parsed_cid;
  if (port != NULL)
  {
    *port = parsed_port;
  }
  return MSOCKET_NO_ERROR;
}

msocket_endpoint_type_t msocket_parse_endpoint(const char *text, adt_str_t **address, uint16_t *port)
{
  if (text == NULL || address == NULL)
  {
    if (port != NULL)
    {
      *port = 0;
    }
    return MSOCKET_ENDPOINT_ERROR;
  }

  *address = NULL;
  if (port != NULL)
  {
    *port = 0;
  }

  if (*text == '\0')
  {
    return MSOCKET_ENDPOINT_ERROR;
  }

  msocket_endpoint_type_t retval = MSOCKET_ENDPOINT_UNKNOWN;
  adt_str_t *parsed_address = NULL;
  unsigned long parsed_port = 0;

   /* 0. VSOCK URI: e.g. vsock://2:5000, vsock://host:5000, vsock://local */
  if (strncmp(text, "vsock://", 8u) == 0)
  {
    uint32_t vsock_cid = 0u;
    uint32_t vsock_port = 0u;
    if (msocket_parse_vsock_endpoint(text, &vsock_cid, &vsock_port) != MSOCKET_NO_ERROR || vsock_port > 65535u)
    {
      return MSOCKET_ENDPOINT_ERROR;
    }
    const char *cid_begin = text + 8u;
    const char *colon = strchr(cid_begin, ':');
    const char *cid_end = (colon != NULL) ? colon : (cid_begin + strlen(cid_begin));
    parsed_address = adt_str_new_bstr((const uint8_t *)cid_begin, (const uint8_t *)cid_end);
    if (parsed_address == NULL)
    {
      return MSOCKET_ENDPOINT_ERROR;
    }
    parsed_port = (unsigned long)vsock_port;
    retval = MSOCKET_ENDPOINT_VSOCK;
  }
   /* 1. Bracketed IPv6: e.g. [::1]:5000 or [::1] */
  else if (*text == '[')
  {
    const char *closing_bracket = strchr(text, ']');
    if (closing_bracket == NULL)
    {
      return MSOCKET_ENDPOINT_ERROR;
    }
    size_t ip_len = (size_t)(closing_bracket - (text + 1));
    if (ip_len == 0 || ip_len >= MSOCKET_ADDRSTRLEN)
    {
      return MSOCKET_ENDPOINT_ERROR;
    }
    char ip_buf[MSOCKET_ADDRSTRLEN];
    memcpy(ip_buf, text + 1, ip_len);
    ip_buf[ip_len] = '\0';

    struct in6_addr sin6_addr;
    memset(&sin6_addr, 0, sizeof(sin6_addr));
    if (inet_pton(AF_INET6, ip_buf, &sin6_addr) != 1)
    {
      return MSOCKET_ENDPOINT_ERROR;
    }

    const char *after = closing_bracket + 1;
    if (*after == '\0')
    {
      parsed_port = 0;
    }
    else if (*after == ':')
    {
      after++;
      if (*after == '\0')
      {
        return MSOCKET_ENDPOINT_ERROR;
      }
      char *endptr = NULL;
      parsed_port = strtoul(after, &endptr, 10);
      if (endptr == after || *endptr != '\0' || parsed_port > 65535)
      {
        return MSOCKET_ENDPOINT_ERROR;
      }
    }
    else
    {
      return MSOCKET_ENDPOINT_ERROR;
    }

    parsed_address = adt_str_new_cstr(ip_buf);
    if (parsed_address == NULL)
    {
      return MSOCKET_ENDPOINT_ERROR;
    }
    retval = MSOCKET_ENDPOINT_IPV6;
  }
   /* 2. UNIX socket or file path */
  else if (strchr(text, '/') != NULL || strchr(text, '\\') != NULL)
  {
    parsed_address = adt_str_new_cstr(text);
    if (parsed_address == NULL)
    {
      return MSOCKET_ENDPOINT_ERROR;
    }
    parsed_port = 0;
    retval = MSOCKET_ENDPOINT_FILE;
  }
  else
  {
      /* Count colons to distinguish bare IPv6 from hostname/IPv4 with optional port */
    int colon_count = 0;
    for (const char *p = text; *p != '\0'; p++)
    {
      if (*p == ':')
      {
        colon_count++;
      }
    }

    if (colon_count >= 2)
    {
         /* Bare IPv6 without brackets. Cannot have port. */
      struct in6_addr sin6_addr;
      memset(&sin6_addr, 0, sizeof(sin6_addr));
      if (inet_pton(AF_INET6, text, &sin6_addr) == 1)
      {
        parsed_address = adt_str_new_cstr(text);
        if (parsed_address == NULL)
        {
          return MSOCKET_ENDPOINT_ERROR;
        }
        parsed_port = 0;
        retval = MSOCKET_ENDPOINT_IPV6;
      }
      else
      {
        return MSOCKET_ENDPOINT_ERROR;
      }
    }
    else
    {
      const char *port_begin = NULL;
      if (colon_count == 1)
      {
        port_begin = strchr(text, ':');
        const char *port_str = port_begin + 1;
        if (*port_str == '\0')
        {
          return MSOCKET_ENDPOINT_ERROR;
        }
        char *parse_end = NULL;
        parsed_port = strtoul(port_str, &parse_end, 10);
        if (parse_end == port_str || *parse_end != '\0' || parsed_port > 65535)
        {
          return MSOCKET_ENDPOINT_ERROR;
        }
      }
      else
      {
        port_begin = text + strlen(text);
        parsed_port = 0;
      }

      if (verify_ipv4_address(text, port_begin))
      {
        parsed_address = adt_str_new_bstr((const uint8_t *)text, (const uint8_t *)port_begin);
        if (parsed_address == NULL)
        {
          return MSOCKET_ENDPOINT_ERROR;
        }
        retval = MSOCKET_ENDPOINT_IPV4;
      }
      else if (verify_name(text, port_begin))
      {
        parsed_address = adt_str_new_bstr((const uint8_t *)text, (const uint8_t *)port_begin);
        if (parsed_address == NULL)
        {
          return MSOCKET_ENDPOINT_ERROR;
        }
        retval = MSOCKET_ENDPOINT_NAME;
      }
      else
      {
        return MSOCKET_ENDPOINT_ERROR;
      }
    }
  }

  if (retval != MSOCKET_ENDPOINT_ERROR && retval != MSOCKET_ENDPOINT_UNKNOWN)
  {
    *address = parsed_address;
    if (port != NULL)
    {
      *port = (uint16_t)parsed_port;
    }
  }
  else
  {
    if (parsed_address != NULL)
    {
      adt_str_delete(parsed_address);
    }
    *address = NULL;
    if (port != NULL)
    {
      *port = 0;
    }
  }

  return retval;
}

void msocket_set_tls(msocket_t *self, struct msocket_tls_tag *tls)
{
  if (self != NULL)
  {
    self->tls = tls;
  }
}

struct msocket_tls_tag *msocket_get_tls(const msocket_t *self) { return (self != NULL) ? self->tls : NULL; }

msocket_error_t msocket_connect_tls(
  msocket_t *self, const char *addr, uint16_t port, const struct msocket_tls_config_tag *tls_config)
{
#if defined(MSOCKET_ENABLE_TLS)
  if (self == NULL || addr == NULL || *addr == '\0' || tls_config == NULL || self->handler_table == NULL ||
    self->os == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  msocket_os_mutex_lock(self->os);
  if ((self->socket_mode & MSOCKET_MODE_STREAM) != 0)
  {
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->os->connect_cancelled || self->state == MSOCKET_STATE_CLOSING || self->state == MSOCKET_STATE_CLOSED)
  {
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }
  self->state = MSOCKET_STATE_PENDING;
  uint32_t const connect_timeout_ms = self->connect_timeout_ms;
  msocket_os_mutex_unlock(self->os);

  msocket_tls_client_t *cli = msocket_tls_client_new(tls_config);
  if (cli == NULL)
  {
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_TLS_ERROR;
  }

  os_socket_t sockfd = OS_SOCKET_INVALID;
  char peer_ip[MSOCKET_ADDRSTRLEN];
  peer_ip[0] = '\0';
  msocket_error_t conn_rc =
    connect_tcp_endpoint(self, addr, port, connect_timeout_ms, &sockfd, peer_ip, sizeof(peer_ip));
  if (conn_rc != MSOCKET_NO_ERROR)
  {
    msocket_tls_client_delete(cli);
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return conn_rc;
  }

  msocket_os_set_cloexec(sockfd);
  msocket_tls_t *tls = msocket_tls_client_attach(cli, sockfd, addr);
  if (tls == NULL)
  {
    OS_SOCKET_CLOSE(sockfd);
    msocket_tls_client_delete(cli);
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_TLS_ERROR;
  }

  msocket_error_t const finish_rc =
    msocket_common_finish_stream_connect(self, sockfd, (peer_ip[0] != '\0') ? peer_ip : addr, port, tls, true);
  if (finish_rc != MSOCKET_NO_ERROR)
  {
    msocket_tls_delete(tls);
    OS_SOCKET_CLOSE(sockfd);
    return finish_rc;
  }
  return MSOCKET_NO_ERROR;
#else
  (void)self;
  (void)addr;
  (void)port;
  (void)tls_config;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
#endif
}
