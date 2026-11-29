"""TCP, UDP, socket-option, and peer-fault integration tests for msocket."""

from __future__ import annotations

import concurrent.futures
import socket
import struct
import sys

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


def test_tcp_ipv4_bind_address_and_stream_echo(start_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_harness("--mode", "server", "--transport", "tcp", "--bind", "127.0.0.1", "--port", str(port))
    ready = srv.wait_for_event("ready")[0]
    assert ready["bind"] == "127.0.0.1"
    assert ready["port"] == port

    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as cli:
        cli.settimeout(5.0)
        # 1. Byte-at-a-time fragmented writes
        trickle = b"fragmented-stream-payload"
        for b in trickle:
            cli.sendall(bytes([b]))
        assert _recv_exact(cli, len(trickle)) == trickle

        # 2. Larger 256 KiB payload across multiple kernel buffers
        large = bytes(range(256)) * 1024
        cli.sendall(large)
        assert _recv_exact(cli, len(large)) == large

    srv.wait_for_event("disconnected")
    srv.stop()


def test_tcp_ipv6_loopback_bind_and_echo(start_harness) -> None:
    if not ipv6_loopback_available():
        pytest.skip("IPv6 loopback not available")

    port = get_free_port(socket.AF_INET6, socket.SOCK_STREAM)
    srv = start_harness("--mode", "server", "--transport", "tcp6", "--bind", "::1", "--port", str(port))
    srv.wait_for_event("ready")

    with socket.create_connection(("::1", port), timeout=5.0) as cli:
        cli.settimeout(5.0)
        payload = b"hello-ipv6-msocket"
        cli.sendall(payload)
        assert _recv_exact(cli, len(payload)) == payload

    srv.wait_for_event("disconnected")
    srv.stop()


def test_tcp_nodelay_and_keepalive_options(start_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_harness(
        "--mode",
        "server",
        "--transport",
        "tcp",
        "--bind",
        "127.0.0.1",
        "--port",
        str(port),
        "--no-nodelay",
        "--keepalive",
        "25:7:4",
    )
    srv.wait_for_event("ready")

    cli = start_harness(
        "--mode",
        "client",
        "--transport",
        "tcp",
        "--host",
        "127.0.0.1",
        "--port",
        str(port),
        "--no-nodelay",
        "--keepalive",
        "30:10:5",
        "--send",
        "ping-options",
    )
    assert cli.wait(timeout=5.0) == 0

    accepted = srv.wait_for_event("accepted")[0]
    assert accepted["nodelay"] == 0
    assert accepted["keepalive"] == 1
    if sys.platform.startswith("linux"):
        assert accepted["keepidle"] == 25
        assert accepted["keepintvl"] == 7
        assert accepted["keepcnt"] == 4

    connected = cli.wait_for_event("connected")[0]
    assert connected["nodelay"] == 0
    assert connected["keepalive"] == 1
    if sys.platform.startswith("linux"):
        assert connected["keepidle"] == 30
        assert connected["keepintvl"] == 10
        assert connected["keepcnt"] == 5

    srv.wait_for_event("disconnected")
    srv.stop()


def test_abrupt_rst_and_half_close_disconnects(start_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_harness("--mode", "server", "--transport", "tcp", "--bind", "127.0.0.1", "--port", str(port))
    srv.wait_for_event("ready")

    # Client 1: Abrupt TCP RST via SO_LINGER(1, 0)
    s1 = socket.create_connection(("127.0.0.1", port), timeout=5.0)
    s1.sendall(b"before-rst")
    assert _recv_exact(s1, len(b"before-rst")) == b"before-rst"
    s1.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    s1.close()

    # Client 2: Half-close (FIN on write side)
    s2 = socket.create_connection(("127.0.0.1", port), timeout=5.0)
    s2.sendall(b"before-fin")
    assert _recv_exact(s2, len(b"before-fin")) == b"before-fin"
    s2.shutdown(socket.SHUT_WR)
    assert s2.recv(64) == b""
    s2.close()

    srv.wait_for_event("disconnected", count=2)
    srv.stop()


def test_concurrent_client_churn(start_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_harness("--mode", "server", "--transport", "tcp", "--bind", "127.0.0.1", "--port", str(port))
    srv.wait_for_event("ready")

    num_clients = 40

    def worker(idx: int) -> None:
        payload = f"client-{idx:03d}-".encode() * 32
        with socket.create_connection(("127.0.0.1", port), timeout=5.0) as cli:
            cli.settimeout(5.0)
            cli.sendall(payload)
            assert _recv_exact(cli, len(payload)) == payload

    with concurrent.futures.ThreadPoolExecutor(max_workers=12) as pool:
        futures = [pool.submit(worker, i) for i in range(num_clients)]
        for fut in futures:
            fut.result()

    srv.wait_for_event("accepted", count=num_clients, timeout=10.0)
    srv.wait_for_event("disconnected", count=num_clients, timeout=10.0)
    srv.stop()


def test_stream_data_error_triggers_clean_disconnect(start_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)
    srv = start_harness(
        "--mode",
        "server",
        "--transport",
        "tcp",
        "--bind",
        "127.0.0.1",
        "--port",
        str(port),
        "--error-on-data",
    )
    srv.wait_for_event("ready")

    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as cli:
        cli.settimeout(5.0)
        cli.sendall(b"trigger-handler-error")
        assert cli.recv(64) == b""

    discs = srv.wait_for_event("disconnected", count=1)
    assert len(discs) == 1
    srv.stop()


def test_udp_echo(start_harness) -> None:
    port = get_free_port(socket.AF_INET, socket.SOCK_DGRAM)
    srv = start_harness("--mode", "server", "--transport", "udp", "--bind", "127.0.0.1", "--port", str(port))
    srv.wait_for_event("ready")

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as cli:
        cli.settimeout(5.0)
        payload = b"hello-udp-msocket"
        cli.sendto(payload, ("127.0.0.1", port))
        data, _ = cli.recvfrom(1024)
        assert data == payload

    srv.stop()
