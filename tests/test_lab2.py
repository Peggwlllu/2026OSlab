#!/usr/bin/env python3
"""Boot both console modes and verify the Lab 2 UART and interrupt paths."""

import argparse
from pathlib import Path
import re
import subprocess
import sys

from test_lab1 import parameter, require


ROOT = Path(__file__).resolve().parents[1]
RESULTS = ROOT / "build/lab2-results"


def run_case(qemu, name, kernel, script, trace=None):
    log = RESULTS / f"{name}.serial"
    command = [sys.executable, str(ROOT / "support/inject_uart.py"),
               "--tree", str(ROOT), "--kernel", kernel, "--qemu", qemu,
               "--script", str(ROOT / f"tests/lab2-{script}.uart"), "--log", str(log)]
    if trace:
        command.extend(["--trace", str(trace)])
    subprocess.run(command, check=True)
    output = log.read_bytes()
    banner = (ROOT / "expect_banner.txt").read_bytes()
    require(output.startswith(banner), f"Wrong Lab 1 banner: {log}")
    tail = output[len(banner):]
    require(
        tail.startswith(b"sh> ")
        or re.match(rb"\nDUMP-PAGETABLE begin\n.*?DUMP-PAGETABLE end\nsh> ", tail, re.S) is not None,
        f"Unexpected boot output before sh> prompt: {log}",
    )
    require(b"scause=" not in output, f"Kernel reported a trap: {log}")
    print(f"PASS {name}: exact Banner and UART expectations")
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-riscv64")
    args = parser.parse_args()
    RESULTS.mkdir(parents=True, exist_ok=True)
    stream_kernel = "kernel/kernel"
    line_kernel = "build/lab2-line/kernel"
    run_case(args.qemu, "shell-stream", stream_kernel, "shell")
    run_case(args.qemu, "shell-line", line_kernel, "shell")
    run_case(args.qemu, "stream", stream_kernel, "stream")
    output = run_case(args.qemu, "line", line_kernel, "line")
    size = parameter("LAB2_BUF_SIZE")
    require(output.count(b"~") == 2 * (size - 1),
            "Expected the accepted line once from UART and once from bufstorm")

    trace = RESULTS / "spin.interrupts"
    output = run_case(args.qemu, "spin", stream_kernel, "spin", trace)
    require(output.count(b"~") == size, "Expected exactly one ring capacity of accepted bytes")
    require(re.search(rb"spin [0-9]+\n", output.rsplit(b"~", 1)[-1]),
            "No complete spin output after the input burst")
    entries = trace.read_text()
    for name, cause in (("M timer", 7), ("S software", 1), ("S external", 9)):
        require(re.search(rf"async:1, cause:[0-9a-f]*{cause:x},", entries),
                f"Missing {name} interrupt: {trace}")
    print(f"PASS spin: {size} echoed bytes under overflow, CLINT and UART interrupts")


if __name__ == "__main__":
    main()
