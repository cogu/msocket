![unit tests](https://github.com/cogu/msocket/workflows/unit%20tests/badge.svg)
[![Documentation Status](https://readthedocs.org/projects/msocket/badge/?version=latest)](https://msocket.readthedocs.io/en/latest/?badge=latest)

# msocket

Event-driven socket wrapper for Linux and Windows.

Online documentation and API reference: **[msocket.readthedocs.io](https://msocket.readthedocs.io/)**

## What is it?

**msocket** is a platform-independent, event-driven socket library written in C (C99 and later). It abstracts the tedious work of setting up socket structures directly using the WinSock2 or BSD socket APIs into a clean, callback-driven interface.

It allows applications to register callbacks when lifecycle events occur on a socket (such as connection established, disconnected, or new data received). The `msocket` library manages the low-level details of the OS-level socket objects and background worker threads, functioning identically across Linux and Windows:

* **TCP Client and Server**: Stream communication supporting IPv4 and IPv6, specific interface binding, optional `TCP_NODELAY`, OS-level `SO_KEEPALIVE`, connect timeouts, and RX buffer caps.
* **TLS Transport (Mbed TLS)**: Secure stream transport supporting TLS 1.2+ server and client, fail-closed certificate validation, mutual TLS (mTLS), and bounded handshake timeouts (optional).
* **UDP Client and Server**: Datagram communication with support for unicast and multicast.
* **UNIX Domain Sockets**: High-performance local inter-process communication on Linux and POSIX platforms, including abstract sockets, systemd FD adoption, and `SO_PEERCRED` peer credentials.
* **VSOCK**: Virtual machine host/guest communication (`AF_VSOCK`) on Linux.
* **Event-Driven Asynchronous I/O**: Integrated `poll()`/`WSAPoll()` worker threads monitor socket activity and dispatch connect, disconnect, inactivity, and data callbacks.
* **In-Memory Testing Framework**: Built-in mock socket implementation (`testsocket` and `testsocket_spy`) enabling unit testing of network protocols and message parsing without OS network sockets.
* **Cross-Platform**: Native Linux (POSIX) and native Windows (WinSock2) support with clean C99 public headers that do not leak OS header baggage.

### Available Components

| Component | Header | Category | Description |
|-----------|--------|----------|-------------|
| `msocket` | `msocket.h` | Core | Client/peer event-driven socket handling TCP, UDP, and UNIX domains |
| `msocket_server` | `msocket_server.h` | Core | Server connection listener and client socket lifecycle manager |
| `msocket_tls` | `msocket_tls.h` | Core | TLS transport configuration, context management, and mTLS verification (optional) |
| `msocket_adapter` | `msocket_adapter.h` | C++ | RAII C++ wrapper classes (`Socket`, `TcpSocket`, `TestSocket`, `TcpServer`) and legacy adapter |
| `testsocket` | `testsocket.h` | Testing | In-memory mock socket engine for protocol testing without network access |
| `testsocket_spy` | `testsocket_spy.h` | Testing | Mock socket spy for recording sent data and verifying interactions in unit tests |

## Where is it used?

* [cogu/c-apx](https://github.com/cogu/c-apx)
* [cogu/cpp-apx](https://github.com/cogu/cpp-apx)


## Dependencies

### Required
* [cogu/adt](https://github.com/cogu/adt) (v0.3.7 or later)

### Optional
* [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (v3.x or v2.x): Enables TLS stream transport and mutual TLS (mTLS) verification (`MSOCKET_ENABLE_TLS=ON`). When building standalone, `msocket` will automatically detect a sibling `../mbedtls` folder or look for a system-installed Mbed TLS via `find_package(MbedTLS)`. If Mbed TLS is not found or TLS is disabled, plain TCP, UDP, and UNIX socket support remain available, and the [TLS integration tests](pytests/README.md) are skipped.

When building standalone unit tests, clone dependencies side by side:

```bash
cd ~/repo
git clone https://github.com/cogu/adt.git
# Optional, for TLS support:
git clone --branch mbedtls-3.6.8 --recurse-submodules https://github.com/Mbed-TLS/mbedtls.git
git clone https://github.com/cogu/msocket.git
cd msocket
```

## Building with CMake

### Using CMake Presets (Clang + Ninja)

The presets use `cmake/clang-toolchain.cmake` to auto-detect Clang (`clang-22`/`clang++-22`, `clang-21`/`clang++-21`, or `clang`/`clang++`) and the matching `clang-tidy` version. Pass `-DMSOCKET_CLANG_VERSION=21` (or `22`) to pin a specific major version.

```bash
# Run unit tests
cmake --preset clang-test && cmake --build --preset clang-test && ctest --preset clang-test

# Pin a specific Clang version (for example: Clang 21)
cmake --preset clang-test -DMSOCKET_CLANG_VERSION=21

# Address and Undefined Behavior Sanitizers (ASan + UBSan)
cmake --preset clang-asan && cmake --build --preset clang-asan && ctest --preset clang-asan

# ThreadSanitizer (TSan)
cmake --preset clang-tsan && cmake --build --preset clang-tsan && ctest --preset clang-tsan -V

# Static Analysis
cmake --preset clang-tidy && cmake --build --preset clang-tidy
```

CTest uses the native test runner's exit status, so a failed assertion or a sanitizer's nonzero exit fails the test even if the runner printed `OK`.

## Examples

To build the example applications, configure CMake with `-DBUILD_EXAMPLES=ON`:

```bash
cmake -B build -DBUILD_EXAMPLES=ON
cmake --build build

# Terminal 1: Run Echo Server
./build/examples/echo_server 5000

# Terminal 2: Run Echo Client
./build/examples/echo_client 127.0.0.1 5000
```

### Manual CMake Workflows (Linux and Windows)

For Windows, use a "Native tools command prompt" from your Visual Studio installation. It comes with a cmake binary that by default chooses the appropriate compiler version.

#### Running unit tests

Configure:

```sh
cmake -S . -B build-test -GNinja -DUNIT_TEST=ON
```

Build:

```sh
cmake --build build-test
```

Run test cases:

```sh
ctest --test-dir build-test --output-on-failure
```

#### Building examples

Configure:

```sh
cmake -S . -B build -GNinja -DBUILD_EXAMPLES=ON
```

Build:

```sh
cmake --build build
```

### CMake Options

| CMake Option | Usage | Default | Description |
|---|---|---|---|
| `UNIT_TEST` | `-DUNIT_TEST=ON` | `OFF` | Enables building unit tests (`msocket_unit`) and integration test harnesses (`msocket_test_harness`, `msocket_cpp_harness`); registers `pytests/` via CTest when `pytest` is available (see [`pytests/README.md`](pytests/README.md)) |
| `BUILD_EXAMPLES` | `-DBUILD_EXAMPLES=ON` | `OFF` | Enables building example executables (`echo_server`, `echo_client`) |
| `MSOCKET_ENABLE_TLS` | `-DMSOCKET_ENABLE_TLS=ON` | `ON` | Enables TLS support via Mbed TLS (auto-disabled if Mbed TLS is not found) |
| `MSOCKET_SANITIZERS` | `-DMSOCKET_SANITIZERS="address,undefined"` | `""` | Enables compiler sanitizers (GCC / Clang) |
| `MSOCKET_CLANG_VERSION` | `-DMSOCKET_CLANG_VERSION=21` | `""` | Pin Clang/clang-tidy major version (toolchain) |
| `MSOCKET_ENABLE_CLANG_TIDY` | `-DMSOCKET_ENABLE_CLANG_TIDY=ON` | `OFF` | Enables clang-tidy static analysis |
| `ENABLE_MSVC_ANALYZE` | `-DENABLE_MSVC_ANALYZE=ON` | `OFF` | Enables MSVC static code analysis (`/analyze`) |
| `ADT_DIR` | `-DADT_DIR="/path/to/adt"` | `../adt` | Path to `adt` repository |
| `MBEDTLS_DIR` | `-DMBEDTLS_DIR="/path/to/mbedtls"` | `../mbedtls` | Path to `mbedtls` repository (when building standalone) |

## License

This project is licensed under the MIT License. See [LICENSE](LICENSE) for details.
