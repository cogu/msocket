# Integration Tests (`pytests`)

This directory contains Python-based integration and OS-level resilience tests for `msocket` using `pytest`. These tests complement the C unit tests (`msocket_unit`) by driving the compiled [`msocket_test_harness`](../tests/msocket_test_harness.c) binary across real process boundaries, external Python `socket`/`ssl` peers, POSIX signals, and kernel resource limits.

---

## Prerequisites

Before running the tests, build the test harness binary and install the Python test dependencies:

```bash
# 1. Build the C unit test binary and integration test harness
cmake --preset clang-test
cmake --build --preset clang-test

# 2. Create a virtual environment (if not already present) and install dependencies
python3 -m venv .venv
.venv/bin/pip install -r pytests/requirements.txt
```

> **Note**: TLS/mTLS interoperability tests ([`test_tls_interop.py`](test_tls_interop.py)) require a test harness built with Mbed TLS support and the `openssl` CLI. They are skipped automatically if either is unavailable. The fixture generates temporary test certificates; no manual certificate setup is needed.

---

## Running the Tests

Run directly with `pytest` from the `msocket/` root directory:

```bash
.venv/bin/pytest -v
# Or run in parallel with pytest-xdist:
.venv/bin/pytest -v -n auto
```

Or run through `ctest` (which runs both `msocket_unit` and `msocket_integration` and sets `MSOCKET_BUILD_DIR` automatically):

```bash
ctest --preset clang-test
ctest --preset clang-asan   # Runs both unit and pytest suites under ASan + UBSan
ctest --preset clang-tsan   # Runs both unit and pytest suites under TSan

# Run only the pytest integration suite via CTest label:
ctest --preset clang-test -L integration
```

---

## Test Suites

| Module | Scope |
|---|---|
| [`test_tcp_and_options.py`](test_tcp_and_options.py) | IPv4/IPv6 specific bind addresses, fragmented & 256 KiB stream echo, `TCP_NODELAY` & `SO_KEEPALIVE` socket options, `SO_LINGER` `RST` / half-close disconnects, 40-client concurrent churn, `stream_data` error disconnects, and UDP echo. |
| [`test_unix_sockets.py`](test_unix_sockets.py) | POSIX UNIX domain filesystem sockets, cross-process `SO_PEERCRED` (`PID`/`UID`/`GID`) verification, Linux abstract namespace interop, and inherited pre-bound FD adoption (`msocket_server_unix_start_fd`). |
| [`test_tls_interop.py`](test_tls_interop.py) | Mbed TLS ↔ OpenSSL (Python `ssl`) TLS streaming, mTLS valid/missing/untrusted client certificates (including `stream_disconnected` on handshake failure), abrupt mid-handshake closes, and `msocket` TLS client verification. |
| [`test_os_resilience.py`](test_os_resilience.py) | Real `SIGUSR1` `EINTR` storms (echo, inactivity accounting, and prompt `SIGTERM` shutdown), real kernel `EMFILE` recovery via `RLIMIT_NOFILE`, and `> FD_SETSIZE` scaling (`1,050` simultaneous connections). |
| [`test_cpp_adapter.py`](test_cpp_adapter.py) | Multi-process tests for the C++ `msocket_adapter` API (`TcpServer`, `TcpSocket`, `ServerListener`, `SocketListener`) via [`msocket_cpp_harness`](../tests/msocket_cpp_harness.cpp): IPv4/IPv6/UNIX echo, 25-client churn + TCP `RST`, handler errors, RX buffer caps, and external Python interop. |

---

## Test Fixtures

All shared fixtures and helper classes are defined in [`conftest.py`](conftest.py).

### 1. Binary Discovery Fixture (Session Scope)

| Fixture | Return Type | Environment Override | Description |
|---|---|---|---|
| `harness_bin` | `Path` | `MSOCKET_BUILD_DIR` | Absolute path to `msocket_test_harness`. Checks `$MSOCKET_BUILD_DIR/tests/` first, then `build/clang-test/`, `build/gcc-test/`, `build/clang-asan/`, and `build/clang-tsan/`. |

### 2. Process Factory Fixture (Function Scope)

#### `start_harness`
Factory fixture returning a callable `_start(*cli_args, pass_fds=(), preexec_fn=None) -> HarnessProcess`.

* **Event synchronization**: Captures line-buffered JSON events emitted on `stdout` (`ready`, `accepted`, `connected`, `received`, `inactivity`, `disconnected`, `stopped`) in a background thread so tests can block deterministically without arbitrary sleeps.
* **Clean teardown**: Sends `SIGTERM` on `stop()`, verifies a clean exit code `0` (catching ASan/TSan/UBSan failures automatically), and guarantees cleanup of any remaining child processes on test failure.

### 3. TLS Certificate Bundle Fixture (Session Scope)

#### `tls_certs`
Generates an ephemeral X.509 certificate bundle in a temporary directory using `openssl` and returns a `TlsCertBundle` containing:
* `ca_cert` — Trusted test CA certificate.
* `server_cert`, `server_key` — Server certificate/key with SAN `IP:127.0.0.1,DNS:localhost`.
* `client_cert`, `client_key` — Trusted client certificate/key for mTLS.
* `rogue_ca_cert`, `rogue_client_cert`, `rogue_client_key` — Untrusted CA and client credentials for negative verification tests.

---

## Helper Classes and Utilities

| Class / Function | Description |
|---|---|
| `HarnessProcess` | Wraps a running `msocket_test_harness` subprocess. Provides `.wait_for_event(name, timeout, predicate, count)`, `.wait(timeout)`, `.stop(timeout, expect_zero)`, `.events`, and `.stderr_text()`. |
| `get_free_port(family, sock_type)` | Allocates an available ephemeral loopback port (`AF_INET`/`AF_INET6`, `SOCK_STREAM`/`SOCK_DGRAM`). |
| `ipv6_loopback_available()` | Returns `True` if `::1` is bindable on the host. |

---

## Example Usage

```python
import socket
from conftest import get_free_port


def test_tcp_echo_example(start_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_harness(
        "--mode", "server",
        "--transport", "tcp",
        "--bind", "127.0.0.1",
        "--port", str(port),
    )
    srv.wait_for_event("ready")

    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as cli:
        cli.sendall(b"hello msocket")
        assert cli.recv(64) == b"hello msocket"

    srv.wait_for_event("disconnected")
    srv.stop()
```
