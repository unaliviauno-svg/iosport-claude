"""End-to-end: load and execute fixtures through inferno-run and check output and exit code.

Runs on every execution target it can find:
  * qemu   : build/qemu-aarch64/inferno-run (or $INFERNO_QEMU_RUN) under qemu-aarch64
  * native : $INFERNO_RUN on an aarch64 Linux host
  * adb    : a ready Android device/emulator + build/android-arm64-v8a/runtime/inferno-run
Skips if none is available.
"""
import os
import platform
import shutil
import subprocess
import sys

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "adb"))
from inferno_adb import AdbError, AdbService  # noqa: E402

FIXTURES = {
    "hello_c": (42, "hello from fixture\n"),
    "hello_sys": (7, "first\nsecond\nthird\n"),
    "hello_sys_chained": (7, "first\nsecond\nthird\n"),
}
FIXDIR = os.path.join(ROOT, "build", "fixtures")


def _qemu_runner():
    exe = os.environ.get("INFERNO_QEMU_RUN") or os.path.join(ROOT, "build", "qemu-aarch64", "inferno-run")
    if shutil.which("qemu-aarch64") and os.path.exists(exe) and os.access(exe, os.X_OK):
        def run(fixture):
            p = subprocess.run(["qemu-aarch64", exe, fixture], capture_output=True, text=True, timeout=60)
            return p.returncode, p.stdout
        return run


def _native_runner():
    exe = os.environ.get("INFERNO_RUN")
    if exe and platform.system() == "Linux" and platform.machine() in ("aarch64", "arm64"):
        def run(fixture):
            p = subprocess.run([exe, fixture], capture_output=True, text=True, timeout=60)
            return p.returncode, p.stdout
        return run


def _adb_runner():
    exe = os.path.join(ROOT, "build", "android-arm64-v8a", "runtime", "inferno-run")
    if not os.path.exists(exe):
        return None
    try:
        svc = AdbService()
        ready = [d for d in svc.list_devices() if d.ready]
        if len(ready) != 1 or not svc.probe(ready[0].serial).supports_arm64:
            return None
    except (AdbError, FileNotFoundError):
        return None
    serial = ready[0].serial

    def run(fixture):
        remote_run = svc.install_runtime(serial, exe)
        remote_fix = svc.install_runtime(serial, fixture)
        res = svc.run(serial, remote_run, [remote_fix])
        return res.exit_code, res.stdout.replace("\r\n", "\n")
    return run


RUNNERS = {n: r for n, r in (("qemu", _qemu_runner()), ("native", _native_runner()), ("adb", _adb_runner())) if r}

pytestmark = pytest.mark.skipif(not RUNNERS or not os.path.isdir(FIXDIR),
                                reason="no arm64 execution target (qemu/native/adb) or fixtures not built")


@pytest.mark.parametrize("runner", sorted(RUNNERS))
@pytest.mark.parametrize("name", sorted(FIXTURES))
def test_fixture_runs(runner, name):
    code, out = RUNNERS[runner](os.path.join(FIXDIR, name))
    want_code, want_out = FIXTURES[name]
    assert out == want_out
    assert code == want_code
