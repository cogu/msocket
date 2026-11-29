/*****************************************************************************
 * \file:    msocket_windows.c
 * \author:  Conny Gustafsson
 * \date:    2026-09-10
 * \brief:   Windows platform-specific threading, sync, and lifecycle management
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "msocket.h"
#include "msocket_internal.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//////////////////////////////////////////////////////////////////////////////
// PRIVATE CONSTANTS AND DATA TYPES
//////////////////////////////////////////////////////////////////////////////
struct msocket_thread_t
{
  HANDLE thread;
  unsigned int thread_id;
  void (*func)(void *arg);
  void *arg;
};

struct msocket_sem_t
{
  HANDLE sem;
};

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////
static unsigned __stdcall thread_runner(void *arg);

//////////////////////////////////////////////////////////////////////////////
// PLATFORM LIFECYCLE
//////////////////////////////////////////////////////////////////////////////
static int wsa_ref_count = 0;

void msocket_os_init(void)
{
  if (wsa_ref_count++ == 0)
  {
    WSADATA wsa_data;
    int const result = WSAStartup(MAKEWORD(2, 2), &wsa_data);
    if (result != 0)
    {
      wsa_ref_count--;
    }
  }
}

void msocket_os_cleanup(void)
{
  if (--wsa_ref_count == 0)
  {
    WSACleanup();
  }
}

uint64_t msocket_monotonic_time_ms(void) { return (uint64_t)GetTickCount64(); }

//////////////////////////////////////////////////////////////////////////////
// PLATFORM THREADING & SYNC
//////////////////////////////////////////////////////////////////////////////

msocket_thread_t *msocket_thread_create(void (*func)(void *arg), void *arg)
{
  msocket_thread_t *thread = (msocket_thread_t *)malloc(sizeof(msocket_thread_t));
  if (thread == NULL)
  {
    return NULL;
  }
  thread->func = func;
  thread->arg = arg;

  thread->thread = (HANDLE)_beginthreadex(NULL, 0u, thread_runner, thread, 0u, &thread->thread_id);
  if (thread->thread == NULL)
  {
    free(thread);
    return NULL;
  }
  return thread;
}

void msocket_thread_join(msocket_thread_t *thread)
{
  if (thread != NULL && thread->thread != NULL)
  {
    WaitForSingleObject(thread->thread, INFINITE);
  }
}

void msocket_thread_delete(msocket_thread_t *thread)
{
  if (thread != NULL)
  {
    if (thread->thread != NULL)
    {
      CloseHandle(thread->thread);
    }
    free(thread);
  }
}

bool msocket_thread_is_current(msocket_thread_t *thread)
{
  if (thread == NULL)
  {
    return false;
  }
  return GetCurrentThreadId() == thread->thread_id;
}

static unsigned __stdcall thread_runner(void *arg)
{
  msocket_thread_t *thread = (msocket_thread_t *)arg;
  if (thread != NULL && thread->func != NULL)
  {
    thread->func(thread->arg);
  }
  return 0;
}

msocket_sem_t *msocket_sem_new(uint32_t initial_count)
{
  msocket_sem_t *sem = (msocket_sem_t *)malloc(sizeof(msocket_sem_t));
  if (sem != NULL)
  {
    sem->sem = CreateSemaphore(NULL, (LONG)initial_count, 1000, NULL);
  }
  return sem;
}

void msocket_sem_delete(msocket_sem_t *sem)
{
  if (sem != NULL)
  {
    if (sem->sem != NULL)
    {
      CloseHandle(sem->sem);
    }
    free(sem);
  }
}

void msocket_sem_post(msocket_sem_t *sem)
{
  if (sem != NULL && sem->sem != NULL)
  {
    ReleaseSemaphore(sem->sem, 1, NULL);
  }
}

int8_t msocket_sem_test(msocket_sem_t *sem)
{
  if (sem == NULL || sem->sem == NULL)
  {
    return -1;
  }
  DWORD rc = WaitForSingleObject(sem->sem, 0u);
  if (rc == WAIT_OBJECT_0)
  {
    return 1;
  }
  if (rc == WAIT_TIMEOUT)
  {
    return 0;
  }
  return -1;
}

//////////////////////////////////////////////////////////////////////////////
// UNIX DOMAIN SOCKETS (WINDOWS STUBS)
//////////////////////////////////////////////////////////////////////////////

msocket_error_t msocket_os_unix_listen(msocket_t *self, const char *socket_path)
{
  (void)self;
  (void)socket_path;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
}

msocket_error_t msocket_os_unix_listen_fd(msocket_t *self, int fd)
{
  (void)self;
  (void)fd;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
}

msocket_error_t msocket_os_unix_connect(msocket_t *self, const char *socket_path)
{
  (void)self;
  (void)socket_path;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
}

msocket_error_t msocket_os_get_peer_credentials(const msocket_t *self, msocket_credentials_t *credentials)
{
  (void)self;
  (void)credentials;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
}

//////////////////////////////////////////////////////////////////////////////
// VSOCK (WINDOWS STUBS)
//////////////////////////////////////////////////////////////////////////////

msocket_error_t msocket_os_vsock_listen(msocket_t *self, uint32_t cid, uint32_t port)
{
  (void)self;
  (void)cid;
  (void)port;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
}

msocket_error_t msocket_os_vsock_connect(msocket_t *self, uint32_t cid, uint32_t port)
{
  (void)self;
  (void)cid;
  (void)port;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
}

//////////////////////////////////////////////////////////////////////////////
// TCP SOCKET OPTIONS
//////////////////////////////////////////////////////////////////////////////

msocket_error_t msocket_os_apply_tcp_nodelay(os_socket_t sockfd, bool enable)
{
  if (OS_SOCKET_IS_INVALID(sockfd))
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  BOOL flag = enable ? TRUE : FALSE;
  if (setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, OS_SOCKOPT_CAST(&flag), sizeof(flag)) != 0)
  {
    return MSOCKET_SOCKET_ERROR;
  }
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_os_apply_tcp_keepalive(os_socket_t sockfd, const msocket_tcp_keepalive_t *config)
{
  if (OS_SOCKET_IS_INVALID(sockfd) || config == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  BOOL enable = config->enable ? TRUE : FALSE;
  if (setsockopt(sockfd, SOL_SOCKET, SO_KEEPALIVE, OS_SOCKOPT_CAST(&enable), sizeof(enable)) != 0)
  {
    return MSOCKET_SOCKET_ERROR;
  }
  if (!config->enable)
  {
    return MSOCKET_NO_ERROR;
  }
  if ((config->idle_s > 0u) || (config->interval_s > 0u))
  {
    if ((config->idle_s > (UINT32_MAX / 1000u)) || (config->interval_s > (UINT32_MAX / 1000u)))
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    struct tcp_keepalive ka;
    DWORD bytes_returned = 0;
    ka.onoff = 1u;
    ka.keepalivetime = (config->idle_s > 0u) ? (config->idle_s * 1000u) : 7200000u;
    ka.keepaliveinterval = (config->interval_s > 0u) ? (config->interval_s * 1000u) : 1000u;
    if (WSAIoctl(sockfd, SIO_KEEPALIVE_VALS, &ka, sizeof(ka), NULL, 0, &bytes_returned, NULL, NULL) != 0)
    {
      return MSOCKET_SOCKET_ERROR;
    }
  }
#if defined(TCP_KEEPCNT)
  if (config->count > 0u)
  {
    if (config->count > (uint32_t)INT_MAX)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    DWORD count = (DWORD)config->count;
    if (setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPCNT, OS_SOCKOPT_CAST(&count), sizeof(count)) != 0)
    {
      return MSOCKET_SOCKET_ERROR;
    }
  }
#endif
  return MSOCKET_NO_ERROR;
}

void msocket_os_set_cloexec(os_socket_t fd) { (void)fd; }

bool msocket_os_set_nonblocking(os_socket_t fd, bool nonblocking)
{
  if (OS_SOCKET_IS_INVALID(fd))
  {
    return false;
  }
  u_long mode = nonblocking ? 1UL : 0UL;
  return ioctlsocket(fd, FIONBIO, &mode) == 0;
}
