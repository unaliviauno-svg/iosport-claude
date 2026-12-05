"""Golden test: decoded rebases/binds must match llvm-objdump's tables (classic-opcode fixtures)."""
import glob
import os
import re
import subprocess

import pytest

from test_macho_vs_llvm import DUMP, OBJDUMP, ROOT, run

CLASSIC = [p for p in (os.path.join(ROOT, "build", "fixtures", n) for n in ("hello_c", "hello_sys"))
           if os.path.exists(p)]
CHAINED = os.path.join(ROOT, "build", "fixtures", "hello_sys_chained")

pytestmark = pytest.mark.skipif(not (OBJDUMP and DUMP and CLASSIC), reason="needs llvm-objdump, macho-dump, fixtures")


def ours(path):
    out = run([DUMP, path])
    rebases = {int(a, 16) for a in re.findall(r"^rebase (0x[0-9a-f]+)", out, re.M)}
    binds = {(int(a, 16), s) for a, s in re.findall(r"^bind (0x[0-9a-f]+) (\S+)", out, re.M)}
    return rebases, binds


def theirs(path):
    out = run([OBJDUMP, "--macho", "--rebase", "--bind", "--lazy-bind", path])
    rebases, binds, table = set(), set(), None
    for line in out.splitlines():
        if line.endswith("table:"):
            table = line.split()[0].lower()
            continue
        m = re.search(r"(0x[0-9a-fA-F]+)", line)
        if not m or table is None or line.startswith("segment"):
            continue
        addr = int(m.group(1), 16)
        if table == "rebase":
            rebases.add(addr)
        else:
            binds.add((addr, line.split()[-1]))
    return rebases, binds


@pytest.mark.parametrize("path", CLASSIC, ids=os.path.basename)
def test_classic_fixups_match_llvm(path):
    mine, ref = ours(path), theirs(path)
    assert mine[0] == ref[0], "rebases differ"
    assert mine[1] == ref[1], "binds differ"


@pytest.mark.skipif(not os.path.exists(CHAINED), reason="chained fixture missing")
def test_chained_fixups_sane():
    rebases, binds = ours(CHAINED)
    assert {s for _, s in binds} >= {"_puts"}
    assert len(rebases) >= 3
