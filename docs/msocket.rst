Socket Client and Peer (msocket)
================================

The ``msocket`` module represents the core socket abstraction in the library. It wraps low-level OS socket handles and runs an event-driven background worker thread for asynchronous read and write operations.

Features
--------

- **TCP / Stream**: Connects to remote TCP servers (IPv4 and IPv6) or acts as an accepted client peer.
- **TLS / mTLS**: Encrypted TCP connections with server and optional mutual client certificate authentication (see :doc:`msocket_tls`).
- **UDP / Datagram**: Sends and receives UDP datagrams with optional broadcast/multicast.
- **UNIX Domain Sockets**: Local IPC connections on POSIX systems, including systemd file descriptor adoption and peer credential inspection.
- **VSOCK**: Host/guest virtual machine sockets (``AF_VSOCK``) on Linux.
- **Callback Table**: Dispatches connect, disconnect, and incoming data events via :doc:`msocket_handler_t <socket_handler>`.

Handler Callbacks
-----------------

Applications register event callbacks using the :doc:`Socket Event Handler <socket_handler>` table to handle connection lifecycle events, data streaming, inactivity timeouts, and datagram messages.

See :doc:`Socket Event Handler <socket_handler>` for complete callback function signatures, parameter types, framing semantics, and implementation contracts.

API Reference
-------------


Lifecycle Functions
~~~~~~~~~~~~~~~~~~~

.. doxygenfunction:: msocket_create
.. doxygenfunction:: msocket_destroy
.. doxygenfunction:: msocket_new
.. doxygenfunction:: msocket_delete
.. doxygenfunction:: msocket_vdelete
.. doxygenfunction:: msocket_close

Configuration and Handlers
~~~~~~~~~~~~~~~~~~~~~~~~~~

.. doxygenstruct:: msocket_tcp_keepalive_tag
   :members:

.. doxygenfunction:: msocket_set_handler
.. doxygenfunction:: msocket_set_server
.. doxygenfunction:: msocket_set_tcp_nodelay
.. doxygenfunction:: msocket_get_tcp_nodelay
.. doxygenfunction:: msocket_set_tcp_keepalive
.. doxygenfunction:: msocket_get_tcp_keepalive
.. doxygenfunction:: msocket_set_max_rx_buffer_size
.. doxygenfunction:: msocket_get_max_rx_buffer_size
.. doxygenfunction:: msocket_set_connect_timeout_ms
.. doxygenfunction:: msocket_get_connect_timeout_ms

Connection and I/O Operations
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. doxygenfunction:: msocket_connect
.. doxygenfunction:: msocket_connect_tls
.. doxygenfunction:: msocket_unix_connect
.. doxygenfunction:: msocket_vsock_connect
.. doxygenfunction:: msocket_listen
.. doxygenfunction:: msocket_unix_listen
.. doxygenfunction:: msocket_unix_listen_fd
.. doxygenfunction:: msocket_vsock_listen
.. doxygenfunction:: msocket_accept
.. doxygenfunction:: msocket_start_io
.. doxygenfunction:: msocket_send
.. doxygenfunction:: msocket_send_to

TLS Context Accessors
~~~~~~~~~~~~~~~~~~~~~

.. doxygenfunction:: msocket_set_tls
.. doxygenfunction:: msocket_get_tls

Peer Credentials and State
~~~~~~~~~~~~~~~~~~~~~~~~~~

.. doxygenstruct:: msocket_credentials_tag
   :members:

.. doxygenfunction:: msocket_get_peer_credentials
.. doxygenfunction:: msocket_state
.. doxygenfunction:: msocket_is_io_thread
.. doxygenfunction:: msocket_parse_endpoint
.. doxygenfunction:: msocket_parse_vsock_endpoint
