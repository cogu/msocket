"""OS-level resilience tests: real signal EINTR storms, real EMFILE recovery, and >FD_SETSIZE scaling."""

from __future__ import annotations

import os
import resource
import signal
import socket
import threading
import time

import pytest

from conftest import get_free_port

pytestmark = pytest.mark.skipif(os.name == "nt", reason="POSIX OS-level signal and rlimit tests")


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"Socket closed after {len(buf)}/{n} bytes")
        buf.extend(chunk)
    return bytes(buf)


def test_real_sigusr1_eintr_storm_during_accept_and_io(start_harness) -> None:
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
        "--catch-sigusr1",
        "--log-inactivity",
    )
    srv.wait_for_event("ready")

    stop_signals = threading.Event()

    def signal_storm() -> None:
        while not stop_signals.is_set():
            try:
                os.kill(srv.pid, signal.SIGUSR1)
            except ProcessLookupError:
                break
            time.sleep(0.005)

    storm_thread = threading.Thread(target=signal_storm, daemon=True)
    storm_thread.start()

    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5.0) as cli:
            cli.settimeout(5.0)
            # Active echo under continuous SIGUSR1 delivery (no spurious disconnects)
            for i in range(15):
                msg = f"signal-burst-{i:02d}".encode()
                cli.sendall(msg)
                assert _recv_exact(cli, len(msg)) == msg
                time.sleep(0.02)

            # Hold idle for >1.2s under continuous SIGUSR1 delivery: inactivity must still fire
            inact = srv.wait_for_event("inactivity", timeout=3.0)
            assert inact[0]["elapsed_ms"] >= 1000

        srv.wait_for_event("disconnected", count=1)
    finally:
        stop_signals.set()
        storm_thread.join(timeout=2.0)

    t0 = time.monotonic()
    srv.stop(timeout=3.0)
    assert (time.monotonic() - t0) < 2.0

    stopped = srv.wait_for_event("stopped")[0]
    assert stopped["sigusr1_count"] > 10


def test_real_emfile_recovery(start_harness) -> None:
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    target_nofile = 32
    if hard != resource.RLIM_INFINITY and hard < target_nofile:
        pytest.skip(f"RLIMIT_NOFILE hard limit ({hard}) too low for test")

    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)

    def lower_nofile() -> None:
        resource.setrlimit(resource.RLIMIT_NOFILE, (target_nofile, hard))

    srv = start_harness(
        "--mode",
        "server",
        "--transport",
        "tcp",
        "--bind",
        "127.0.0.1",
        "--port",
        str(port),
        preexec_fn=lower_nofile,
    )
    srv.wait_for_event("ready")

    held: list[socket.socket] = []
    try:
        # Open more clients than the server's FD limit so server hits genuine kernel EMFILE on accept().
        for _ in range(target_nofile + 6):
            s = socket.create_connection(("127.0.0.1", port), timeout=3.0)
            s.settimeout(2.0)
            held.append(s)

        # Give accept loop time to experience EMFILE backoff without dying.
        time.sleep(0.3)
        assert srv.proc.poll() is None, "Server exited on EMFILE instead of backing off"

        # Close all held clients so the server reaps FDs and recovers.
        for s in held:
            s.close()
        held.clear()

        # Wait briefly for cleanup thread to close server-side FDs.
        time.sleep(0.3)

        # A fresh client must now be accepted and echo normally.
        with socket.create_connection(("127.0.0.1", port), timeout=5.0) as recovery_cli:
            recovery_cli.settimeout(5.0)
            payload = b"recovered-after-emfile"
            recovery_cli.sendall(payload)
            assert _recv_exact(recovery_cli, len(payload)) == payload
    finally:
        for s in held:
            try:
                s.close()
            except OSError:
                pass

    srv.stop()


def test_high_fd_scaling_beyond_fd_setsize(start_harness) -> None:
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    needed_fds = 1400
    target_conns = 1050
    if hard != resource.RLIM_INFINITY and hard < needed_fds * 2:
        pytest.skip(f"RLIMIT_NOFILE hard limit ({hard}) too low for >FD_SETSIZE test")

    # Raise our own soft limit too so the Python client can hold 1050 sockets simultaneously.
    old_soft = soft
    new_soft = min(hard, 4096) if hard != resource.RLIM_INFINITY else 4096
    resource.setrlimit(resource.RLIMIT_NOFILE, (max(soft, new_soft), hard))

    port = get_free_port(socket.AF_INET, socket.SOCK_STREAM)

    def raise_nofile() -> None:
        resource.setrlimit(resource.RLIMIT_NOFILE, (max(soft, new_soft), hard))

    conns: list[socket.socket] = []
    try:
        srv = start_harness(
            "--mode",
            "server",
            "--transport",
            "tcp",
            "--bind",
            "127.0.0.1",
            "--port",
            str(port),
            preexec_fn=raise_nofile,
        )
        srv.wait_for_event("ready")

        for _ in range(target_conns):
            s = socket.create_connection(("127.0.0.1", port), timeout=5.0)
            s.settimeout(5.0)
            conns.append(s)

        # Verify I/O works on the highest-numbered sockets (well above FD_SETSIZE=1024).
        for s in conns[-10:]:
            msg = b"high-fd-poll-ok"
            s.sendall(msg)
            assert _recv_exact(s, len(msg)) == msg

        for s in conns:
            s.close()
        conns.clear()

        srv.wait_for_event("disconnected", count=target_conns, timeout=15.0)
        srv.stop(timeout=10.0)
    finally:
        for s in conns:
            try:
                s.close()
            except OSError:
                pass
        resource.setrlimit(resource.RLIMIT_NOFILE, (old_soft, hard))
