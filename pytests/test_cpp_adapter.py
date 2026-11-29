"""Multi-process integration tests for the C++ msocket_adapter API (TcpServer / TcpSocket)."""

from __future__ import annotations

import concurrent.futures
import os
import socket
import struct
import threading
from pathlib import Path

import pytest

from conftest import get_free_port, ipv6_loopback_available


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"Socket closed after {len(buf)}/{n} bytes")
        buf.extend(chunk)
    return bytes(buf)


def test_cpp_server_ipv4_fragmented_and_large_echo(start_cpp_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_cpp_harness(
        "--mode", "server", "--transport", "tcp", "--bind", "127.0.0.1", "--port", str(port)
    )
    srv.wait_for_event("ready")

    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as cli:
        cli.settimeout(5.0)
        trickle = b"cpp-trickle-stream"
        for b in trickle:
            cli.sendall(bytes([b]))
        assert _recv_exact(cli, len(trickle)) == trickle

        large = bytes(range(256)) * 512  # 128 KiB
        cli.sendall(large)
        assert _recv_exact(cli, len(large)) == large

    srv.wait_for_event("disconnected", count=1)
    srv.stop()


def test_cpp_server_ipv6_echo(start_cpp_harness) -> None:
    if not ipv6_loopback_available():
        pytest.skip("IPv6 loopback not available")

    port = get_free_port(socket.AF_INET6, socket.SOCK_STREAM)
    srv = start_cpp_harness(
        "--mode", "server", "--transport", "tcp6", "--bind", "::1", "--port", str(port)
    )
    srv.wait_for_event("ready")

    with socket.create_connection(("::1", port), timeout=5.0) as cli:
        cli.settimeout(5.0)
        payload = b"hello-cpp-ipv6"
        cli.sendall(payload)
        assert _recv_exact(cli, len(payload)) == payload

    srv.wait_for_event("disconnected", count=1)
    srv.stop()


def test_cpp_server_concurrent_churn_and_rst(start_cpp_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_cpp_harness(
        "--mode", "server", "--transport", "tcp", "--bind", "127.0.0.1", "--port", str(port)
    )
    srv.wait_for_event("ready")

    num_clients = 25

    def worker(idx: int) -> None:
        payload = f"cpp-churn-{idx:02d}-".encode() * 32
        s = socket.create_connection(("127.0.0.1", port), timeout=5.0)
        try:
            s.settimeout(5.0)
            s.sendall(payload)
            assert _recv_exact(s, len(payload)) == payload
            if idx % 5 == 0:
                s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        finally:
            s.close()

    with concurrent.futures.ThreadPoolExecutor(max_workers=10) as pool:
        futures = [pool.submit(worker, i) for i in range(num_clients)]
        for fut in futures:
            fut.result()

    srv.wait_for_event("accepted", count=num_clients, timeout=10.0)
    srv.wait_for_event("disconnected", count=num_clients, timeout=10.0)
    srv.stop()


def test_cpp_server_error_on_data_and_rx_cap(start_cpp_harness) -> None:
    # 1. Handler error triggers disconnect
    port1 = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv1 = start_cpp_harness(
        "--mode",
        "server",
        "--transport",
        "tcp",
        "--bind",
        "127.0.0.1",
        "--port",
        str(port1),
        "--error-on-data",
    )
    srv1.wait_for_event("ready")
    with socket.create_connection(("127.0.0.1", port1), timeout=5.0) as cli:
        cli.settimeout(5.0)
        cli.sendall(b"boom")
        assert cli.recv(64) == b""
    srv1.wait_for_event("disconnected", count=1)
    srv1.stop()

    # 2. RX buffer cap disconnects peer exceeding 64 unconsumed bytes
    port2 = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv2 = start_cpp_harness(
        "--mode",
        "server",
        "--transport",
        "tcp",
        "--bind",
        "127.0.0.1",
        "--port",
        str(port2),
        "--max-rx",
        "64",
        "--consume-none",
    )
    srv2.wait_for_event("ready")
    with socket.create_connection(("127.0.0.1", port2), timeout=5.0) as cli:
        cli.settimeout(5.0)
        cli.sendall(b"X" * 128)
        assert cli.recv(64) == b""
    srv2.wait_for_event("disconnected", count=1)
    srv2.stop()


def test_cpp_client_against_python_tcp_server(start_cpp_harness) -> None:
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    port = int(listener.getsockname()[1])
    listener.listen(4)
    listener.settimeout(5.0)

    def serve_once() -> None:
        conn, _ = listener.accept()
        try:
            conn.settimeout(5.0)
            data = conn.recv(4096)
            if data:
                conn.sendall(data)
        finally:
            conn.close()

    thread = threading.Thread(target=serve_once, daemon=True)
    thread.start()

    try:
        cli = start_cpp_harness(
            "--mode",
            "client",
            "--transport",
            "tcp",
            "--host",
            "127.0.0.1",
            "--port",
            str(port),
            "--connect-timeout",
            "1000",
            "--no-nodelay",
            "--send",
            "hello-from-cpp-client",
        )
        assert cli.wait(timeout=5.0) == 0
        recvd = cli.wait_for_event("received")
        assert sum(e["bytes"] for e in recvd) == len("hello-from-cpp-client")
    finally:
        listener.close()
        thread.join(timeout=5.0)


@pytest.mark.skipif(os.name == "nt", reason="UNIX domain sockets are POSIX-only")
def test_cpp_server_and_client_over_unix_socket(start_cpp_harness, tmp_path: Path) -> None:
    sock_path = tmp_path / "cpp_adapter.sock"
    srv = start_cpp_harness("--mode", "server", "--transport", "unix", "--path", str(sock_path))
    srv.wait_for_event("ready")

    # 1. External Python AF_UNIX client
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as py_cli:
        py_cli.settimeout(5.0)
        py_cli.connect(str(sock_path))
        py_cli.sendall(b"py-to-cpp-unix")
        assert _recv_exact(py_cli, len(b"py-to-cpp-unix")) == b"py-to-cpp-unix"

    # 2. C++ TcpSocket client over UNIX socket
    cpp_cli = start_cpp_harness(
        "--mode",
        "client",
        "--transport",
        "unix",
        "--path",
        str(sock_path),
        "--send",
        "cpp-to-cpp-unix",
    )
    assert cpp_cli.wait(timeout=5.0) == 0
    recvd = cpp_cli.wait_for_event("received")
    assert sum(e["bytes"] for e in recvd) == len("cpp-to-cpp-unix")

    srv.wait_for_event("disconnected", count=2)
    srv.stop()
    assert not sock_path.exists()
