"""Host-side ADB management service.

All device interaction goes through AdbService so tests can inject a fake runner.
Always targets a specific serial (adb -s), never the implicit single device.
"""
from __future__ import annotations

import os
import subprocess
from collections.abc import Callable, Iterator, Sequence

from .models import Device, DeviceInfo, RunResult

REMOTE_DIR = "/data/local/tmp/inferno"

# runner(argv, timeout) -> CompletedProcess[str]
Runner = Callable[[Sequence[str], float], "subprocess.CompletedProcess[str]"]


class AdbError(RuntimeError):
    pass


def _default_runner(argv: Sequence[str], timeout: float) -> "subprocess.CompletedProcess[str]":
    return subprocess.run(list(argv), capture_output=True, text=True, timeout=timeout)


class AdbService:
    def __init__(self, runner: Runner | None = None, adb_path: str | None = None):
        self._run = runner or _default_runner
        self._adb = adb_path or os.environ.get("ADB", "adb")

    # ---- low level -------------------------------------------------------
    def _exec(self, args: Sequence[str], serial: str | None = None,
              timeout: float = 30, check: bool = True):
        argv = [self._adb] + (["-s", serial] if serial else []) + list(args)
        try:
            proc = self._run(argv, timeout)
        except FileNotFoundError as e:
            raise AdbError(f"adb not found ({self._adb}). Install platform-tools or set $ADB.") from e
        except subprocess.TimeoutExpired as e:
            raise AdbError(f"timeout after {timeout}s: {' '.join(argv)}") from e
        if check and proc.returncode != 0:
            raise AdbError(f"{' '.join(argv)} failed ({proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}")
        return proc

    # ---- discovery -------------------------------------------------------
    def list_devices(self) -> list[Device]:
        out = self._exec(["devices", "-l"]).stdout
        devices: list[Device] = []
        for line in out.splitlines():
            parts = line.split()
            # skip blanks, the header, and "* daemon ... *" startup noise
            if len(parts) < 2 or line.startswith(("*", "List of devices")):
                continue
            serial, state = parts[0], parts[1]
            details = dict(p.split(":", 1) for p in parts[2:] if ":" in p)
            kind = "emulator" if serial.startswith("emulator-") else "physical"
            devices.append(Device(serial, state, kind, details))
        return devices

    def probe(self, serial: str) -> DeviceInfo:
        script = (
            "echo sdk=$(getprop ro.build.version.sdk); "
            "echo abis=$(getprop ro.product.cpu.abilist); "
            "echo arch=$(uname -m); "
            "echo qemu=$(getprop ro.kernel.qemu); "
            "echo pagesize=$(getconf PAGESIZE 2>/dev/null)"
        )
        out = self._exec(["shell", script], serial).stdout
        kv = dict(l.strip().split("=", 1) for l in out.splitlines() if "=" in l)
        to_int = lambda s: int(s) if s and s.isdigit() else None
        return DeviceInfo(
            serial=serial,
            api_level=to_int(kv.get("sdk", "")),
            abis=[a for a in kv.get("abis", "").split(",") if a],
            kernel_arch=kv.get("arch", ""),
            page_size=to_int(kv.get("pagesize", "")),
            is_emulator=serial.startswith("emulator-") or kv.get("qemu") == "1",
        )

    # ---- deployment and execution ---------------------------------------
    def install_runtime(self, serial: str, local_binary: str, name: str | None = None) -> str:
        """Push a native executable to the device and mark it executable. Returns remote path."""
        name = name or os.path.basename(local_binary)
        remote = f"{REMOTE_DIR}/{name}"
        self._exec(["shell", f"mkdir -p {REMOTE_DIR}"], serial)
        self._exec(["push", local_binary, remote], serial, timeout=120)
        self._exec(["shell", f"chmod 755 {remote}"], serial)
        return remote

    def run(self, serial: str, remote_path: str, args: Sequence[str] = (),
            timeout: float = 60) -> RunResult:
        cmd = " ".join([remote_path, *args])
        proc = self._exec(["shell", cmd], serial, timeout=timeout, check=False)
        return RunResult(proc.returncode, proc.stdout, proc.stderr)

    def stream_logs(self, serial: str, tags: Sequence[str] = ()) -> Iterator[str]:
        """Yield logcat lines until the caller stops iterating. Uses a live process."""
        filt = [f"{t}:V" for t in tags] + (["*:S"] if tags else [])
        argv = [self._adb, "-s", serial, "logcat", "-v", "threadtime", *filt]
        with subprocess.Popen(argv, stdout=subprocess.PIPE, text=True) as p:
            try:
                assert p.stdout is not None
                yield from p.stdout
            finally:
                p.terminate()
