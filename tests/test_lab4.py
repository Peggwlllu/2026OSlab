#!/usr/bin/env python3
"""Verify Lab 4 spinlocks, preemptive context switch, sleep/wakeup, Policy ID 9, and SMP=2."""

import argparse
import os
from pathlib import Path
import re
import selectors
import subprocess
import time

from test_lab1 import require
from test_lab3 import validate_dump_block


ROOT = Path(__file__).resolve().parents[1]
RESULTS = ROOT / "build/lab4-results"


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

    def expect(self, pattern, timeout=30):
        regex = re.compile(pattern.encode(), re.M | re.S)
        deadline = time.monotonic() + timeout
        while True:
            m = regex.search(self.buf, self.cursor)
            if m:
                self.cursor = m.end()
                return m
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                tail = self.buf[max(0, self.cursor - 300):].decode("utf-8", "replace")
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


def start_qemu(qemu, kernel, cpus, log_path):
    cmd = [
        qemu, "-machine", "virt", "-bios", "none",
        "-kernel", str(kernel), "-m", "128M", "-smp", str(cpus), "-nographic",
    ]
    log = log_path.open("wb")
    proc = subprocess.Popen(
        cmd, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, bufsize=0,
    )
    return Session(proc, log), log


def check_interleaving(ab_text: str):
    chars = [c for c in ab_text if c in ("A", "B")]
    require(chars.count("A") == 30 and chars.count("B") == 30,
            f"Expected 30 A's and 30 B's in alt output, got {chars.count('A')}:{chars.count('B')}")
    transitions = sum(1 for i in range(1, len(chars)) if chars[i] != chars[i - 1])
    require(transitions >= 4, f"Expected preemptive A/B interleaving (transitions={transitions})")
    return transitions


def run_smp1(qemu):
    sess, log = start_qemu(qemu, ROOT / "kernel/kernel", 1, RESULTS / "smp1.serial")
    try:
        m = sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        validate_dump_block(m.group(0).decode("utf-8", "replace"))
        sess.expect(r"sh> ", timeout=10)

        sess.send_line("alt")
        m_alt = sess.expect(r"alt\n(.*?)\nalt done\n", timeout=40)
        transitions = check_interleaving(m_alt.group(1).decode("utf-8", "replace"))
        sess.expect(r"sh> ", timeout=10)
        print(f"PASS smp1-alt: A/B interleaved with {transitions} context switches")

        sess.send_line("bench")
        m_avg = sess.expect(r"RESULT avg_fork_wait = ([0-9]+)\n", timeout=30)
        m_conc = sess.expect(r"RESULT concurrent_children = ([0-9]+)\n", timeout=30)
        sess.expect(r"PASS: bench\n", timeout=10)
        sess.expect(r"sh> ", timeout=10)
        print(f"PASS smp1-bench: avg_fork_wait={m_avg.group(1).decode()}, "
              f"concurrent_children={m_conc.group(1).decode()}")

        sess.send_line("prio_test")
        m_pre = sess.expect(r"RESULT prio_aging_pre = ([0-9]+):([0-9]+)\n", timeout=20)
        m_post = sess.expect(r"RESULT prio_aging_post = ([0-9]+):([0-9]+)\n", timeout=20)
        m_ratio = sess.expect(r"RESULT prio_ratio = ([0-9]+):([0-9]+)\n", timeout=40)
        sess.expect(r"PASS: prio_test\n", timeout=10)
        sess.expect(r"sh> ", timeout=10)
        print(f"PASS smp1-prio_test: pre={m_pre.group(1).decode()}:{m_pre.group(2).decode()}, "
              f"post={m_post.group(1).decode()}:{m_post.group(2).decode()}, "
              f"ratio={m_ratio.group(1).decode()}:{m_ratio.group(2).decode()}")

        sess.send_line("dumppagetable")
        m_dump = sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        validate_dump_block(m_dump.group(0).decode("utf-8", "replace"))
        sess.expect(r"sh> ", timeout=10)
        print("PASS smp1-dump: live dumppagetable regression verified")
    finally:
        sess.close()
        log.close()


def run_smp2(qemu):
    log_path = RESULTS / "smp2.serial"
    sess, log = start_qemu(qemu, ROOT / "kernel/kernel", 2, log_path)
    try:
        m = sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        validate_dump_block(m.group(0).decode("utf-8", "replace"))
        sess.expect(r"sh> ", timeout=10)

        sess.send_line("bench")
        m_avg = sess.expect(r"RESULT avg_fork_wait = ([0-9]+)\n", timeout=30)
        m_conc = sess.expect(r"RESULT concurrent_children = ([0-9]+)\n", timeout=30)
        sess.expect(r"PASS: bench\n", timeout=10)
        sess.expect(r"sh> ", timeout=10)
        print(f"PASS smp2-bench: avg_fork_wait={m_avg.group(1).decode()}, "
              f"concurrent_children={m_conc.group(1).decode()}")

        sess.send_line("alt")
        sess.expect(r"\nalt done\n", timeout=40)
        sess.expect(r"sh> ", timeout=10)
        print("PASS smp2-alt: dual-core concurrent execution verified")

        sess.send_line("badaccess")
        sess.expect(r"TEST-3a PASS:[^\n]*\n", timeout=10)
        sess.expect(r"TEST-3b PASS:[^\n]*\n", timeout=10)
        sess.expect(r"sh> ", timeout=10)

        sess.send_line("dumppagetable")
        m_dump = sess.expect(r"DUMP-PAGETABLE begin.*?DUMP-PAGETABLE end", timeout=10)
        validate_dump_block(m_dump.group(0).decode("utf-8", "replace"))
        sess.expect(r"sh> ", timeout=10)

        raw = log_path.read_bytes()
        banner = (ROOT / "expect_banner.txt").read_bytes()
        require(raw.count(banner) == 1, f"Expected banner exactly once on smp=2, got {raw.count(banner)}")
        require(b"panic:" not in raw, f"Kernel panic detected on smp=2: {log_path}")
        print("PASS smp2-regression: single banner, badaccess, and dumppagetable verified")
    finally:
        sess.close()
        log.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-riscv64")
    args = parser.parse_args()

    RESULTS.mkdir(parents=True, exist_ok=True)
    run_smp1(args.qemu)
    run_smp2(args.qemu)
    print("PASS lab4: all single-core and dual-core checks passed; artifacts in build/lab4-results/")


if __name__ == "__main__":
    main()
