/*****************************************************************************
 * \file      msocket_tls.c
 * \author    Conny Gustafsson
 * \date      2026-09-27
 * \brief     msocket TLS transport implementation using Mbed TLS
 *
 * Copyright (c) 2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "msocket_tls.h"
#include "mbedtls/net_sockets.h"
#include "msocket_tls_internal.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(MSOCKET_ENABLE_TLS)

//////////////////////////////////////////////////////////////////////////////
// PRIVATE CONSTANTS AND DATA TYPES
//////////////////////////////////////////////////////////////////////////////
# define TLS_POLL_SLICE_MS 50u

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////
static int tls_server_rng(void *p_rng, unsigned char *output, size_t output_len);
static int bio_send(void *ctx, const unsigned char *buf, size_t len);
static int bio_recv(void *ctx, unsigned char *buf, size_t len);
static bool tls_wait_ready(os_socket_t fd, short events, int timeout_ms);

//////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTIONS: CONFIGURATION
//////////////////////////////////////////////////////////////////////////////

void msocket_tls_config_create(msocket_tls_config_t *self)
{
  if (self != NULL)
  {
    self->ca_cert_path = NULL;
    self->server_cert_path = NULL;
    self->server_key_path = NULL;
    self->client_cert_path = NULL;
    self->client_key_path = NULL;
    self->require_client_cert = false;
    self->handshake_timeout_ms = MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS;
  }
}

void msocket_tls_config_destroy(msocket_tls_config_t *self)
{
  if (self != NULL)
  {
    if (self->ca_cert_path != NULL)
    {
      free(self->ca_cert_path);
      self->ca_cert_path = NULL;
    }
    if (self->server_cert_path != NULL)
    {
      free(self->server_cert_path);
      self->server_cert_path = NULL;
    }
    if (self->server_key_path != NULL)
    {
      free(self->server_key_path);
      self->server_key_path = NULL;
    }
    if (self->client_cert_path != NULL)
    {
      free(self->client_cert_path);
      self->client_cert_path = NULL;
    }
    if (self->client_key_path != NULL)
    {
      free(self->client_key_path);
      self->client_key_path = NULL;
    }
  }
}

msocket_tls_config_t *msocket_tls_config_new(void)
{
  msocket_tls_config_t *self = (msocket_tls_config_t *)malloc(sizeof(msocket_tls_config_t));
  if (self != NULL)
  {
    msocket_tls_config_create(self);
  }
  return self;
}

void msocket_tls_config_delete(msocket_tls_config_t *self)
{
  if (self != NULL)
  {
    msocket_tls_config_destroy(self);
    free(self);
  }
}

msocket_error_t msocket_tls_config_set_ca_cert(msocket_tls_config_t *self, const char *ca_cert_path)
{
  if (self == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->ca_cert_path != NULL)
  {
    free(self->ca_cert_path);
    self->ca_cert_path = NULL;
  }
  if (ca_cert_path == NULL)
  {
    return MSOCKET_NO_ERROR;
  }
  size_t len = strlen(ca_cert_path) + 1u;
  self->ca_cert_path = (char *)malloc(len);
  if (self->ca_cert_path == NULL)
  {
    return MSOCKET_MEM_ERROR;
  }
  memcpy(self->ca_cert_path, ca_cert_path, len);
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_tls_config_set_server_cert(
  msocket_tls_config_t *self, const char *cert_path, const char *key_path)
{
  if (self == NULL || cert_path == NULL || key_path == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->server_cert_path != NULL)
  {
    free(self->server_cert_path);
    self->server_cert_path = NULL;
  }
  if (self->server_key_path != NULL)
  {
    free(self->server_key_path);
    self->server_key_path = NULL;
  }
  size_t cert_len = strlen(cert_path) + 1u;
  size_t key_len = strlen(key_path) + 1u;
  self->server_cert_path = (char *)malloc(cert_len);
  self->server_key_path = (char *)malloc(key_len);
  if (self->server_cert_path == NULL || self->server_key_path == NULL)
  {
    if (self->server_cert_path != NULL)
    {
      free(self->server_cert_path);
      self->server_cert_path = NULL;
    }
    if (self->server_key_path != NULL)
    {
      free(self->server_key_path);
      self->server_key_path = NULL;
    }
    return MSOCKET_MEM_ERROR;
  }
  memcpy(self->server_cert_path, cert_path, cert_len);
  memcpy(self->server_key_path, key_path, key_len);
  return MSOCKET_NO_ERROR;
}

msocket_error_t msocket_tls_config_set_client_cert(
  msocket_tls_config_t *self, const char *cert_path, const char *key_path)
{
  if (self == NULL || cert_path == NULL || key_path == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }
  if (self->client_cert_path != NULL)
  {
    free(self->client_cert_path);
    self->client_cert_path = NULL;
  }
  if (self->client_key_path != NULL)
  {
    free(self->client_key_path);
    self->client_key_path = NULL;
  }
  size_t cert_len = strlen(cert_path) + 1u;
  size_t key_len = strlen(key_path) + 1u;
  self->client_cert_path = (char *)malloc(cert_len);
  self->client_key_path = (char *)malloc(key_len);
  if (self->client_cert_path == NULL || self->client_key_path == NULL)
  {
    if (self->client_cert_path != NULL)
    {
      free(self->client_cert_path);
      self->client_cert_path = NULL;
    }
    if (self->client_key_path != NULL)
    {
      free(self->client_key_path);
      self->client_key_path = NULL;
    }
    return MSOCKET_MEM_ERROR;
  }
  memcpy(self->client_cert_path, cert_path, cert_len);
  memcpy(self->client_key_path, key_path, key_len);
  return MSOCKET_NO_ERROR;
}

void msocket_tls_config_set_require_client_cert(msocket_tls_config_t *self, bool require)
{
  if (self != NULL)
  {
    self->require_client_cert = require;
  }
}

void msocket_tls_config_set_handshake_timeout_ms(msocket_tls_config_t *self, uint32_t timeout_ms)
{
  if (self != NULL)
  {
    self->handshake_timeout_ms = (timeout_ms > 0u) ? timeout_ms : MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS;
  }
}

//////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTIONS: SERVER & CLIENT LIFECYCLE
//////////////////////////////////////////////////////////////////////////////

msocket_tls_server_t *msocket_tls_server_new(const msocket_tls_config_t *config)
{
  if (config == NULL || config->server_cert_path == NULL || config->server_key_path == NULL)
  {
    return NULL;
  }
  /* Fail closed: mTLS requires a trusted CA certificate. */
  if (config->require_client_cert && config->ca_cert_path == NULL)
  {
    return NULL;
  }

  msocket_tls_server_t *self = (msocket_tls_server_t *)calloc(1, sizeof(msocket_tls_server_t));
  if (self == NULL)
  {
    return NULL;
  }

  MUTEX_INIT(self->rng_mutex);
  MUTEX_INIT(self->handshake_mutex);
  self->mutexes_init = true;
  self->handshake_timeout_ms =
    (config->handshake_timeout_ms > 0u) ? config->handshake_timeout_ms : MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS;

  mbedtls_ssl_config_init(&self->conf);
  mbedtls_x509_crt_init(&self->srvcert);
  mbedtls_pk_init(&self->pkey);
  mbedtls_x509_crt_init(&self->cacert);
  mbedtls_entropy_init(&self->entropy);
  mbedtls_ctr_drbg_init(&self->ctr_drbg);

  const char *pers = "msocket_tls_server";
  int ret = mbedtls_ctr_drbg_seed(
    &self->ctr_drbg, mbedtls_entropy_func, &self->entropy, (const unsigned char *)pers, strlen(pers));
  if (ret != 0)
  {
    msocket_tls_server_delete(self);
    return NULL;
  }

  ret = mbedtls_x509_crt_parse_file(&self->srvcert, config->server_cert_path);
  if (ret != 0)
  {
    msocket_tls_server_delete(self);
    return NULL;
  }

  ret = mbedtls_pk_parse_keyfile(&self->pkey, config->server_key_path, NULL, mbedtls_ctr_drbg_random, &self->ctr_drbg);
  if (ret != 0)
  {
    msocket_tls_server_delete(self);
    return NULL;
  }

  ret = mbedtls_ssl_config_defaults(
    &self->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  if (ret != 0)
  {
    msocket_tls_server_delete(self);
    return NULL;
  }

  mbedtls_ssl_conf_rng(&self->conf, tls_server_rng, self);

  ret = mbedtls_ssl_conf_own_cert(&self->conf, &self->srvcert, &self->pkey);
  if (ret != 0)
  {
    msocket_tls_server_delete(self);
    return NULL;
  }

  self->require_client_cert = config->require_client_cert;
  if (config->ca_cert_path != NULL)
  {
    ret = mbedtls_x509_crt_parse_file(&self->cacert, config->ca_cert_path);
    if (ret != 0)
    {
      msocket_tls_server_delete(self);
      return NULL;
    }
    self->has_ca = true;
    mbedtls_ssl_conf_ca_chain(&self->conf, &self->cacert, NULL);
    if (config->require_client_cert)
    {
      mbedtls_ssl_conf_authmode(&self->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    }
    else
    {
      mbedtls_ssl_conf_authmode(&self->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    }
  }
  else
  {
    mbedtls_ssl_conf_authmode(&self->conf, MBEDTLS_SSL_VERIFY_NONE);
  }

  return self;
}

void msocket_tls_server_delete(msocket_tls_server_t *self)
{
  if (self != NULL)
  {
    mbedtls_ssl_config_free(&self->conf);
    mbedtls_x509_crt_free(&self->srvcert);
    mbedtls_pk_free(&self->pkey);
    mbedtls_x509_crt_free(&self->cacert);
    mbedtls_ctr_drbg_free(&self->ctr_drbg);
    mbedtls_entropy_free(&self->entropy);
    if (self->mutexes_init)
    {
      MUTEX_DESTROY(self->handshake_mutex);
      MUTEX_DESTROY(self->rng_mutex);
      self->mutexes_init = false;
    }
    free(self);
  }
}

msocket_tls_t *msocket_tls_server_accept(msocket_tls_server_t *srv, os_socket_t fd)
{
  if (srv == NULL || OS_SOCKET_IS_INVALID(fd))
  {
    return NULL;
  }

  msocket_tls_t *self = (msocket_tls_t *)calloc(1, sizeof(msocket_tls_t));
  if (self == NULL)
  {
    return NULL;
  }

  MUTEX_INIT(self->io_mutex);
  self->fd = fd;
  self->handshake_timeout_ms = srv->handshake_timeout_ms;
  self->is_server = true;
  self->handshake_done = false;
  self->closing = false;
  self->server_ctx = srv;

  mbedtls_ssl_init(&self->ssl);
  int ret = mbedtls_ssl_setup(&self->ssl, &srv->conf);
  if (ret != 0)
  {
    mbedtls_ssl_free(&self->ssl);
    MUTEX_DESTROY(self->io_mutex);
    free(self);
    return NULL;
  }

  mbedtls_ssl_set_bio(&self->ssl, self, bio_send, bio_recv, NULL);
  return self;
}

msocket_tls_client_t *msocket_tls_client_new(const msocket_tls_config_t *config)
{
  if (config != NULL)
  {
    /* Fail closed on half-specified client credentials. */
    if ((config->client_cert_path != NULL) != (config->client_key_path != NULL))
    {
      return NULL;
    }
  }

  msocket_tls_client_t *self = (msocket_tls_client_t *)calloc(1, sizeof(msocket_tls_client_t));
  if (self == NULL)
  {
    return NULL;
  }

  self->handshake_timeout_ms = (config != NULL && config->handshake_timeout_ms > 0u) ?
    config->handshake_timeout_ms :
    MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS;

  mbedtls_ssl_config_init(&self->conf);
  mbedtls_x509_crt_init(&self->clicert);
  mbedtls_pk_init(&self->pkey);
  mbedtls_x509_crt_init(&self->cacert);
  mbedtls_entropy_init(&self->entropy);
  mbedtls_ctr_drbg_init(&self->ctr_drbg);

  const char *pers = "msocket_tls_client";
  int ret = mbedtls_ctr_drbg_seed(
    &self->ctr_drbg, mbedtls_entropy_func, &self->entropy, (const unsigned char *)pers, strlen(pers));
  if (ret != 0)
  {
    msocket_tls_client_delete(self);
    return NULL;
  }

  ret = mbedtls_ssl_config_defaults(
    &self->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  if (ret != 0)
  {
    msocket_tls_client_delete(self);
    return NULL;
  }

  mbedtls_ssl_conf_rng(&self->conf, mbedtls_ctr_drbg_random, &self->ctr_drbg);

  if (config != NULL)
  {
    if (config->client_cert_path != NULL && config->client_key_path != NULL)
    {
      if (mbedtls_x509_crt_parse_file(&self->clicert, config->client_cert_path) != 0 ||
        mbedtls_pk_parse_keyfile(
          &self->pkey, config->client_key_path, NULL, mbedtls_ctr_drbg_random, &self->ctr_drbg) != 0 ||
        mbedtls_ssl_conf_own_cert(&self->conf, &self->clicert, &self->pkey) != 0)
      {
        msocket_tls_client_delete(self);
        return NULL;
      }
      self->has_cert = true;
    }
    if (config->ca_cert_path != NULL)
    {
      if (mbedtls_x509_crt_parse_file(&self->cacert, config->ca_cert_path) != 0)
      {
        msocket_tls_client_delete(self);
        return NULL;
      }
      self->has_ca = true;
      mbedtls_ssl_conf_ca_chain(&self->conf, &self->cacert, NULL);
      mbedtls_ssl_conf_authmode(&self->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    }
    else
    {
      mbedtls_ssl_conf_authmode(&self->conf, MBEDTLS_SSL_VERIFY_NONE);
    }
  }
  else
  {
    mbedtls_ssl_conf_authmode(&self->conf, MBEDTLS_SSL_VERIFY_NONE);
  }

  return self;
}

void msocket_tls_client_delete(msocket_tls_client_t *self)
{
  if (self != NULL)
  {
    mbedtls_ssl_config_free(&self->conf);
    mbedtls_x509_crt_free(&self->clicert);
    mbedtls_pk_free(&self->pkey);
    mbedtls_x509_crt_free(&self->cacert);
    mbedtls_ctr_drbg_free(&self->ctr_drbg);
    mbedtls_entropy_free(&self->entropy);
    free(self);
  }
}

msocket_tls_t *msocket_tls_client_attach(msocket_tls_client_t *cli, os_socket_t fd, const char *hostname)
{
  if (cli == NULL || OS_SOCKET_IS_INVALID(fd))
  {
    return NULL;
  }

  msocket_tls_t *self = (msocket_tls_t *)calloc(1, sizeof(msocket_tls_t));
  if (self == NULL)
  {
    return NULL;
  }

  MUTEX_INIT(self->io_mutex);
  self->fd = fd;
  self->handshake_timeout_ms = cli->handshake_timeout_ms;
  self->is_server = false;
  self->handshake_done = false;
  self->closing = false;

  mbedtls_ssl_init(&self->ssl);
  int ret = mbedtls_ssl_setup(&self->ssl, &cli->conf);
  if (ret != 0)
  {
    mbedtls_ssl_free(&self->ssl);
    MUTEX_DESTROY(self->io_mutex);
    free(self);
    return NULL;
  }

  if (hostname != NULL && *hostname != '\0')
  {
    if (mbedtls_ssl_set_hostname(&self->ssl, hostname) != 0)
    {
      mbedtls_ssl_free(&self->ssl);
      MUTEX_DESTROY(self->io_mutex);
      free(self);
      return NULL;
    }
  }

  mbedtls_ssl_set_bio(&self->ssl, self, bio_send, bio_recv, NULL);
  self->client_ctx = cli;
  return self;
}

//////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTIONS: CONNECTION I/O
//////////////////////////////////////////////////////////////////////////////

msocket_error_t msocket_tls_handshake(msocket_tls_t *self)
{
  if (self == NULL)
  {
    return MSOCKET_INVALID_ARGUMENT_ERROR;
  }

  uint32_t const timeout_ms =
    (self->handshake_timeout_ms > 0u) ? self->handshake_timeout_ms : MSOCKET_TLS_DEFAULT_HANDSHAKE_TIMEOUT_MS;
  uint64_t const deadline_ms = msocket_monotonic_time_ms() + (uint64_t)timeout_ms;

  while (1)
  {
    /* Serialize server-side handshake steps against shared srv->pkey / srv->conf
     * (Mbed TLS RSA blinding mutates pkey state when built without MBEDTLS_THREADING_C). */
    msocket_tls_server_t *const srv = self->server_ctx;
    if (srv != NULL)
    {
      MUTEX_LOCK(srv->handshake_mutex);
    }
    MUTEX_LOCK(self->io_mutex);
    if (self->closing)
    {
      MUTEX_UNLOCK(self->io_mutex);
      if (srv != NULL)
      {
        MUTEX_UNLOCK(srv->handshake_mutex);
      }
      return MSOCKET_TLS_HANDSHAKE_ERROR;
    }
    if (self->handshake_done)
    {
      MUTEX_UNLOCK(self->io_mutex);
      if (srv != NULL)
      {
        MUTEX_UNLOCK(srv->handshake_mutex);
      }
      return MSOCKET_NO_ERROR;
    }
    int ret = mbedtls_ssl_handshake(&self->ssl);
    if (ret == 0)
    {
      self->handshake_done = true;
      MUTEX_UNLOCK(self->io_mutex);
      if (srv != NULL)
      {
        MUTEX_UNLOCK(srv->handshake_mutex);
      }
      return MSOCKET_NO_ERROR;
    }
    os_socket_t fd = self->fd;
    MUTEX_UNLOCK(self->io_mutex);
    if (srv != NULL)
    {
      MUTEX_UNLOCK(srv->handshake_mutex);
    }

    if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
    {
      return MSOCKET_TLS_HANDSHAKE_ERROR;
    }

    uint64_t const now_ms = msocket_monotonic_time_ms();
    if (now_ms >= deadline_ms)
    {
      return MSOCKET_TLS_HANDSHAKE_ERROR;
    }

    uint64_t const remaining_ms = deadline_ms - now_ms;
    int const wait_ms = (remaining_ms < (uint64_t)TLS_POLL_SLICE_MS) ? (int)remaining_ms : (int)TLS_POLL_SLICE_MS;
    short const events = (ret == MBEDTLS_ERR_SSL_WANT_WRITE) ? POLLOUT : POLLIN;
    if (!tls_wait_ready(fd, events, wait_ms))
    {
      return MSOCKET_TLS_HANDSHAKE_ERROR;
    }
  }
}

bool msocket_tls_has_pending(msocket_tls_t *self)
{
  if (self == NULL)
  {
    return false;
  }
  MUTEX_LOCK(self->io_mutex);
  bool pending = self->handshake_done && !self->closing && (mbedtls_ssl_get_bytes_avail(&self->ssl) > 0);
  MUTEX_UNLOCK(self->io_mutex);
  return pending;
}

int msocket_tls_read(msocket_tls_t *self, uint8_t *buf, uint32_t len)
{
  if (self == NULL || buf == NULL)
  {
    return -1;
  }

  MUTEX_LOCK(self->io_mutex);
  if (self->closing)
  {
    MUTEX_UNLOCK(self->io_mutex);
    return 0;
  }
  int ret = mbedtls_ssl_read(&self->ssl, buf, len);
  MUTEX_UNLOCK(self->io_mutex);

  if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE)
  {
    return MSOCKET_TLS_READ_WANT_READ;
  }
  if (ret <= 0)
  {
    if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
    {
      return 0; /* Peer closed connection */
    }
    return -1;
  }
  return ret;
}

int msocket_tls_write(msocket_tls_t *self, const uint8_t *buf, uint32_t len)
{
  if (self == NULL || buf == NULL)
  {
    return -1;
  }

  uint32_t written = 0u;
  while (written < len)
  {
    MUTEX_LOCK(self->io_mutex);
    if (self->closing || !self->handshake_done)
    {
      MUTEX_UNLOCK(self->io_mutex);
      return -1;
    }
    size_t chunk = (size_t)(len - written);
    int ret = mbedtls_ssl_write(&self->ssl, buf + written, chunk);
    os_socket_t fd = self->fd;
    MUTEX_UNLOCK(self->io_mutex);

    if (ret > 0)
    {
      written += (uint32_t)ret;
      continue;
    }
    if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE)
    {
      short const events = (ret == MBEDTLS_ERR_SSL_WANT_READ) ? POLLIN : POLLOUT;
      if (!tls_wait_ready(fd, events, (int)TLS_POLL_SLICE_MS))
      {
        return -1;
      }
      continue;
    }
    return -1;
  }
  return (written > (uint32_t)INT_MAX) ? INT_MAX : (int)written;
}

void msocket_tls_close(msocket_tls_t *self)
{
  if (self != NULL)
  {
    MUTEX_LOCK(self->io_mutex);
    if (!self->closing)
    {
      if (self->handshake_done)
      {
        (void)mbedtls_ssl_close_notify(&self->ssl);
      }
      self->closing = true;
    }
    MUTEX_UNLOCK(self->io_mutex);
  }
}

void msocket_tls_delete(msocket_tls_t *self)
{
  if (self != NULL)
  {
    mbedtls_ssl_free(&self->ssl);
    MUTEX_DESTROY(self->io_mutex);
    if (self->client_ctx != NULL)
    {
      msocket_tls_client_delete(self->client_ctx);
      self->client_ctx = NULL;
    }
    free(self);
  }
}

//////////////////////////////////////////////////////////////////////////////
// PRIVATE FUNCTIONS
//////////////////////////////////////////////////////////////////////////////

static int tls_server_rng(void *p_rng, unsigned char *output, size_t output_len)
{
  msocket_tls_server_t *srv = (msocket_tls_server_t *)p_rng;
  if (srv == NULL)
  {
    return MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
  }
  MUTEX_LOCK(srv->rng_mutex);
  int ret = mbedtls_ctr_drbg_random(&srv->ctr_drbg, output, output_len);
  MUTEX_UNLOCK(srv->rng_mutex);
  return ret;
}

static bool tls_wait_ready(os_socket_t fd, short events, int timeout_ms)
{
  if (OS_SOCKET_IS_INVALID(fd))
  {
    return false;
  }
  os_pollfd_t pfd;
  pfd.fd = fd;
  pfd.events = events;
  pfd.revents = 0;
  int rc = OS_POLL(&pfd, 1, timeout_ms);
  if (rc < 0)
  {
    return OS_SOCKET_ERRNO_IS_INTR();
  }
  if ((rc > 0) && ((pfd.revents & POLLNVAL) != 0))
  {
    return false;
  }
  return true;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
  msocket_tls_t *self = (msocket_tls_t *)ctx;
  if (self == NULL || self->closing || OS_SOCKET_IS_INVALID(self->fd))
  {
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }

  os_pollfd_t pfd;
  pfd.fd = self->fd;
  pfd.events = POLLOUT;
  pfd.revents = 0;
  int ready = OS_POLL(&pfd, 1, 0);
  if (ready == 0)
  {
    return MBEDTLS_ERR_SSL_WANT_WRITE;
  }
  if (ready < 0)
  {
    return OS_SOCKET_ERRNO_IS_INTR() ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
  }
  if ((pfd.revents & POLLNVAL) != 0)
  {
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }

  int chunk = (len > (size_t)INT_MAX) ? INT_MAX : (int)len;
  int ret = (int)send(self->fd, (const char *)buf, chunk, MSG_NOSIGNAL);
  if (ret < 0)
  {
    if (OS_SOCKET_ERRNO_IS_INTR())
    {
      return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }
  return ret;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
  msocket_tls_t *self = (msocket_tls_t *)ctx;
  if (self == NULL || self->closing || OS_SOCKET_IS_INVALID(self->fd))
  {
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }

  os_pollfd_t pfd;
  pfd.fd = self->fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int ready = OS_POLL(&pfd, 1, 0);
  if (ready == 0)
  {
    return MBEDTLS_ERR_SSL_WANT_READ;
  }
  if (ready < 0)
  {
    return OS_SOCKET_ERRNO_IS_INTR() ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
  }
  if ((pfd.revents & POLLNVAL) != 0)
  {
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }

  int chunk = (len > (size_t)INT_MAX) ? INT_MAX : (int)len;
  int ret = (int)recv(self->fd, (char *)buf, chunk, 0);
  if (ret < 0)
  {
    if (OS_SOCKET_ERRNO_IS_INTR())
    {
      return MBEDTLS_ERR_SSL_WANT_READ;
    }
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
  if (ret == 0)
  {
    return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
  }
  return ret;
}

#endif /* MSOCKET_ENABLE_TLS */
