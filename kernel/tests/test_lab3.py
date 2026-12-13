#!/usr/bin/env python3
"""Verify Lab 3 physical allocator, SV39 page tables, dump ABI, badaccess, and memcap."""

import argparse
import os
from pathlib import Path
import re
import selectors
import subprocess
import sys
import time

from test_lab1 import require


ROOT = Path(__file__).resolve().parents[1]
RESULTS = ROOT / "build/lab3-results"


class Session:
    def __init__(self, process, log):
        self.process = process
        self.log = log
        self.buf = bytearray()
        self.cursor = 0
        self.sel = selectors.DefaultSelector()
        self.sel.register(process.stdout, selectors.EVENT_READ)

    def drain(self, timeout):
        if not self.sel.select(timeout):
            return
        data = os.read(self.process.stdout.fileno(), 4096)
        if not data:
            raise RuntimeError("QEMU closed its output")
        self.buf.extend(data)
        self.log.write(data)
        self.log.flush()

    def expect(self, pattern, timeout=15):
        regex = re.compile(pattern.encode(), re.M | re.S)
        deadline = time.monotonic() + timeout
        while True:
            m = regex.search(self.buf, self.cursor)
            if m:
                self.cursor = m.end()
                return m
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                tail = self.buf[max(0, self.cursor - 200):].decode("utf-8", "replace")
                raise RuntimeError(f"Timed out waiting for {pattern!r}; tail:\n{tail}")
            self.drain(min(remaining, 0.25))

    def send_line(self, text):
        self.process.stdin.write(text.encode() + b"\n")
        self.process.stdin.flush()

    def close(self):
        self.sel.close()
        try:
            if self.process.poll() is None:
                self.process.stdin.write(b"\x01x")
                self.process.stdin.flush()
            self.process.wait(timeout=2)
        except (BrokenPipeError, subprocess.TimeoutExpired):
            self.process.kill()
            self.process.wait()


def start_qemu(qemu, kernel, log_path):
    cmd = [
        qemu, "-machine", "virt", "-bios", "none",
        "-kernel", str(kernel), "-m", "128M", "-smp", "1", "-nographic",
    ]
    log = log_path.open("wb")
    proc = subprocess.Popen(
        cmd, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, bufsize=0,
    )
    return Session(proc, log), log


def validate_dump_block(dump_text: str):
    lines = [line.strip() for line in dump_text.splitlines() if line.strip()]
    require(lines and lines[0] == "DUMP-PAGETABLE begin", "Missing DUMP-PAGETABLE begin")
    require(lines[-1] == "DUMP-PAGETABLE end", "Missing DUMP-PAGETABLE end")

    line_re = re.compile(r"^(L2|L1|LEAF) va=(0x[0-9a-f]+) pa=(0x[0-9a-f]+) perm=([r-][w-][x-][u-])$")
    leaf_entries = []
    prev_leaf_va = -1
    for line in lines[1:-1]:
        m = line_re.match(line)
        require(m is not None, f"Malformed dump line: {line!r}")
        kind, va_s, pa_s, perm = m.groups()
        va = int(va_s, 16)
        pa = int(pa_s, 16)
        require(va % 4096 == 0 and pa % 4096 == 0, f"Unaligned dump entry: {line}")
        if kind in ("L2", "L1"):
            require(perm == "----", f"Non-leaf PTE must have perm=----: {line}")
        else:
            require(va > prev_leaf_va, f"Leaf VA not strictly ascending: {line}")
            prev_leaf_va = va
            leaf_entries.append((va, pa, perm))

    leaf_map = {va: perm for va, _, perm in leaf_entries}
    require(leaf_map.get(0x0) == "r-xu", f"Expected sh text at 0x0 as r-xu, got {leaf_map}")
    require(leaf_map.get(0x1000) == "rw-u", f"Expected sh data/bss at 0x1000 as rw-u, got {leaf_map}")
    require(0x2000 not in leaf_map and 0x3000 not in leaf_map,
            f"Expected 2 unmapped guard pages at 0x2000/0x3000, got {leaf_map}")
    require(leaf_map.get(0x4000) == "rw-u", f"Expected sh stack at 0x4000 as rw-u, got {leaf_map}")
    require(leaf_map.get(0x3fffffe000) == "rw--", f"Expected TRAPFRAME as rw--, got {leaf_map}")
    require(leaf_map.get(0x3ffffff000) == "r-x-", f"Expected TRAMPOLINE as r-x-, got {leaf_map}")
    return "\n".join(lines) + "\n"


def run_dump_only(qemu):
    RESULTS.mkdir(parents=True, exist_ok=True)
    sess, log = start_qemu(qemu, ROOT / "kernel/kernel", RESULTS / "dump.serial")
    try:
        m = sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        dump_text = validate_dump_block(m.group(0).decode("utf-8", "replace"))
        sess.expect(r"sh> ", timeout=10)
    finally:
        sess.close()
        log.close()
    dump_file = ROOT / "build/pagetable.dump"
    dump_file.write_text(dump_text, encoding="utf-8")
    print(dump_text, end="")
    print(f"PASS dump: saved verified output to {dump_file.relative_to(ROOT)}")


def run_selftest(qemu):
    sess, log = start_qemu(qemu, ROOT / "build/lab3-selftest/kernel", RESULTS / "selftest.serial")
    try:
        sess.expect(r"LAB3_KERNEL_SELFTEST_PASS", timeout=15)
        sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        sess.expect(r"sh> ", timeout=10)
    finally:
        sess.close()
        log.close()
    print("PASS kernel-selftest: kalloc midpoint/OOM and mappages rollback verified")


def run_user_suite(qemu):
    sess, log = start_qemu(qemu, ROOT / "kernel/kernel", RESULTS / "user-suite.serial")
    try:
        m = sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        dump_text = validate_dump_block(m.group(0).decode("utf-8", "replace"))
        (ROOT / "build/pagetable.dump").write_text(dump_text, encoding="utf-8")
        print("PASS boot-dump: ABI format and sh permissions verified")
        sess.expect(r"sh> ", timeout=10)

        sess.send_line("lab3test")
        sess.expect(r"SELFTEST-1 PASS:[^\n]*\n", timeout=10)
        sess.expect(r"CROSSPAGE_0123456789_ABCDEFGHIJK\n", timeout=10)
        sess.expect(r"SELFTEST-2 PASS:[^\n]*\n", timeout=10)
        sess.expect(r"sh> ", timeout=10)
        print("PASS lab3test: guard page kill and cross-page copyin/copyout verified")

        sess.send_line("badaccess")
        sess.expect(r"TEST-3a PASS:[^\n]*\n", timeout=10)
        sess.expect(r"TEST-3b PASS:[^\n]*\n", timeout=10)
        sess.expect(r"sh> ", timeout=10)
        print("PASS badaccess: TEST-3a and TEST-3b passed, kernel alive")

        t0 = time.monotonic()
        sess.send_line("memcap")
        sess.expect(r"TEST-4 PASS:[^\n]*\n", timeout=90)
        sess.expect(r"sh> ", timeout=10)
        elapsed = time.monotonic() - t0
        print(f"PASS memcap: TEST-4 passed and reclaimed pages in {elapsed:.2f}s")

        sess.send_line("dumppagetable")
        m2 = sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        validate_dump_block(m2.group(0).decode("utf-8", "replace"))
        sess.expect(r"sh> ", timeout=10)

        sess.send_line("hi")
        sess.expect(r"hi: user program running, pid=[0-9]+\n", timeout=10)
        sess.expect(r"sh> ", timeout=10)
        print("PASS replay-dump & hi: sh survived OOM and replayed dumppagetable")
    finally:
        sess.close()
        log.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-riscv64")
    parser.add_argument("--dump-only", action="store_true")
    args = parser.parse_args()

    RESULTS.mkdir(parents=True, exist_ok=True)
    if args.dump_only:
        run_dump_only(args.qemu)
        return

    run_selftest(args.qemu)
    run_user_suite(args.qemu)
    print("PASS lab3: all checks passed; artifacts in build/lab3-results/")


if __name__ == "__main__":
    main()
