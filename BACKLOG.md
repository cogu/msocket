# msocket backlog

## 1. Handling of negative return code (Completed)

In msocket, when stream data processing returns an error, its internal io_task thread breaks out of the loop and terminates immediately without calling msocket_common_on_disconnected().
Can we improve this design?

Review the non-EINTR readiness-error exit path in [msocket_common.c](source/msocket_common.c) as part of this work. Define consistent error notification, connection-state updates, and cleanup when the I/O thread terminates unexpectedly. Keep intentional shutdown separate and avoid duplicate disconnect callbacks.

## 2. Recoverable accept errors must not stop the listener (Completed)

The readiness wait retries EINTR, but a failure of the actual accept() call returns NULL from [msocket_common.c](source/msocket_common.c). The accept loop in [msocket_server.c](source/msocket_server.c) then terminates and deletes the listener, including for EINTR, EACCES, or EPERM. Existing connections may continue, but no new connections are accepted.

- Distinguish recoverable errors from intentional shutdown and fatal listener errors.
- Retry interrupted accepts. Define a policy for permission-related failures: these are not necessarily temporary, so immediate unbounded retries could busy-loop.
- Preserve the original errno or Winsock error across failed-child cleanup if the caller uses it to classify the failure. Cleanup now checks descriptor validity; the historical close(-1) error overwrite was not established in this implementation.
- Add fault-injection tests verifying that a recoverable failure does not prevent a subsequent connection, while shutdown still terminates promptly.

This is a source-confirmed availability defect under the stated error conditions; remote exploitability has not been established.

## 3. Retry interrupted stream receives (Completed)

The plain recv() path in [msocket_common.c](source/msocket_common.c) treats every nonpositive result as disconnection, including EINTR on POSIX or WSAEINTR on Windows.

- Retry interrupted receives without reporting a peer disconnect.
- Preserve the existing handling of orderly peer closure and distinguish other receive errors.
- Add an injected-interruption test verifying that the connection remains usable.

## 4. Validate readiness retries under sustained signals (Completed)

The I/O readiness loop in [msocket_common.c](source/msocket_common.c) already separates actual timeouts from errors: EINTR retries, other errors exit, and only a genuine timeout advances inactivity handling. The old timeout misclassification is therefore fixed.

Retries after EINTR are immediate, however. Test CPU usage, inactivity accounting, and shutdown responsiveness under repeated interruptions before deciding whether additional pacing or deadline-based accounting is needed. A signal-storm CPU-spin vulnerability has not been demonstrated.

## 5. TCP_NODELAY should be optional (Completed)

In msocket, all TCP sockets are automatically using TCP_NODELAY. This feature should be optional using a setting or config.

## 6. Remove state MSOCKET_STATE_ACCEPTING (Completed)

The MSOCKET_STATE_ACCEPTING doesn't serve any purpose except for debugging. It should be removed.

## 7. Binding TCP address (Completed)

Currently, TCP server listens on all interfaces. Add support for selecting what interfaces to bind to.

## 8. Reset inactivity timer on receive and fix `inactivity_ms` data race (Completed)

In [msocket_common.c](source/msocket_common.c), `msocket_timeout_reset()` is currently called on `msocket_send()` and `msocket_send_to()`, but never when data is received in `io_read_stream()` or `io_read_dgram()`. As a result, receiving data from a peer does not reset `inactivity_ms`, making `stream_inactivity` unusable for RX or partial-frame timeout tracking.

- Reset `inactivity_ms` on successful stream/datagram receives in addition to sends.
- In `msocket_common_on_timeout()`, snapshot `self->inactivity_ms` into a local variable while holding `self->os->mutex` before unlocking and invoking `stream_inactivity()`, preventing a data race with concurrent `msocket_send()` resets.

## 9. Failed TLS handshake suppresses `stream_disconnected` (Completed)

In `io_task()` in [msocket_common.c](source/msocket_common.c), when `msocket_tls_handshake()` returns an error, `self->state` is set to `MSOCKET_STATE_CLOSING` immediately before calling `msocket_common_on_disconnected(self)`. Because `msocket_common_on_disconnected()` skips the callback whenever `self->state == MSOCKET_STATE_CLOSING`, `stream_disconnected` is never invoked on failed TLS or mTLS handshakes, leaving upper-layer connection objects leaked until external cleanup.

- Let `msocket_common_on_disconnected()` perform the `MSOCKET_STATE_CLOSING` transition so `stream_disconnected` fires consistently on TLS handshake failure (aligned with Item 1).

## 10. Optional OS-level TCP keepalive (Completed)

Accepted and connected TCP sockets do not currently enable `SO_KEEPALIVE`. When a remote peer crashes or loses network connectivity without sending FIN/RST, the TCP connection can stay half-open indefinitely.

- Add an optional TCP keepalive configuration API enabling `SO_KEEPALIVE` with configurable idle, interval, and probe count settings (Linux: `TCP_KEEPIDLE`, `TCP_KEEPINTVL`, `TCP_KEEPCNT`; Windows: `WSAIoctl(..., SIO_KEEPALIVE_VALS, ...)`).

## 11. Replace `select()` with `poll()` / `WSAPoll()` (Completed)

Both `msocket_accept()` and `io_task()` in [msocket_common.c](source/msocket_common.c) use `select()` with `fd_set`. On POSIX systems, `fd_set` is capped at `FD_SETSIZE` (`1024` on Linux), and passing any socket descriptor `>= FD_SETSIZE` to `FD_SET()` causes undefined behavior / stack corruption.

- Replace `select()` with `poll()` on POSIX (and `WSAPoll()` on Windows) so servers can safely scale beyond 1024 open file descriptors.
