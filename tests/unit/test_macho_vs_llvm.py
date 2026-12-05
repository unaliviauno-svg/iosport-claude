"""Golden test: our parser (via macho-dump) must agree with llvm-objdump on every fixture.

Skips cleanly if llvm-objdump, macho-dump, or the fixtures are missing.
Override tool locations with $LLVM_OBJDUMP and $MACHO_DUMP.
"""
import glob
import os
import re
import shutil
import subprocess

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


def _find(name, env, extra_globs=()):
    if os.environ.get(env):
        return os.environ[env]
    p = shutil.which(name)
    if p:
        return p
    for g in extra_globs:
        hits = sorted(glob.glob(g))
        if hits:
            return hits[-1]
    return None


OBJDUMP = _find("llvm-objdump", "LLVM_OBJDUMP",
                ["/usr/lib/llvm-*/bin/llvm-objdump", "/opt/homebrew/opt/llvm/bin/llvm-objdump"])
DUMP = _find("macho-dump", "MACHO_DUMP",
             [os.path.join(ROOT, "build", "*", "tools", "macho-dump"),
              os.path.join(ROOT, "build", "tools", "macho-dump"), "/tmp/b/tools/macho-dump"])
FIXTURES = sorted(p for p in glob.glob(os.path.join(ROOT, "build", "fixtures", "*"))
                  if "." not in os.path.basename(p))

pytestmark = pytest.mark.skipif(not (OBJDUMP and DUMP and FIXTURES),
                                reason="needs llvm-objdump, macho-dump, and built fixtures")


def run(argv):
    return subprocess.run(argv, capture_output=True, text=True, check=True).stdout


def ours(path):
    out = run([DUMP, path])
    cmds = re.findall(r"^cmd\[\d+\] (\S+)", out, re.M)
    segs = [(m[0], int(m[1], 16), int(m[2], 16), int(m[3]), int(m[4]))
            for m in re.findall(r"^segment (\S+) vmaddr=(0x[0-9a-f]+) vmsize=(0x[0-9a-f]+) "
                                r"fileoff=(\d+) filesize=(\d+)", out, re.M)]
    dylibs = re.findall(r"^dylib LC_LOAD_DYLIB (\S+)", out, re.M)
    entry = re.search(r"^entry entryoff=(\d+)", out, re.M)
    return cmds, segs, dylibs, int(entry.group(1)) if entry else None


def theirs(path):
    out = run([OBJDUMP, "--macho", "--private-headers", path])
    cmds = re.findall(r"^\s+cmd (LC_\w+)", out, re.M)
    segs = []
    for blk in re.split(r"^Load command \d+", out, flags=re.M)[1:]:
        if "cmd LC_SEGMENT_64" not in blk:
            continue
        g = lambda key: re.search(rf"^\s+{key} (\S+)", blk, re.M).group(1)
        segs.append((g("segname"), int(g("vmaddr"), 16), int(g("vmsize"), 16),
                     int(g("fileoff")), int(g("filesize"))))
    dylibs = []
    for blk in re.split(r"^Load command \d+", out, flags=re.M)[1:]:
        if "cmd LC_LOAD_DYLIB" in blk:
            dylibs.append(re.search(r"^\s+name (\S+)", blk, re.M).group(1))
    entry = re.search(r"^\s+entryoff (\d+)", out, re.M)
    return cmds, segs, dylibs, int(entry.group(1)) if entry else None


@pytest.mark.parametrize("path", FIXTURES, ids=os.path.basename)
def test_matches_llvm(path):
    mine, ref = ours(path), theirs(path)
    assert mine[0] == ref[0], "load command order/names differ"
    assert mine[1] == ref[1], "segments differ"
    assert mine[2] == ref[2], "dylibs differ"
    assert mine[3] == ref[3], "entry point differs"
