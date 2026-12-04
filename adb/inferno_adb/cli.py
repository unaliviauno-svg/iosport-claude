import argparse
import sys

from .service import AdbError, AdbService


def _pick(svc: AdbService, serial: str | None) -> str:
    if serial:
        return serial
    ready = [d for d in svc.list_devices() if d.ready]
    if len(ready) != 1:
        raise AdbError(f"expected exactly one ready device, found {len(ready)}; use --serial")
    return ready[0].serial


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="inferno-adb")
    ap.add_argument("--serial")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("devices")
    sub.add_parser("probe")
    run = sub.add_parser("run", help="push a native binary and run it")
    run.add_argument("binary")
    run.add_argument("args", nargs="*")
    ns = ap.parse_args(argv)

    svc = AdbService()
    try:
        if ns.cmd == "devices":
            for d in svc.list_devices():
                print(f"{d.serial}\t{d.state}\t{d.kind}")
            return 0
        serial = _pick(svc, ns.serial)
        if ns.cmd == "probe":
            print(svc.probe(serial))
            return 0
        info = svc.probe(serial)
        if not info.supports_arm64:
            print(f"warning: {serial} lacks arm64-v8a (abis={info.abis})", file=sys.stderr)
        remote = svc.install_runtime(serial, ns.binary)
        res = svc.run(serial, remote, ns.args)
        sys.stdout.write(res.stdout)
        sys.stderr.write(res.stderr)
        return res.exit_code
    except AdbError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
