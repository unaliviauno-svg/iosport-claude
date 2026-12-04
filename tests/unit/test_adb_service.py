import subprocess
import pytest
from inferno_adb import AdbError, AdbService


def cp(out="", rc=0, err=""):
    return subprocess.CompletedProcess([], rc, out, err)


def fake(responses):
    """responses: list of (substring, CompletedProcess); first match wins."""
    calls = []
    def runner(argv, timeout):
        calls.append(list(argv))
        joined = " ".join(argv)
        for sub, proc in responses:
            if sub in joined:
                return proc
        return cp()
    return runner, calls


DEVICES = """List of devices attached
emulator-5554          device product:sdk_gphone64_arm64 model:sdk_gphone64_arm64 device:emu64a transport_id:1
R5CT1234ABC            unauthorized transport_id:2
0123456789             offline
"""


def test_list_devices():
    runner, _ = fake([("devices -l", cp(DEVICES))])
    devs = AdbService(runner).list_devices()
    assert [d.serial for d in devs] == ["emulator-5554", "R5CT1234ABC", "0123456789"]
    assert devs[0].kind == "emulator" and devs[0].ready
    assert devs[1].kind == "physical" and not devs[1].ready
    assert devs[0].details["device"] == "emu64a"


def test_list_devices_ignores_daemon_noise():
    out = "* daemon not running; starting now *\n* daemon started successfully *\nList of devices attached\n\n"
    runner, _ = fake([("devices -l", cp(out))])
    assert AdbService(runner).list_devices() == []


def test_probe_parses_key_values():
    out = "sdk=34\nabis=arm64-v8a\narch=aarch64\nqemu=1\npagesize=4096\n"
    runner, calls = fake([("getprop", cp(out))])
    info = AdbService(runner).probe("emulator-5554")
    assert info.api_level == 34 and info.supports_arm64
    assert info.kernel_arch == "aarch64" and info.page_size == 4096 and info.is_emulator
    assert calls[0][:3] == ["adb", "-s", "emulator-5554"]


def test_probe_tolerates_missing_getconf():
    out = "sdk=33\nabis=x86_64,x86\narch=x86_64\nqemu=\npagesize=\n"
    runner, _ = fake([("getprop", cp(out))])
    info = AdbService(runner).probe("R5CT1234ABC")
    assert info.page_size is None and not info.supports_arm64 and not info.is_emulator


def test_install_runtime_sequence():
    runner, calls = fake([])
    remote = AdbService(runner).install_runtime("s1", "/tmp/build/inferno-hello")
    assert remote == "/data/local/tmp/inferno/inferno-hello"
    kinds = [c[3] for c in calls]       # adb -s s1 <cmd>
    assert kinds == ["shell", "push", "shell"]


def test_run_returns_exit_code_without_raising():
    runner, _ = fake([("inferno-hello", cp("hi\n", rc=3))])
    res = AdbService(runner).run("s1", "/data/local/tmp/inferno/inferno-hello")
    assert (res.exit_code, res.stdout) == (3, "hi\n")


def test_failures_raise_adb_error():
    runner, _ = fake([("push", cp(rc=1, err="no such file"))])
    with pytest.raises(AdbError, match="no such file"):
        AdbService(runner).install_runtime("s1", "/nope")


def test_missing_adb_binary_message():
    def runner(argv, timeout):
        raise FileNotFoundError
    with pytest.raises(AdbError, match="platform-tools"):
        AdbService(runner).list_devices()
