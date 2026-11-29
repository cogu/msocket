"""POSIX UNIX domain socket integration tests (filesystem, abstract, FD adoption, SO_PEERCRED)."""

from __future__ import annotations

import os
import socket
import sys
import uuid
from pathlib import Path

import pytest

pytestmark = pytest.mark.skipif(os.name == "nt", reason="UNIX domain sockets are POSIX-only")


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"Socket closed after {len(buf)}/{n} bytes")
        buf.extend(chunk)
    return bytes(buf)


def test_unix_filesystem_socket_and_peer_credentials(start_harness, tmp_path: Path) -> None:
    sock_path = tmp_path / "msocket_test.sock"
    srv = start_harness("--mode", "server", "--transport", "unix", "--path", str(sock_path))
    srv.wait_for_event("ready")

    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as cli:
        cli.settimeout(5.0)
        cli.connect(str(sock_path))
        payload = b"unix-peercred-check"
        cli.sendall(payload)
        assert _recv_exact(cli, len(payload)) == payload

    accepted = srv.wait_for_event("accepted")[0]
    if sys.platform.startswith("linux"):
        assert accepted["peer_pid"] == os.getpid()
        assert accepted["peer_uid"] == os.getuid()
        assert accepted["peer_gid"] == os.getgid()

    srv.wait_for_event("disconnected")
    srv.stop()
    assert not sock_path.exists()


@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="Abstract UNIX namespace is Linux-only")
def test_unix_abstract_socket_echo(start_harness) -> None:
    abstract_name = f"@msocket_pytest_{os.getpid()}_{uuid.uuid4().hex[:8]}"
    srv = start_harness("--mode", "server", "--transport", "unix", "--path", abstract_name)
    srv.wait_for_event("ready")

    # 1. External Python AF_UNIX client
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as cli:
        cli.settimeout(5.0)
        cli.connect("\0" + abstract_name[1:])
        payload = b"abstract-namespace-echo"
        cli.sendall(payload)
        assert _recv_exact(cli, len(payload)) == payload

    # 2. Harness C client
    cli_proc = start_harness(
        "--mode",
        "client",
        "--transport",
        "unix",
        "--path",
        abstract_name,
        "--send",
        "abstract-from-c",
    )
    assert cli_proc.wait(timeout=5.0) == 0
    recvd = cli_proc.wait_for_event("received")
    assert sum(e["bytes"] for e in recvd) == len("abstract-from-c")

    srv.wait_for_event("disconnected", count=2)
    srv.stop()


def test_unix_prebound_fd_adoption(start_harness, tmp_path: Path) -> None:
    sock_path = tmp_path / "adopted.sock"
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        listener.bind(str(sock_path))
        listener.listen(16)
        fd = listener.fileno()
        os.set_inheritable(fd, True)

        srv = start_harness(
            "--mode",
            "server",
            "--transport",
            "unix-fd",
            "--fd",
            str(fd),
            pass_fds=(fd,),
        )
        srv.wait_for_event("ready")
    finally:
        listener.close()

    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as cli:
        cli.settimeout(5.0)
        cli.connect(str(sock_path))
        payload = b"systemd-fd-activation"
        cli.sendall(payload)
        assert _recv_exact(cli, len(payload)) == payload

    srv.wait_for_event("disconnected")
    srv.stop()
