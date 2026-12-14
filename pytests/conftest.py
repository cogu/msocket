"""Pytest fixtures and harness helpers for msocket integration tests."""

from __future__ import annotations

import json
import os
import shutil
import signal
import socket
import subprocess
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

import pytest

MSOCKET_ROOT = Path(__file__).resolve().parent.parent


def find_binary(base_name: str) -> Path:
    """Locate a compiled msocket test binary."""
    exe_name = f"{base_name}.exe" if os.name == "nt" else base_name
    candidates: list[Path] = []

    build_dir = os.environ.get("MSOCKET_BUILD_DIR")
    if build_dir:
        base = Path(build_dir)
        candidates.extend(
            [
                base / "tests" / exe_name,
                base / "tests" / "Debug" / exe_name,
                base / "tests" / "Release" / exe_name,
                base / exe_name,
            ]
        )

    for preset in ("clang-test", "gcc-test", "clang-asan", "clang-tsan"):
        candidates.append(MSOCKET_ROOT / "build" / preset / "tests" / exe_name)

    for path in candidates:
        if path.is_file() and os.access(path, os.X_OK):
            return path

    searched = "\n  ".join(str(p) for p in candidates)
    raise FileNotFoundError(
        f"Could not find {exe_name}. Build a test preset first (e.g. `cmake --build --preset clang-test`).\n"
        f"Searched:\n  {searched}"
    )


def find_harness_binary() -> Path:
    """Locate the compiled msocket_test_harness executable."""
    return find_binary("msocket_test_harness")


def get_free_port(family: int = socket.AF_INET, sock_type: int = socket.SOCK_STREAM) -> int:
    """Allocate an available ephemeral port for the given address family and socket type."""
    bind_host = "::1" if family == socket.AF_INET6 else "127.0.0.1"
    with socket.socket(family, sock_type) as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind((bind_host, 0))
        return int(s.getsockname()[1])


def ipv6_loopback_available() -> bool:
    """Return True if IPv6 loopback (::1) is bindable on this host."""
    try:
        with socket.socket(socket.AF_INET6, socket.SOCK_STREAM) as s:
            s.bind(("::1", 0))
        return True
    except OSError:
        return False


SANITIZER_MARKERS = (
    "AddressSanitizer",
    "LeakSanitizer",
    "ThreadSanitizer",
    "UndefinedBehaviorSanitizer",
    "runtime error:",
)


class HarnessProcess:
    """Managed subprocess wrapper around msocket_test_harness with JSON-line event capture."""

    def __init__(
        self,
        args: list[str],
        *,
        pass_fds: tuple[int, ...] = (),
        preexec_fn: Callable[[], None] | None = None,
    ) -> None:
        self.args = args
        self.events: list[dict[str, Any]] = []
        self.raw_stdout: list[str] = []
        self.raw_stderr: list[str] = []
        self._cond = threading.Condition()
        self._stdout_done = False

        self.proc = subprocess.Popen(
            args,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            pass_fds=pass_fds,
            preexec_fn=preexec_fn,
        )
        self._stdout_thread = threading.Thread(target=self._read_stdout, daemon=True)
        self._stderr_thread = threading.Thread(target=self._read_stderr, daemon=True)
        self._stdout_thread.start()
        self._stderr_thread.start()

    @property
    def pid(self) -> int:
        return self.proc.pid

    def _read_stdout(self) -> None:
        assert self.proc.stdout is not None
        for line in self.proc.stdout:
            stripped = line.strip()
            if not stripped:
                continue
            with self._cond:
                self.raw_stdout.append(stripped)
                try:
                    evt = json.loads(stripped)
                    if isinstance(evt, dict):
                        self.events.append(evt)
                except json.JSONDecodeError:
                    pass
                self._cond.notify_all()
        with self._cond:
            self._stdout_done = True
            self._cond.notify_all()

    def _read_stderr(self) -> None:
        assert self.proc.stderr is not None
        for line in self.proc.stderr:
            with self._cond:
                self.raw_stderr.append(line.rstrip("\n"))

    def wait_for_event(
        self,
        event_name: str,
        *,
        timeout: float = 5.0,
        predicate: Callable[[dict[str, Any]], bool] | None = None,
        count: int = 1,
    ) -> list[dict[str, Any]]:
        """Wait until at least `count` matching events have been emitted."""
        deadline = time.monotonic() + timeout
        with self._cond:
            while True:
                matches = [
                    e
                    for e in self.events
                    if e.get("event") == event_name and (predicate is None or predicate(e))
                ]
                if len(matches) >= count:
                    return matches
                if self._stdout_done and self.proc.poll() is not None:
                    break
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    break
                self._cond.wait(timeout=remaining)

        raise TimeoutError(
            f"Timed out waiting for {count}x event '{event_name}'.\n"
            f"Events: {self.events}\n"
            f"Stderr: {self.stderr_text()}\n"
            f"Returncode: {self.proc.poll()}"
        )

    def wait(self, timeout: float = 10.0) -> int:
        rc = self.proc.wait(timeout=timeout)
        self._stdout_thread.join(timeout=2.0)
        self._stderr_thread.join(timeout=2.0)
        self.assert_no_sanitizer_errors()
        return rc

    def stop(self, timeout: float = 5.0, expect_zero: bool = True) -> int:
        if self.proc.poll() is None:
            if os.name == "nt":
                self.proc.terminate()
            else:
                self.proc.send_signal(signal.SIGTERM)
            try:
                rc = self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                rc = self.proc.wait(timeout=5.0)
                self._stdout_thread.join(timeout=2.0)
                self._stderr_thread.join(timeout=2.0)
                raise AssertionError(
                    f"Harness did not exit within {timeout}s on SIGTERM.\nStderr: {self.stderr_text()}"
                )
        else:
            rc = self.proc.returncode

        self._stdout_thread.join(timeout=2.0)
        self._stderr_thread.join(timeout=2.0)
        self.assert_no_sanitizer_errors()
        if expect_zero and rc != 0:
            raise AssertionError(
                f"Harness exited with code {rc}.\nEvents: {self.events}\nStderr: {self.stderr_text()}"
            )
        return rc

    def assert_no_sanitizer_errors(self) -> None:
        stderr = self.stderr_text()
        for marker in SANITIZER_MARKERS:
            if marker in stderr:
                raise AssertionError(f"Sanitizer diagnostic ({marker}) detected in harness stderr:\n{stderr}")

    def stderr_text(self) -> str:
        with self._cond:
            return "\n".join(self.raw_stderr)


@dataclass(frozen=True)
class TlsCertBundle:
    ca_cert: Path
    server_cert: Path
    server_key: Path
    client_cert: Path
    client_key: Path
    rogue_ca_cert: Path
    rogue_client_cert: Path
    rogue_client_key: Path


def _run_openssl(args: list[str], cwd: Path) -> None:
    subprocess.run(
        ["openssl", *args],
        cwd=cwd,
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


@pytest.fixture(scope="session")
def harness_bin() -> Path:
    return find_harness_binary()


@pytest.fixture(scope="session")
def cpp_harness_bin() -> Path:
    return find_binary("msocket_cpp_harness")


def _make_harness_factory(binary: Path):
    procs: list[HarnessProcess] = []

    def _start(
        *cli_args: str,
        pass_fds: tuple[int, ...] = (),
        preexec_fn: Callable[[], None] | None = None,
    ) -> HarnessProcess:
        proc = HarnessProcess(
            [str(binary), *cli_args],
            pass_fds=pass_fds,
            preexec_fn=preexec_fn,
        )
        procs.append(proc)
        return proc

    return _start, procs


def _teardown_procs(procs: list[HarnessProcess]) -> None:
    sanitizer_errors: list[AssertionError] = []
    for proc in reversed(procs):
        if proc.proc.poll() is None:
            try:
                proc.stop(timeout=5.0, expect_zero=False)
            except AssertionError as exc:
                sanitizer_errors.append(exc)
        else:
            try:
                proc.assert_no_sanitizer_errors()
            except AssertionError as exc:
                sanitizer_errors.append(exc)

    if sanitizer_errors:
        raise sanitizer_errors[0]


@pytest.fixture
def start_harness(harness_bin: Path):
    """Factory fixture that spawns C HarnessProcess instances and guarantees teardown."""
    _start, procs = _make_harness_factory(harness_bin)
    yield _start
    _teardown_procs(procs)


@pytest.fixture
def start_cpp_harness(cpp_harness_bin: Path):
    """Factory fixture that spawns C++ HarnessProcess instances and guarantees teardown."""
    _start, procs = _make_harness_factory(cpp_harness_bin)
    yield _start
    _teardown_procs(procs)


@pytest.fixture(scope="session")
def tls_certs(tmp_path_factory: pytest.TempPathFactory, harness_bin: Path) -> TlsCertBundle:
    """Generate ephemeral CA, server, client, and rogue certificates via openssl."""
    probe = subprocess.run([str(harness_bin), "--tls-support"], capture_output=True, text=True, timeout=5)
    support = probe.stdout.strip()
    if probe.returncode != 0 or support not in ("enabled", "disabled"):
        pytest.fail(
            f"Could not query TLS support from {harness_bin} (exit {probe.returncode}).\n"
            f"stdout: {probe.stdout}\nstderr: {probe.stderr}"
        )
    if support == "disabled":
        pytest.skip("msocket test harness was built without TLS support")

    if shutil.which("openssl") is None:
        pytest.skip("openssl CLI not available")

    cert_dir = tmp_path_factory.mktemp("msocket_tls_certs")

    # 1. Trusted CA
    ca_key = cert_dir / "ca.key"
    ca_cert = cert_dir / "ca.crt"
    _run_openssl(
        [
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-keyout",
            str(ca_key),
            "-out",
            str(ca_cert),
            "-days",
            "1",
            "-subj",
            "/CN=msocket-test-ca",
        ],
        cert_dir,
    )

    # 2. Server cert with SAN for 127.0.0.1 and localhost
    server_ext = cert_dir / "server.ext"
    server_ext.write_text(
        "basicConstraints=CA:FALSE\n"
        "keyUsage=digitalSignature,keyEncipherment\n"
        "extendedKeyUsage=serverAuth\n"
        "subjectAltName=IP:127.0.0.1,DNS:localhost\n",
        encoding="utf-8",
    )
    server_key = cert_dir / "server.key"
    server_csr = cert_dir / "server.csr"
    server_cert = cert_dir / "server.crt"
    _run_openssl(
        [
            "req",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-keyout",
            str(server_key),
            "-out",
            str(server_csr),
            "-subj",
            "/CN=127.0.0.1",
        ],
        cert_dir,
    )
    _run_openssl(
        [
            "x509",
            "-req",
            "-in",
            str(server_csr),
            "-CA",
            str(ca_cert),
            "-CAkey",
            str(ca_key),
            "-CAcreateserial",
            "-out",
            str(server_cert),
            "-days",
            "1",
            "-extfile",
            str(server_ext),
        ],
        cert_dir,
    )

    # 3. Trusted client cert (for mTLS)
    client_ext = cert_dir / "client.ext"
    client_ext.write_text(
        "basicConstraints=CA:FALSE\n"
        "keyUsage=digitalSignature,keyEncipherment\n"
        "extendedKeyUsage=clientAuth\n",
        encoding="utf-8",
    )
    client_key = cert_dir / "client.key"
    client_csr = cert_dir / "client.csr"
    client_cert = cert_dir / "client.crt"
    _run_openssl(
        [
            "req",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-keyout",
            str(client_key),
            "-out",
            str(client_csr),
            "-subj",
            "/CN=msocket-test-client",
        ],
        cert_dir,
    )
    _run_openssl(
        [
            "x509",
            "-req",
            "-in",
            str(client_csr),
            "-CA",
            str(ca_cert),
            "-CAkey",
            str(ca_key),
            "-CAcreateserial",
            "-out",
            str(client_cert),
            "-days",
            "1",
            "-extfile",
            str(client_ext),
        ],
        cert_dir,
    )

    # 4. Rogue CA + Rogue client cert (untrusted by server)
    rogue_ca_key = cert_dir / "rogue_ca.key"
    rogue_ca_cert = cert_dir / "rogue_ca.crt"
    _run_openssl(
        [
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-keyout",
            str(rogue_ca_key),
            "-out",
            str(rogue_ca_cert),
            "-days",
            "1",
            "-subj",
            "/CN=msocket-rogue-ca",
        ],
        cert_dir,
    )
    rogue_client_key = cert_dir / "rogue_client.key"
    rogue_client_csr = cert_dir / "rogue_client.csr"
    rogue_client_cert = cert_dir / "rogue_client.crt"
    _run_openssl(
        [
            "req",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-keyout",
            str(rogue_client_key),
            "-out",
            str(rogue_client_csr),
            "-subj",
            "/CN=msocket-rogue-client",
        ],
        cert_dir,
    )
    _run_openssl(
        [
            "x509",
            "-req",
            "-in",
            str(rogue_client_csr),
            "-CA",
            str(rogue_ca_cert),
            "-CAkey",
            str(rogue_ca_key),
            "-CAcreateserial",
            "-out",
            str(rogue_client_cert),
            "-days",
            "1",
            "-extfile",
            str(client_ext),
        ],
        cert_dir,
    )

    return TlsCertBundle(
        ca_cert=ca_cert,
        server_cert=server_cert,
        server_key=server_key,
        client_cert=client_cert,
        client_key=client_key,
        rogue_ca_cert=rogue_ca_cert,
        rogue_client_cert=rogue_client_cert,
        rogue_client_key=rogue_client_key,
    )
