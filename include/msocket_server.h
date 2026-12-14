/*****************************************************************************
 * \file      msocket_server.h
 * \author    Conny Gustafsson
 * \date      2014-12-18
 * \brief     msocket server connection and cleanup manager
 *
 * Copyright (c) 2014-2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

#ifndef MSOCKET_SERVER_H
#define MSOCKET_SERVER_H

#ifdef __cplusplus
extern "C"
{
#endif

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "adt_ary.h"
#include "msocket.h"

//////////////////////////////////////////////////////////////////////////////
// PUBLIC CONSTANTS AND DATA TYPES
//////////////////////////////////////////////////////////////////////////////
struct msocket_server_os_tag;
struct msocket_tls_server_tag;
struct msocket_tls_config_tag;

typedef struct msocket_server_tag
{
  msocket_t *accept_socket;
  uint16_t tcp_port;
  uint16_t udp_port;
  char *tcp_addr;
  char *udp_addr;
  char *socket_path;
  bool unix_path_bound;
  int unix_fd;
  uint32_t vsock_cid;
  uint32_t vsock_port;
  adt_ary_t cleanup_items;
  uint8_t cleanup_stop;
  uint8_t address_family;
  bool tcp_nodelay;
  msocket_tcp_keepalive_t tcp_keepalive;
  uint32_t max_rx_buffer_size;
  void *handler_arg;
  msocket_handler_t handler_table;
  void (*destructor)(void *arg);
  struct msocket_server_os_tag *os;
  struct msocket_tls_server_tag *tls_server;
} msocket_server_t;

//////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////

/**
 * Initializes an existing msocket_server instance.
 *
 * The server supports two connection cleanup modes:
 * - Default Auto-Reap Mode (destructor == NULL or msocket_vdelete): Accepted child sockets
 *   are automatically cleaned up by the server. When disconnected, the socket's background I/O
 *   thread automatically queues the raw socket for deletion via msocket_vdelete.
 * - Custom Wrapper Mode (destructor != msocket_vdelete): Accepted child sockets are NOT
 *   automatically cleaned up by the server. The application should wrap the child socket in a custom structure
 *   and invoke msocket_server_cleanup_connection(self, wrapper) from the stream_disconnected callback.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param address_family Address family (MSOCKET_ADDR_INET, MSOCKET_ADDR_INET6, MSOCKET_ADDR_UNIX, or
 * MSOCKET_ADDR_VSOCK).
 * @param destructor Destructor function for cleanup items, or NULL to use default msocket_vdelete.
 */
void msocket_server_create(msocket_server_t *self, uint8_t address_family, void (*destructor)(void *));

/**
 * Closes the listener and waits for the accept thread, including any running
 * accept callback. Previously accepted connections and the cleanup thread
 * are unaffected. Call from the server owner, not from an accept callback.
 *
 * @param self Pointer to msocket_server_t instance.
 */
void msocket_server_stop_accepting(msocket_server_t *self);

/**
 * Destroys an msocket_server instance, terminating accept and cleanup threads.
 * The owner must close and quiesce accepted TLS connections before destroying
 * the shared server TLS context.
 *
 * @param self Pointer to msocket_server_t instance.
 */
void msocket_server_destroy(msocket_server_t *self);

/**
 * Dynamically allocates and initializes a new msocket_server instance.
 *
 * Supports default auto-reap mode (destructor == NULL or msocket_vdelete) or custom
 * wrapper mode (custom destructor function).
 *
 * @param address_family Address family (MSOCKET_ADDR_INET, MSOCKET_ADDR_INET6, MSOCKET_ADDR_UNIX, or
 * MSOCKET_ADDR_VSOCK).
 * @param destructor Destructor function for cleanup items, or NULL to use default msocket_vdelete.
 * @return Pointer to newly allocated msocket_server_t, or NULL on failure.
 */
msocket_server_t *msocket_server_new(uint8_t address_family, void (*destructor)(void *));

/**
 * Destroys and frees an msocket_server instance previously allocated with msocket_server_new.
 *
 * @param self Pointer to msocket_server_t instance.
 */
void msocket_server_delete(msocket_server_t *self);

/**
 * Registers the server handler table.
 *
 * The `handler->stream_accept` callback is called whenever a new client connection is accepted:
 *   void on_accept(void *arg, msocket_server_t *srv, void *socket)
 * Inside that callback, the application should attach per-connection handlers to `child_socket`
 * via msocket_set_handler(), and then call msocket_start_io(child_socket).
 *
 * @param self Pointer to msocket_server_t instance.
 * @param handler Pointer to handler table containing stream_accept callback.
 * @param handler_arg User context pointer passed to callback functions.
 */
void msocket_server_set_handler(msocket_server_t *self, const msocket_handler_t *handler, void *handler_arg);

/**
 * Configures the local IP address to bind the TCP listening socket to.
 *
 * Pass NULL or an empty string to bind to all interfaces (INADDR_ANY / in6addr_any).
 * Must be called before starting the server.
 *
 * @param self Pointer to msocket_server_t instance (MSOCKET_ADDR_INET or MSOCKET_ADDR_INET6).
 * @param addr IPv4 or IPv6 address string, or NULL for wildcard.
 * @return MSOCKET_NO_ERROR on success, or error code on invalid address/family.
 */
msocket_error_t msocket_server_set_tcp_address(msocket_server_t *self, const char *addr);

/**
 * Returns the configured TCP bind address string, or NULL if binding all interfaces.
 *
 * @param self Pointer to msocket_server_t instance.
 * @return Configured bind address string, or NULL.
 */
const char *msocket_server_get_tcp_address(const msocket_server_t *self);

/**
 * Enables or disables TCP_NODELAY on the server's listening socket and all accepted child sockets.
 *
 * Defaults to true for backwards compatibility.
 *
 * @param self Pointer to msocket_server_t instance (MSOCKET_ADDR_INET or MSOCKET_ADDR_INET6).
 * @param enable True to enable TCP_NODELAY, false to disable it.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_server_set_tcp_nodelay(msocket_server_t *self, bool enable);

/**
 * Returns whether TCP_NODELAY is configured for this server.
 *
 * @param self Pointer to msocket_server_t instance.
 * @return True if TCP_NODELAY is enabled, false otherwise.
 */
bool msocket_server_get_tcp_nodelay(const msocket_server_t *self);

/**
 * Configures OS-level TCP keepalive for the server's listening socket and accepted child sockets.
 *
 * Disabled by default.
 *
 * @param self Pointer to msocket_server_t instance (MSOCKET_ADDR_INET or MSOCKET_ADDR_INET6).
 * @param config Pointer to keepalive configuration.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_server_set_tcp_keepalive(msocket_server_t *self, const msocket_tcp_keepalive_t *config);

/**
 * Retrieves the currently configured TCP keepalive settings for this server.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param config Output pointer to receive the keepalive configuration.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_server_get_tcp_keepalive(const msocket_server_t *self, msocket_tcp_keepalive_t *config);

/**
 * Configures an optional upper bound (in bytes) on buffered unread RX data for accepted connections.
 *
 * Pass 0 (default) for unlimited buffering. Inherited by all accepted child sockets.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param max_bytes Maximum unread bytes permitted per connection (0 = unlimited).
 */
void msocket_server_set_max_rx_buffer_size(msocket_server_t *self, uint32_t max_bytes);

/**
 * Returns the configured maximum per-connection RX buffer size in bytes (0 = unlimited).
 *
 * @param self Pointer to msocket_server_t instance.
 * @return Configured maximum RX buffer size, or 0 if unlimited.
 */
uint32_t msocket_server_get_max_rx_buffer_size(const msocket_server_t *self);

/**
 * Binds listening sockets and starts the accept thread (and cleanup thread).
 *
 * If udp_port is 0, tcp_port is non-zero, and no TCP address was set via
 * msocket_server_set_tcp_address(), addr is used as the TCP bind address.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param udp_addr Optional address to bind UDP (or TCP when udp_port == 0), or NULL for wildcard.
 * @param udp_port UDP port to listen on (0 to disable UDP).
 * @param tcp_port TCP port to listen on (0 to disable TCP).
 */
void msocket_server_start(msocket_server_t *self, const char *udp_addr, uint16_t udp_port, uint16_t tcp_port);

/**
 * Binds a listening TCP socket on the specified interface address and port, then starts server threads.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param tcp_addr Optional IPv4/IPv6 address to bind to, or NULL to use previously configured address / wildcard.
 * @param tcp_port TCP port to listen on (must be non-zero).
 * @return MSOCKET_NO_ERROR on success, or error code on invalid argument or bind failure.
 */
msocket_error_t msocket_server_start_tcp(msocket_server_t *self, const char *tcp_addr, uint16_t tcp_port);

/**
 * Binds a listening UNIX domain socket and starts the server threads (POSIX only).
 *
 * @param self Pointer to msocket_server_t instance.
 * @param socket_path Path to UNIX domain socket.
 */
void msocket_server_unix_start(msocket_server_t *self, const char *socket_path);

/**
 * Starts the server using an already-bound and listening UNIX domain socket file descriptor (POSIX only).
 *
 * @param self Pointer to msocket_server_t instance.
 * @param fd Pre-bound listening file descriptor (e.g. from systemd socket activation).
 */
void msocket_server_unix_start_fd(msocket_server_t *self, int fd);

/**
 * Binds a listening VSOCK socket and starts the server threads (Linux only).
 *
 * @param self Pointer to msocket_server_t instance.
 * @param cid Context ID to bind to (e.g. MSOCKET_VMADDR_CID_ANY).
 * @param port VSOCK port to listen on.
 */
void msocket_server_vsock_start(msocket_server_t *self, uint32_t cid, uint32_t port);

/**
 * Binds and starts a listening TCP server with TLS enabled.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param tcp_port TCP port to listen on.
 * @param tls_config Pointer to TLS configuration.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_server_start_tls(
  msocket_server_t *self, uint16_t tcp_port, const struct msocket_tls_config_tag *tls_config);

/**
 * Disables the automatic background connection cleanup thread.
 *
 * @param self Pointer to msocket_server_t instance.
 */
void msocket_server_disable_cleanup(msocket_server_t *self);

/**
 * Enqueues an item directly for asynchronous deletion by the cleanup thread.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param arg Pointer to object passed to destructor.
 */
void msocket_server_reap_connection(msocket_server_t *self, void *arg);

/**
 * Safely enqueues a closed connection socket or wrapper item for asynchronous deletion.
 *
 * Safe to call from within client connection callbacks (e.g. `stream_disconnected`).
 * In default auto-reap mode (destructor == msocket_vdelete), this safely detaches the socket
 * from the server before enqueuing to prevent double-reaping upon I/O thread termination.
 *
 * @param self Pointer to msocket_server_t instance.
 * @param arg Pointer to connection object or wrapper (passed to destructor).
 */
void msocket_server_cleanup_connection(msocket_server_t *self, void *arg);

/* Backwards compatibility */
#define msocket_server_sethandler(s, t, a) msocket_server_set_handler(s, t, a)

#ifdef __cplusplus
}
#endif

#endif /* MSOCKET_SERVER_H */
