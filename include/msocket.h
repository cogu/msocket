/*****************************************************************************
 * \file:    msocket.h
 * \author:  Conny Gustafsson
 * \date:    2014-10-01
 * \brief:   Event-driven socket library for Linux and Windows
 *
 * Copyright (c) 2014-2026 Conny Gustafsson
 * SPDX-License-Identifier: MIT
 * See LICENSE in project root for full license terms.
 ******************************************************************************/

#ifndef MSOCKET_H
#define MSOCKET_H

#ifdef __cplusplus
extern "C"
{
#endif

//////////////////////////////////////////////////////////////////////////////
// INCLUDES
//////////////////////////////////////////////////////////////////////////////
#include "adt_str.h"
#include "adt_streambuffer.h"
#include "msocket_error.h"
#include <stdbool.h>
#include <stdint.h>

//////////////////////////////////////////////////////////////////////////////
// PUBLIC CONSTANTS AND DATA TYPES
//////////////////////////////////////////////////////////////////////////////

#define MSOCKET_ENDPOINT_UNKNOWN 0
#define MSOCKET_ENDPOINT_IPV4 1
#define MSOCKET_ENDPOINT_IPV6 2
#define MSOCKET_ENDPOINT_FILE 3
#define MSOCKET_ENDPOINT_NAME 4
#define MSOCKET_ENDPOINT_ERROR 5
#define MSOCKET_ENDPOINT_VSOCK 6

typedef int8_t msocket_endpoint_type_t;


#define MSOCKET_STATE_NONE 0u
#define MSOCKET_STATE_LISTENING 1u
#define MSOCKET_STATE_PENDING 2u
#define MSOCKET_STATE_ESTABLISHED 3u
#define MSOCKET_STATE_CLOSING 4u
#define MSOCKET_STATE_CLOSED 5u

typedef uint8_t msocket_state_t;

#define MSOCKET_MODE_NONE 0u
#define MSOCKET_MODE_DGRAM 1u
#define MSOCKET_MODE_STREAM 2u

#define MSOCKET_ADDR_INET 0u
#define MSOCKET_ADDR_UNIX 1u
#define MSOCKET_ADDR_INET6 3u
#define MSOCKET_ADDR_VSOCK 4u

#define MSOCKET_VMADDR_CID_ANY 0xFFFFFFFFU
#define MSOCKET_VMADDR_CID_HYPERVISOR 0U
#define MSOCKET_VMADDR_CID_LOCAL 1U
#define MSOCKET_VMADDR_CID_HOST 2U

#define MSOCKET_ADDRSTRLEN 46u

struct msocket_tag;
struct msocket_server_tag;
struct msocket_os_tag;
struct msocket_tls_tag;
struct msocket_tls_config_tag;

/**
 * Event handler callback table for stream and datagram socket events.
 */
typedef struct msocket_handler_tag
{
   /**
   * Callback invoked when a new incoming stream connection is accepted by a server.
   *
   * @param arg User context pointer registered via msocket_server_set_handler.
   * @param srv Pointer to the listening msocket_server_t instance.
   * @param socket Pointer to the newly accepted child socket (msocket_t*).
   */
  void (*stream_accept)(void *arg, struct msocket_server_tag *srv, void *socket);

   /**
   * Callback invoked when an outgoing stream connection has been established.
   *
   * @param arg User context pointer registered via msocket_set_handler.
   * @param socket Pointer to the connected msocket_t instance.
   * @param addr Remote peer IP address or socket path string.
   * @param port Remote peer TCP port (0 for UNIX sockets).
   */
  void (*stream_connected)(void *arg, void *socket, const char *addr, uint16_t port);

   /**
   * Callback invoked when a stream connection is closed or disconnected.
   *
   * @param arg User context pointer registered via msocket_set_handler.
   * @param socket Pointer to the disconnected msocket_t instance.
   */
  void (*stream_disconnected)(void *arg, void *socket);

   /**
   * Callback invoked when stream data arrives in the receive buffer.
   *
   * @param arg User context pointer registered via msocket_set_handler.
   * @param socket Pointer to the msocket_t instance receiving data.
   * @param data Pointer to raw received byte buffer.
   * @param num_bytes Total number of bytes available in the buffer.
   * @param consumed_bytes Output parameter: number of bytes parsed and consumed by the handler.
   * @param msg_size_hint Output parameter: optional hint for expected total message length.
   * @return MSOCKET_NO_ERROR on success, or error code on protocol/parsing failure.
   */
  msocket_error_t (*stream_data)(void *arg, void *socket, const uint8_t *data, const uint32_t num_bytes,
    uint32_t *consumed_bytes, uint32_t *msg_size_hint);

   /**
   * Callback periodically invoked during periods of socket inactivity.
   *
   * @param arg User context pointer registered via msocket_set_handler.
   * @param socket Pointer to the idle msocket_t instance.
   * @param elapsed_ms Milliseconds elapsed since last activity.
   */
  void (*stream_inactivity)(void *arg, void *socket, const uint32_t elapsed_ms);

   /**
   * Callback invoked when a datagram (UDP packet) is received.
   *
   * @param arg User context pointer registered via msocket_set_handler.
   * @param socket Pointer to the receiving msocket_t instance.
   * @param addr Sender IP address string.
   * @param port Sender UDP port.
   * @param data Pointer to received datagram payload.
   * @param num_bytes Length of received payload in bytes.
   */
  void (*datagram_msg)(
    void *arg, void *socket, const char *addr, uint16_t port, const uint8_t *data, const uint32_t num_bytes);
} msocket_handler_t;

typedef struct msocket_addr_info_tag
{
  uint16_t port;
  char addr[MSOCKET_ADDRSTRLEN];
} msocket_addr_info_t;

typedef msocket_addr_info_t msocketAddrInfo_t;

/**
 * OS peer credentials retrieved for a connected UNIX domain socket.
 */
typedef struct msocket_credentials_tag
{
  int pid; /**< Remote peer process ID (PID). */
  int uid; /**< Remote peer user ID (UID). */
  int gid; /**< Remote peer primary group ID (GID). */
} msocket_credentials_t;

/**
 * OS-level TCP keepalive configuration.
 *
 * When enable is true, SO_KEEPALIVE is enabled on TCP sockets.
 * Zero values for idle_s, interval_s, or count leave the corresponding
 * OS default unchanged.
 */
typedef struct msocket_tcp_keepalive_tag
{
  bool enable;         /**< Enable or disable SO_KEEPALIVE. */
  uint32_t idle_s;     /**< Seconds of inactivity before first keepalive probe (0 = OS default). */
  uint32_t interval_s; /**< Seconds between subsequent keepalive probes (0 = OS default). */
  uint32_t count;      /**< Number of failed probes before dropping connection (0 = OS default). */
} msocket_tcp_keepalive_t;

typedef struct msocket_tag
{
  msocket_addr_info_t stream_info;
  msocket_addr_info_t udp_info;
  adt_streambuffer_t stream_rx_buf;
  msocket_handler_t *handler_table;
  void *handler_arg;
  msocket_state_t state;
  uint8_t socket_mode;
  uint8_t address_family;
  bool tcp_nodelay;
  msocket_tcp_keepalive_t tcp_keepalive;
  uint32_t max_rx_buffer_size;
  uint32_t connect_timeout_ms;
  uint32_t inactivity_ms;
  uint32_t inactivity_call_ms;
  struct msocket_server_tag *server;
  struct msocket_os_tag *os;
  struct msocket_tls_tag *tls;
} msocket_t;

//////////////////////////////////////////////////////////////////////////////
// PUBLIC FUNCTION PROTOTYPES
//////////////////////////////////////////////////////////////////////////////

/**
 * Initializes an existing msocket instance.
 *
 * @param self Pointer to msocket_t instance.
 * @param address_family Address family (MSOCKET_ADDR_INET, MSOCKET_ADDR_INET6, MSOCKET_ADDR_UNIX, or
 * MSOCKET_ADDR_VSOCK).
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_create(msocket_t *self, uint8_t address_family);

/**
 * Destroys an msocket instance, closing any active connection and releasing internal resources.
 *
 * @param self Pointer to msocket_t instance.
 */
void msocket_destroy(msocket_t *self);

/**
 * Dynamically allocates and initializes a new msocket instance.
 *
 * @param address_family Address family (MSOCKET_ADDR_INET, MSOCKET_ADDR_INET6, MSOCKET_ADDR_UNIX, or
 * MSOCKET_ADDR_VSOCK).
 * @return Pointer to newly allocated msocket_t, or NULL on failure.
 */
msocket_t *msocket_new(uint8_t address_family);

/**
 * Destroys and frees an msocket instance previously allocated with msocket_new.
 *
 * @param self Pointer to msocket_t instance.
 */
void msocket_delete(msocket_t *self);

/**
 * Generic void-pointer destructor compatible with container callbacks (e.g. adt_ary_t).
 *
 * @param arg Pointer to msocket_t instance.
 */
void msocket_vdelete(void *arg);

/**
 * Closes active socket descriptors and terminates the background I/O thread.
 * Safe to call from within handler callbacks (prevents self-joining deadlocks).
 *
 * @param self Pointer to msocket_t instance.
 */
void msocket_close(msocket_t *self);

/**
 * Binds and configures a listening TCP socket or receiving UDP socket.
 *
 * @param self Pointer to msocket_t instance.
 * @param mode MSOCKET_MODE_STREAM or MSOCKET_MODE_DGRAM.
 * @param port Port number to bind (0 for OS-assigned ephemeral port).
 * @param addr IP address string to bind to, or NULL for INADDR_ANY.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_listen(msocket_t *self, uint8_t mode, uint16_t port, const char *addr);

/**
 * Binds and configures a listening UNIX domain socket (POSIX only).
 *
 * @param self Pointer to msocket_t instance.
 * @param socket_path Path to UNIX domain socket (abstract namespace supported if starting with \0).
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_unix_listen(msocket_t *self, const char *socket_path);

/**
 * Adopts an already-bound and listening UNIX domain socket file descriptor (POSIX only).
 *
 * @param self Pointer to msocket_t instance.
 * @param fd Pre-bound listening file descriptor (e.g. from systemd socket activation).
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_unix_listen_fd(msocket_t *self, int fd);

/**
 * Binds and configures a listening VSOCK socket (Linux only).
 *
 * @param self Pointer to msocket_t instance.
 * @param cid Context ID to bind to (e.g. MSOCKET_VMADDR_CID_ANY).
 * @param port VSOCK port number to bind to.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_vsock_listen(msocket_t *self, uint32_t cid, uint32_t port);

/**
 * Accepts an incoming client connection on a listening TCP or UNIX socket.
 *
 * @param self Listening msocket_t instance.
 * @param child Optional pre-allocated child socket, or NULL to dynamically allocate one.
 * @return Pointer to accepted child socket, or NULL on error / no pending connection.
 */
msocket_t *msocket_accept(msocket_t *self, msocket_t *child);

/**
 * Registers the event handler callback table and optional user context argument.
 *
 * @param self Pointer to msocket_t instance.
 * @param handler_table Pointer to handler callback table (copied internally).
 * @param handler_arg User context pointer passed to callback functions.
 */
void msocket_set_handler(msocket_t *self, const msocket_handler_t *handler_table, void *handler_arg);

/**
 * Associates a parent msocket_server instance with this socket for automatic reaping upon disconnection.
 *
 * NOTE: For servers created with default destructor (NULL or msocket_vdelete), accepted child
 * sockets are associated with the server automatically by the accept task. Manual association
 * is only needed when explicitly opting into automatic raw socket reaping under custom setups.
 *
 * @param self Pointer to msocket_t instance.
 * @param server Pointer to parent msocket_server instance, or NULL to detach.
 */
void msocket_set_server(msocket_t *self, struct msocket_server_tag *server);

/**
 * Starts the background I/O event thread for this socket.
 *
 * NOTE: For outgoing client connections, msocket_connect() and msocket_unix_connect()
 * start the I/O thread automatically.
 *
 * This function is primarily intended for server connection sockets accepted via
 * msocket_accept() / tcp_accept callback: once per-client callbacks and context have
 * been registered via msocket_set_handler(), msocket_start_io() must be called to
 * start receiving data on that connection.
 *
 * @param self Pointer to msocket_t instance.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_start_io(msocket_t *self);

/**
 * Initiates an outgoing TCP connection to a remote host.
 *
 * Accepts an IPv4/IPv6 literal or a hostname (resolved via getaddrinfo() for the
 * socket's configured address family). Calling msocket_close() from another thread
 * cancels an in-progress connect attempt.
 *
 * Requires a handler table to be registered beforehand via msocket_set_handler().
 * Upon connection, the background I/O event loop is launched automatically.
 *
 * @param self Pointer to msocket_t instance.
 * @param addr Target IP address (IPv4 or IPv6) or hostname string.
 * @param port Target TCP port.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_connect(msocket_t *self, const char *addr, uint16_t port);

/**
 * Initiates an outgoing UNIX domain socket connection.
 *
 * Requires a handler table to be registered beforehand via msocket_set_handler().
 * Upon connection, the background I/O event loop is launched automatically.
 *
 * @param self Pointer to msocket_t instance.
 * @param socket_path Path to remote UNIX socket.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_unix_connect(msocket_t *self, const char *socket_path);

/**
 * Retrieves the OS peer credentials (PID, UID, GID) for a connected UNIX socket.
 *
 * @param self Pointer to connected msocket_t instance.
 * @param credentials Output pointer to receive the peer credentials.
 * @return MSOCKET_NO_ERROR on success, MSOCKET_INVALID_ARGUMENT_ERROR on invalid parameters,
 *         MSOCKET_NOT_IMPLEMENTED_ERROR on unsupported platforms/socket types,
 *         or MSOCKET_SOCKET_ERROR on failure.
 */
msocket_error_t msocket_get_peer_credentials(const msocket_t *self, msocket_credentials_t *credentials);

/**
 * Initiates an outgoing VSOCK connection (Linux only).
 *
 * Requires a handler table to be registered beforehand via msocket_set_handler().
 * Upon connection, the background I/O event loop is launched automatically.
 *
 * @param self Pointer to msocket_t instance.
 * @param cid Target Context ID (e.g. MSOCKET_VMADDR_CID_HOST or specific guest CID).
 * @param port Target VSOCK port.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_vsock_connect(msocket_t *self, uint32_t cid, uint32_t port);

/**
 * Sends data to a specific destination over UDP.
 *
 * @param self Pointer to msocket_t instance (configured in MSOCKET_MODE_DGRAM).
 * @param addr Destination IP address string.
 * @param port Destination UDP port.
 * @param msg_data Pointer to data payload.
 * @param msg_len Length of payload in bytes.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_send_to(
  msocket_t *self, const char *addr, uint16_t port, const void *msg_data, uint32_t msg_len);

/**
 * Sends stream data over an established TCP or UNIX domain socket connection.
 *
 * Transmits with MSG_NOSIGNAL (where supported) to prevent raising SIGPIPE
 * if the remote peer has closed or disconnected.
 *
 * @param self Pointer to msocket_t instance (configured in MSOCKET_MODE_STREAM).
 * @param msg_data Pointer to data payload.
 * @param msg_len Length of payload in bytes.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_send(msocket_t *self, const void *msg_data, uint32_t msg_len);

/**
 * Enables or disables TCP_NODELAY (Nagle's algorithm) on a TCP socket.
 *
 * Defaults to true for backwards compatibility. May be called before
 * msocket_connect()/msocket_listen() (to configure new and accepted sockets)
 * or on an already-open TCP socket.
 *
 * @param self Pointer to msocket_t instance (MSOCKET_ADDR_INET or MSOCKET_ADDR_INET6).
 * @param enable True to enable TCP_NODELAY, false to disable it.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_set_tcp_nodelay(msocket_t *self, bool enable);

/**
 * Returns whether TCP_NODELAY is configured on this socket.
 *
 * @param self Pointer to msocket_t instance.
 * @return True if TCP_NODELAY is enabled, false otherwise.
 */
bool msocket_get_tcp_nodelay(const msocket_t *self);

/**
 * Configures OS-level TCP keepalive (SO_KEEPALIVE and probe parameters).
 *
 * Disabled by default. May be called before msocket_connect()/msocket_listen()
 * (inherited by accepted child sockets) or on an already-open TCP socket.
 *
 * @param self Pointer to msocket_t instance (MSOCKET_ADDR_INET or MSOCKET_ADDR_INET6).
 * @param config Pointer to keepalive configuration.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_set_tcp_keepalive(msocket_t *self, const msocket_tcp_keepalive_t *config);

/**
 * Retrieves the currently configured TCP keepalive settings for this socket.
 *
 * @param self Pointer to msocket_t instance.
 * @param config Output pointer to receive the keepalive configuration.
 * @return MSOCKET_NO_ERROR on success, or error code on failure.
 */
msocket_error_t msocket_get_tcp_keepalive(const msocket_t *self, msocket_tcp_keepalive_t *config);

/**
 * Configures an optional upper bound (in bytes) on buffered unread stream RX data.
 *
 * Pass 0 (default) for unlimited buffering. When non-zero, receiving or reserving
 * unread bytes beyond this cap closes and disconnects the stream cleanly.
 * Accepted child sockets inherit this setting from their listening socket.
 *
 * @param self Pointer to msocket_t instance.
 * @param max_bytes Maximum unread bytes permitted in stream_rx_buf (0 = unlimited).
 */
void msocket_set_max_rx_buffer_size(msocket_t *self, uint32_t max_bytes);

/**
 * Returns the configured maximum stream RX buffer size in bytes (0 = unlimited).
 *
 * @param self Pointer to msocket_t instance.
 * @return Configured maximum RX buffer size, or 0 if unlimited.
 */
uint32_t msocket_get_max_rx_buffer_size(const msocket_t *self);

/**
 * Configures an optional timeout (in milliseconds) for outgoing TCP connect() calls.
 *
 * Pass 0 (default) to use the OS default blocking connect timeout.
 * Applies to subsequent msocket_connect() and msocket_connect_tls() calls.
 *
 * @param self Pointer to msocket_t instance.
 * @param timeout_ms Maximum time in milliseconds to wait for TCP connect (0 = OS default).
 */
void msocket_set_connect_timeout_ms(msocket_t *self, uint32_t timeout_ms);

/**
 * Returns the configured TCP connect timeout in milliseconds (0 = OS default).
 *
 * @param self Pointer to msocket_t instance.
 * @return Configured connect timeout in milliseconds.
 */
uint32_t msocket_get_connect_timeout_ms(const msocket_t *self);

/**
 * Returns true if the calling thread is this socket's background I/O thread.
 *
 * Useful for wrappers/callbacks that need to avoid destroying an msocket
 * synchronously from inside its own event handler callback.
 *
 * @param self Pointer to msocket_t instance.
 * @return True if currently executing on self's I/O thread, false otherwise.
 */
bool msocket_is_io_thread(const msocket_t *self);

/**
 * Returns the current state of the socket (e.g. MSOCKET_STATE_ESTABLISHED, MSOCKET_STATE_CLOSING).
 *
 * @param self Pointer to msocket_t instance.
 * @return Socket state code.
 */
msocket_state_t msocket_state(msocket_t *self);

/**
 * Parses an endpoint string and determines whether it is an IPv4 address,
 * IPv6 address, UNIX domain socket path, VSOCK URI, or hostname.
 *
 * Supported formats:
 * - IPv4 with optional port: "127.0.0.1", "127.0.0.1:5000"
 * - IPv6 (bare or bracketed with optional port): "::1", "[::1]:5000"
 * - Hostname with optional port: "localhost", "apx.local:5000"
 * - VSOCK URI with optional 16-bit port: "vsock://2:5000", "vsock://host:5000", "vsock://local"
 *   (CID aliases: "any", "host", "local", "hypervisor", or numeric uint32 CID;
 *    use msocket_parse_vsock_endpoint() for full 32-bit VSOCK ports > 65535)
 * - UNIX socket / file path: "/tmp/apx.socket", "./test.socket"
 *
 * For endpoints without a port, port is set to 0.
 * The caller is responsible for freeing the returned address string via adt_str_delete().
 *
 * @param text The input string to parse.
 * @param address Pointer to adt_str_t* where the parsed address/CID string is stored.
 * @param port Optional pointer to uint16_t where the port number is stored (can be NULL).
 * @return Endpoint type (MSOCKET_ENDPOINT_*). Returns MSOCKET_ENDPOINT_ERROR on parse failure.
 */
msocket_endpoint_type_t msocket_parse_endpoint(const char *text, adt_str_t **address, uint16_t *port);

/**
 * Parses a VSOCK endpoint string into a 32-bit CID and 32-bit port.
 *
 * Accepts an optional "vsock://" prefix followed by "<cid>" or "<cid>:<port>",
 * where "<cid>" is a decimal uint32 or one of the symbolic aliases "any",
 * "host", "local", or "hypervisor". When ":<port>" is omitted, *port is set to 0.
 * An explicit ":0" port or invalid syntax returns MSOCKET_INVALID_ARGUMENT_ERROR.
 *
 * @param text The VSOCK endpoint string to parse.
 * @param cid Output pointer receiving the parsed 32-bit CID.
 * @param port Optional output pointer receiving the parsed 32-bit port (0 if omitted).
 * @return MSOCKET_NO_ERROR on success, or MSOCKET_INVALID_ARGUMENT_ERROR on failure.
 */
msocket_error_t msocket_parse_vsock_endpoint(const char *text, uint32_t *cid, uint32_t *port);

/* Backwards compatibility */
#define msocket_sethandler(s, t, a) msocket_set_handler(s, t, a)
#define msocket_sendto(s, a, p, d, l) msocket_send_to(s, a, p, d, l)
#define MSOCKET_MODE_UDP MSOCKET_MODE_DGRAM
#define MSOCKET_MODE_TCP MSOCKET_MODE_STREAM
#define tcp_accept stream_accept
#define tcp_connected stream_connected
#define tcp_disconnected stream_disconnected
#define tcp_data stream_data
#define tcp_inactivity stream_inactivity
#define udp_msg datagram_msg
#define tcp_rx_buf stream_rx_buf
#define tcp_info stream_info

/**
 * Attaches a TLS context to an msocket instance.
 *
 * @param self Pointer to msocket_t instance.
 * @param tls Pointer to msocket_tls_t context, or NULL to detach.
 */
void msocket_set_tls(msocket_t *self, struct msocket_tls_tag *tls);

/**
 * Retrieves the TLS context attached to an msocket instance.
 *
 * @param self Pointer to msocket_t instance.
 * @return Attached msocket_tls_t context pointer, or NULL if TLS is not attached.
 */
struct msocket_tls_tag *msocket_get_tls(const msocket_t *self);

/**
 * Initiates an outgoing TLS-encrypted TCP connection to a remote server.
 *
 * Requires a handler table to be registered beforehand via msocket_set_handler().
 * Upon successful TLS handshake, the background I/O event loop is launched automatically.
 *
 * @param self Pointer to msocket_t instance.
 * @param addr Target IP address or hostname string.
 * @param port Target TCP port.
 * @param tls_config Pointer to TLS configuration (CA cert and optional client cert/key for mTLS).
 * @return MSOCKET_NO_ERROR on success, MSOCKET_NOT_IMPLEMENTED_ERROR if built without MSOCKET_ENABLE_TLS,
 *         or error code on failure.
 */
msocket_error_t msocket_connect_tls(
  msocket_t *self, const char *addr, uint16_t port, const struct msocket_tls_config_tag *tls_config);

#ifdef __cplusplus
}
#endif

#endif /* MSOCKET_H */
