/*****************************************************************************
 * \file:    msocket_posix.c
 * \author:  Conny Gustafsson
 * \date:    2026-09-10
 * \brief:   POSIX platform-specific threading, sync, and UNIX domain sockets
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

#ifndef _GNU_SOURCE
# define _GNU_SOURCE
#endif

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "msocket.h"
#include "msocket_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

//////////////////////////////////////////////////////////////////////////////
// PRIVATE CONSTANTS AND DATA TYPES
//////////////////////////////////////////////////////////////////////////////
struct msocket_thread_t
{
  pthread_t thread;
  void (*func)(void *arg);
  void *arg;
};

struct msocket_sem_t
{
  sem_t sem;
};

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////
static void *thread_runner(void *arg);

//////////////////////////////////////////////////////////////////////////////
// PLATFORM LIFECYCLE
//////////////////////////////////////////////////////////////////////////////
void msocket_os_init(void) {}

void msocket_os_cleanup(void) {}

uint64_t msocket_monotonic_time_ms(void)
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
  {
    return 0u;
  }
  return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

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

  if (pthread_create(&thread->thread, NULL, thread_runner, thread) != 0)
  {
    free(thread);
    return NULL;
  }
  return thread;
}

void msocket_thread_join(msocket_thread_t *thread)
{
  if (thread != NULL)
  {
    pthread_join(thread->thread, NULL);
  }
}

void msocket_thread_delete(msocket_thread_t *thread)
{
  if (thread != NULL)
  {
    free(thread);
  }
}

bool msocket_thread_is_current(msocket_thread_t *thread)
{
  if (thread == NULL)
  {
    return false;
  }
  return pthread_equal(pthread_self(), thread->thread) != 0;
}

static void *thread_runner(void *arg)
{
  msocket_thread_t *thread = (msocket_thread_t *)arg;
  if (thread != NULL && thread->func != NULL)
  {
    thread->func(thread->arg);
  }
  return NULL;
}

msocket_sem_t *msocket_sem_new(uint32_t initial_count)
{
  msocket_sem_t *sem = (msocket_sem_t *)malloc(sizeof(msocket_sem_t));
  if (sem != NULL)
  {
    sem_init(&sem->sem, 0, (unsigned int)initial_count);
  }
  return sem;
}

void msocket_sem_delete(msocket_sem_t *sem)
{
  if (sem != NULL)
  {
    sem_destroy(&sem->sem);
    free(sem);
  }
}

void msocket_sem_post(msocket_sem_t *sem)
{
  if (sem != NULL)
  {
    sem_post(&sem->sem);
  }
}

int8_t msocket_sem_test(msocket_sem_t *sem)
{
  if (sem == NULL)
  {
    return -1;
  }
  int rc = sem_trywait(&sem->sem);
  if (rc < 0)
  {
    if (errno == EAGAIN)
    {
      return 0;
    }
    return -1;
  }
  return 1;
}

//////////////////////////////////////////////////////////////////////////////
// UNIX DOMAIN SOCKETS
//////////////////////////////////////////////////////////////////////////////

msocket_error_t msocket_os_unix_listen(msocket_t *self, const char *socket_path)
{
  struct sockaddr_un saddr;
  int one = 1;
  int sockunix;
  int rc;

  memset(&saddr, 0, sizeof(saddr));
  saddr.sun_family = AF_UNIX;
  socklen_t addr_len = (socklen_t)sizeof(saddr);
  if (*socket_path == '\0')
  {
    size_t name_len = strlen(socket_path + 1);
    if ((name_len == 0u) || (name_len > (sizeof(saddr.sun_path) - 1u)))
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    saddr.sun_path[0] = '\0';
    memcpy(saddr.sun_path + 1, socket_path + 1, name_len);
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + name_len);
  }
  else
  {
    size_t path_len = strlen(socket_path);
    if (path_len >= sizeof(saddr.sun_path))
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    memcpy(saddr.sun_path, socket_path, path_len + 1u);
    unlink(socket_path);
  }

  sockunix = socket(PF_LOCAL, SOCK_STREAM, 0);
  if (sockunix < 0)
  {
    return MSOCKET_SOCKET_ERROR;
  }
  msocket_os_set_cloexec(sockunix);

  setsockopt(sockunix, SOL_SOCKET, SO_REUSEADDR, (const void *)&one, sizeof(one));
  rc = bind(sockunix, (struct sockaddr *)&saddr, addr_len);
  if (rc < 0)
  {
    close(sockunix);
    return MSOCKET_SOCKET_ERROR;
  }

  rc = listen(sockunix, MSOCKET_LISTEN_BACKLOG);
  if (rc < 0)
  {
    close(sockunix);
    return MSOCKET_SOCKET_ERROR;
  }

  self->os->tcp_sockfd = sockunix;
  self->state = MSOCKET_STATE_LISTENING;
  self->socket_mode |= MSOCKET_MODE_STREAM;
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_os_unix_listen_fd(msocket_t *self, int fd)
{
  if (fd < 0)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  self->os->tcp_sockfd = fd;
  self->state = MSOCKET_STATE_LISTENING;
  self->socket_mode |= MSOCKET_MODE_STREAM;
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_os_unix_connect(msocket_t *self, const char *socket_path)
{
  struct sockaddr_un saddr;
  memset(&saddr, 0, sizeof(saddr));
  saddr.sun_family = AF_UNIX;
  socklen_t addr_len = (socklen_t)sizeof(saddr);
  if (*socket_path == '\0')
  {
    size_t name_len = strlen(socket_path + 1);
    if ((name_len == 0u) || (name_len > (sizeof(saddr.sun_path) - 1u)))
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    saddr.sun_path[0] = '\0';
    memcpy(saddr.sun_path + 1, socket_path + 1, name_len);
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + name_len);
  }
  else
  {
    size_t path_len = strlen(socket_path);
    if (path_len >= sizeof(saddr.sun_path))
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
    memcpy(saddr.sun_path, socket_path, path_len + 1u);
  }

  msocket_os_mutex_lock(self->os);
  if (self->os->connect_cancelled || self->state == MSOCKET_STATE_CLOSING || self->state == MSOCKET_STATE_CLOSED)
  {
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }
  self->state = MSOCKET_STATE_PENDING;
  msocket_os_mutex_unlock(self->os);

  int sockfd = socket(PF_LOCAL, SOCK_STREAM, 0);
  if (sockfd < 0)
  {
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }
  msocket_os_set_cloexec(sockfd);

  int rc = connect(sockfd, (struct sockaddr *)&saddr, addr_len);
  if (rc < 0)
  {
    close(sockfd);
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }

  msocket_error_t const finish_rc = msocket_common_finish_stream_connect(self, sockfd, socket_path, 0u, NULL, false);
  if (finish_rc != MSOCKET_NO_ERROR)
  {
    close(sockfd);
    return finish_rc;
  }
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_os_get_peer_credentials(const msocket_t *self, msocket_credentials_t *credentials)
{
#if defined(SO_PEERCRED)
  struct ucred ucred;
  socklen_t len = (socklen_t)sizeof(struct ucred);
  if (self->os == NULL || OS_SOCKET_IS_INVALID(self->os->tcp_sockfd))
  {
    return MSOCKET_SOCKET_ERROR;
  }
  if (getsockopt(self->os->tcp_sockfd, SOL_SOCKET, SO_PEERCRED, &ucred, &len) < 0)
  {
    return MSOCKET_SOCKET_ERROR;
  }
  credentials->pid = (int)ucred.pid;
  credentials->uid = (int)ucred.uid;
  credentials->gid = (int)ucred.gid;
  return MSOCKET_NO_ERROR;
#else
  (void)self;
  (void)credentials;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
#endif
}

//////////////////////////////////////////////////////////////////////////////
// VSOCK SOCKETS
//////////////////////////////////////////////////////////////////////////////

msocket_error_t msocket_os_vsock_listen(msocket_t *self, uint32_t cid, uint32_t port)
{
#if defined(__linux__) && defined(AF_VSOCK)
  struct sockaddr_vm saddr;
  int sockvsock;
  int rc;

  memset(&saddr, 0, sizeof(saddr));
  saddr.svm_family = AF_VSOCK;
  saddr.svm_cid = cid;
  saddr.svm_port = port;

  sockvsock = socket(AF_VSOCK, SOCK_STREAM, 0);
  if (sockvsock < 0)
  {
    return MSOCKET_SOCKET_ERROR;
  }
  msocket_os_set_cloexec(sockvsock);

  rc = bind(sockvsock, (struct sockaddr *)&saddr, sizeof(saddr));
  if (rc < 0)
  {
    close(sockvsock);
    return MSOCKET_SOCKET_ERROR;
  }

  rc = listen(sockvsock, MSOCKET_LISTEN_BACKLOG);
  if (rc < 0)
  {
    close(sockvsock);
    return MSOCKET_SOCKET_ERROR;
  }

  self->os->tcp_sockfd = sockvsock;
  self->state = MSOCKET_STATE_LISTENING;
  self->socket_mode |= MSOCKET_MODE_STREAM;
  return MSOCKET_NO_ERROR;
#else
  (void)self;
  (void)cid;
  (void)port;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
#endif
}

msocket_error_t msocket_os_vsock_connect(msocket_t *self, uint32_t cid, uint32_t port)
{
#if defined(__linux__) && defined(AF_VSOCK)
  msocket_os_mutex_lock(self->os);
  if (self->os->connect_cancelled || self->state == MSOCKET_STATE_CLOSING || self->state == MSOCKET_STATE_CLOSED)
  {
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }
  self->state = MSOCKET_STATE_PENDING;
  msocket_os_mutex_unlock(self->os);

  struct sockaddr_vm saddr;
  int sockfd = socket(AF_VSOCK, SOCK_STREAM, 0);
  if (sockfd < 0)
  {
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }
  msocket_os_set_cloexec(sockfd);

  memset(&saddr, 0, sizeof(saddr));
  saddr.svm_family = AF_VSOCK;
  saddr.svm_cid = cid;
  saddr.svm_port = port;

  int rc = connect(sockfd, (struct sockaddr *)&saddr, sizeof(saddr));
  if (rc < 0)
  {
    close(sockfd);
    msocket_os_mutex_lock(self->os);
    if (self->state == MSOCKET_STATE_PENDING)
    {
      self->state = MSOCKET_STATE_CLOSED;
    }
    msocket_os_mutex_unlock(self->os);
    return MSOCKET_SOCKET_ERROR;
  }

  char peer_addr[MSOCKET_ADDRSTRLEN];
  snprintf(peer_addr, sizeof(peer_addr), "cid:%u", cid);
  msocket_error_t const finish_rc =
    msocket_common_finish_stream_connect(self, sockfd, peer_addr, (uint16_t)(port & 0xFFFFu), NULL, false);
  if (finish_rc != MSOCKET_NO_ERROR)
  {
    close(sockfd);
    return finish_rc;
  }
  return MSOCKET_NO_ERROR;
#else
  (void)self;
  (void)cid;
  (void)port;
  return MSOCKET_NOT_IMPLEMENTED_ERROR;
#endif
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
  int flag = enable ? 1 : 0;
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
  int enable = config->enable ? 1 : 0;
  if (setsockopt(sockfd, SOL_SOCKET, SO_KEEPALIVE, OS_SOCKOPT_CAST(&enable), sizeof(enable)) != 0)
  {
    return MSOCKET_SOCKET_ERROR;
  }
  if (!config->enable)
  {
    return MSOCKET_NO_ERROR;
  }
  if (config->idle_s > 0u)
  {
    if (config->idle_s > (uint32_t)INT_MAX)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
#if defined(TCP_KEEPIDLE)
    int idle = (int)config->idle_s;
    if (setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPIDLE, OS_SOCKOPT_CAST(&idle), sizeof(idle)) != 0)
    {
      return MSOCKET_SOCKET_ERROR;
    }
#elif defined(TCP_KEEPALIVE)
    int idle = (int)config->idle_s;
    if (setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPALIVE, OS_SOCKOPT_CAST(&idle), sizeof(idle)) != 0)
    {
      return MSOCKET_SOCKET_ERROR;
    }
#endif
  }
  if (config->interval_s > 0u)
  {
    if (config->interval_s > (uint32_t)INT_MAX)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
#if defined(TCP_KEEPINTVL)
    int interval = (int)config->interval_s;
    if (setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPINTVL, OS_SOCKOPT_CAST(&interval), sizeof(interval)) != 0)
    {
      return MSOCKET_SOCKET_ERROR;
    }
#endif
  }
  if (config->count > 0u)
  {
    if (config->count > (uint32_t)INT_MAX)
    {
      return MSOCKET_INVALID_ARGUMENT_ERROR;
    }
#if defined(TCP_KEEPCNT)
    int count = (int)config->count;
    if (setsockopt(sockfd, IPPROTO_TCP, TCP_KEEPCNT, OS_SOCKOPT_CAST(&count), sizeof(count)) != 0)
    {
      return MSOCKET_SOCKET_ERROR;
    }
#endif
  }
  return MSOCKET_NO_ERROR;
}

void msocket_os_set_cloexec(os_socket_t fd)
{
  if (OS_SOCKET_IS_VALID(fd))
  {
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0)
    {
      (void)fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
  }
}

bool msocket_os_set_nonblocking(os_socket_t fd, bool nonblocking)
{
  if (OS_SOCKET_IS_INVALID(fd))
  {
    return false;
  }
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0)
  {
    return false;
  }
  int next_flags = nonblocking ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
  return fcntl(fd, F_SETFL, next_flags) == 0;
}
