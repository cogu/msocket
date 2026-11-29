"""TLS and mTLS interoperability tests between msocket (Mbed TLS) and Python ssl (OpenSSL)."""

from __future__ import annotations

import socket
import ssl
import threading

import pytest

from conftest import TlsCertBundle, get_free_port


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"Socket closed after {len(buf)}/{n} bytes")
        buf.extend(chunk)
    return bytes(buf)


def test_tls_server_with_python_ssl_client(start_harness, tls_certs: TlsCertBundle) -> None:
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
        "--tls-cert",
        str(tls_certs.server_cert),
        "--tls-key",
        str(tls_certs.server_key),
    )
    srv.wait_for_event("ready")

    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=str(tls_certs.ca_cert))
    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as raw:
        with ctx.wrap_socket(raw, server_hostname="127.0.0.1") as tls_sock:
            tls_sock.settimeout(5.0)
            payload = b"tls-interop-payload-" * 6000  # ~120 KiB across multiple TLS records
            tls_sock.sendall(payload)
            assert _recv_exact(tls_sock, len(payload)) == payload

    srv.wait_for_event("disconnected")
    srv.stop()


def test_mtls_server_accepts_valid_and_rejects_invalid_clients(
    start_harness, tls_certs: TlsCertBundle
) -> None:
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
        "--tls-ca",
        str(tls_certs.ca_cert),
        "--tls-cert",
        str(tls_certs.server_cert),
        "--tls-key",
        str(tls_certs.server_key),
        "--require-client-cert",
    )
    srv.wait_for_event("ready")

    # 1. Valid client cert succeeds
    valid_ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=str(tls_certs.ca_cert))
    valid_ctx.load_cert_chain(certfile=str(tls_certs.client_cert), keyfile=str(tls_certs.client_key))
    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as raw:
        with valid_ctx.wrap_socket(raw, server_hostname="127.0.0.1") as tls_sock:
            tls_sock.settimeout(5.0)
            tls_sock.sendall(b"mtls-ok")
            assert _recv_exact(tls_sock, len(b"mtls-ok")) == b"mtls-ok"
    srv.wait_for_event("disconnected", count=1)

    # 2. Missing client cert is rejected and still triggers stream_disconnected on server
    no_cert_ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=str(tls_certs.ca_cert))
    with pytest.raises((ssl.SSLError, ConnectionResetError, BrokenPipeError, EOFError)):
        with socket.create_connection(("127.0.0.1", port), timeout=5.0) as raw:
            with no_cert_ctx.wrap_socket(raw, server_hostname="127.0.0.1") as tls_sock:
                tls_sock.settimeout(3.0)
                tls_sock.sendall(b"should-fail")
                _recv_exact(tls_sock, len(b"should-fail"))
    srv.wait_for_event("disconnected", count=2)

    # 3. Rogue-CA client cert is rejected and still triggers stream_disconnected on server
    rogue_ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=str(tls_certs.ca_cert))
    rogue_ctx.load_cert_chain(certfile=str(tls_certs.rogue_client_cert), keyfile=str(tls_certs.rogue_client_key))
    with pytest.raises((ssl.SSLError, ConnectionResetError, BrokenPipeError, EOFError)):
        with socket.create_connection(("127.0.0.1", port), timeout=5.0) as raw:
            with rogue_ctx.wrap_socket(raw, server_hostname="127.0.0.1") as tls_sock:
                tls_sock.settimeout(3.0)
                tls_sock.sendall(b"should-fail-rogue")
                _recv_exact(tls_sock, len(b"should-fail-rogue"))
    srv.wait_for_event("disconnected", count=3)

    srv.stop()


def test_tls_abrupt_disconnect_mid_handshake(start_harness, tls_certs: TlsCertBundle) -> None:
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
        "--tls-cert",
        str(tls_certs.server_cert),
        "--tls-key",
        str(tls_certs.server_key),
    )
    srv.wait_for_event("ready")

    # Plain TCP peer connects and closes before TLS ClientHello
    raw = socket.create_connection(("127.0.0.1", port), timeout=5.0)
    raw.close()
    srv.wait_for_event("disconnected", count=1)

    # Server stays healthy for a subsequent real TLS client
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=str(tls_certs.ca_cert))
    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as raw2:
        with ctx.wrap_socket(raw2, server_hostname="127.0.0.1") as tls_sock:
            tls_sock.settimeout(5.0)
            tls_sock.sendall(b"after-aborted-handshake")
            assert _recv_exact(tls_sock, len(b"after-aborted-handshake")) == b"after-aborted-handshake"
    srv.wait_for_event("disconnected", count=2)
    srv.stop()


def test_tls_client_harness_against_python_ssl_server(
    start_harness, tls_certs: TlsCertBundle
) -> None:
    server_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    server_ctx.load_cert_chain(certfile=str(tls_certs.server_cert), keyfile=str(tls_certs.server_key))

    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    port = int(listener.getsockname()[1])
    listener.listen(4)
    listener.settimeout(5.0)

    def serve_two() -> None:
        for _ in range(2):
            try:
                conn, _ = listener.accept()
            except OSError:
                return
            try:
                with server_ctx.wrap_socket(conn, server_side=True) as tls_conn:
                    tls_conn.settimeout(3.0)
                    data = tls_conn.recv(4096)
                    if data:
                        tls_conn.sendall(data)
            except (ssl.SSLError, OSError):
                pass
            finally:
                try:
                    conn.close()
                except OSError:
                    pass

    thread = threading.Thread(target=serve_two, daemon=True)
    thread.start()

    try:
        # 1. Trusted CA succeeds
        cli_ok = start_harness(
            "--mode",
            "client",
            "--transport",
            "tcp",
            "--host",
            "127.0.0.1",
            "--port",
            str(port),
            "--tls-ca",
            str(tls_certs.ca_cert),
            "--send",
            "hello-from-msocket-tls-client",
        )
        assert cli_ok.wait(timeout=5.0) == 0
        recvd = cli_ok.wait_for_event("received")
        assert sum(e["bytes"] for e in recvd) == len("hello-from-msocket-tls-client")

        # 2. Untrusted CA fails TLS handshake and emits disconnected cleanly
        cli_bad = start_harness(
            "--mode",
            "client",
            "--transport",
            "tcp",
            "--host",
            "127.0.0.1",
            "--port",
            str(port),
            "--tls-ca",
            str(tls_certs.rogue_ca_cert),
            "--send",
            "should-not-complete",
        )
        rc = cli_bad.wait(timeout=5.0)
        assert rc != 0
        cli_bad.wait_for_event("disconnected", count=1)
    finally:
        listener.close()
        thread.join(timeout=5.0)
