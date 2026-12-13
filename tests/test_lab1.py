#!/usr/bin/env python3
"""Run the real RV64 kernel; compare serial bytes independently of printf."""

import argparse
import json
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import time


ROOT = Path(__file__).resolve().parents[1]
RESULTS = ROOT / "build/lab1-results"


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def parameter(name):
    text = (ROOT / "kernel/course_sid.h").read_text()
    return int(re.search(rf"^#define {name}\s+(\d+)", text, re.M)[1])


def expected_banner():
    sid = parameter("COURSE_SID")
    body = f"OSLAB1 sid={sid} mod97=0x{sid % 97:x}\n".encode("ascii")
    protocol = parameter("LAB1_BANNER_PROTOCOL")
    if protocol == 1:
        return b"".join(bytes([c]) + b"." for c in body)
    if protocol == 2:
        return body + f"[chk={sum(body)}]".encode("ascii")
    return body


def expected_printf():
    counted = b"count: -42/ok/0xab"
    return (
        b"zero: 0 0 0x0 0 0 0x0\n"
        b"int: -1 -2147483648 2147483647 4294967295 0xffffffff\n"
        b"long: -9223372036854775808 9223372036854775807 "
        b"18446744073709551615 0xffffffffffffffff\n"
        b"text: [] [hello] Z %\n"
        + counted + f" -> {len(counted)}\n".encode("ascii")
        + b"long-text: " + b"0123456789abcdef" * 2048
        + b"\nPRINTF_TEST_PASS\n"
    )


def check_elf(path):
    elf = path.read_bytes()
    require(elf[:6] == b"\x7fELF\x02\x01", "Expected a little-endian ELF64 kernel")
    require(struct.unpack_from("<Q", elf, 24)[0] == 0x80000000,
            "ELF entry must be at RAM start")
    output = subprocess.check_output(
        ["riscv64-unknown-elf-nm", "-n", str(path)], text=True
    )
    symbols = {}
    for line in output.splitlines():
        fields = line.split()
        require("U" not in fields, f"Undefined ELF symbol: {line}")
        if len(fields) == 3:
            symbols[fields[2]] = int(fields[0], 16)
    bottom, top = symbols["boot_stack"], symbols["boot_stack_top"]
    require(top - bottom == parameter("LAB1_STACK_KB") * 1024, "Wrong stack capacity")
    require(bottom % 16 == top % 16 == 0, "Stack is not ABI aligned")
    require(symbols["__bss_start"] <= bottom < top <= symbols["__bss_end"],
            "Stack must be inside the cleared BSS range")
    require(symbols["kernel_end"] >= symbols["__bss_end"], "BSS exceeds kernel_end")
    for name in ("machine_trap", "supervisor_trap"):
        require(symbols[name] % 4 == 0, f"Misaligned trap vector: {name}")
    (RESULTS / (path.parent.name + "-symbols.txt")).write_text(output)
    print(f"PASS ELF {path.relative_to(ROOT)}: entry, stack, BSS, vectors")


class QMP:
    """QMP over pipes avoids extra network listeners and monitor text in UART."""

    def __init__(self, process):
        self.process = process
        self.buffer = b""
        self.sequence = 0
        require("QMP" in self.read(), "Missing QMP greeting")
        self.command("qmp_capabilities")

    def read(self):
        deadline = time.monotonic() + 5
        while b"\n" not in self.buffer:
            remaining = deadline - time.monotonic()
            require(remaining > 0, "QMP response timed out")
            ready, _, _ = select.select([self.process.stdout], [], [], remaining)
            require(ready, "QMP response timed out")
            data = os.read(self.process.stdout.fileno(), 65536)
            require(data, "QEMU exited before a QMP response")
            self.buffer += data
        line, self.buffer = self.buffer.split(b"\n", 1)
        return json.loads(line)

    def command(self, command, arguments=None):
        self.sequence += 1
        request = {"execute": command, "id": self.sequence}
        if arguments is not None:
            request["arguments"] = arguments
        self.process.stdin.write(json.dumps(request).encode() + b"\n")
        self.process.stdin.flush()
        while True:
            reply = self.read()
            if reply.get("id") == self.sequence:
                require("error" not in reply, f"QMP error: {reply}")
                return reply.get("return")


def wait_for_output(process, path, expected):
    deadline = time.monotonic() + 20
    matching_since = None
    while time.monotonic() < deadline:
        actual = path.read_bytes() if path.exists() else b""
        require(process.poll() is None, "QEMU exited unexpectedly")
        require(expected.startswith(actual),
                f"Serial mismatch: expected {len(expected)} bytes, got {len(actual)}; "
                f"see {path}")
        if actual == expected:
            if matching_since is None:
                matching_since = time.monotonic()
            if time.monotonic() - matching_since >= 0.2:
                return
        time.sleep(0.01)
    raise AssertionError(f"Serial timeout: {path} contains fewer than {len(expected)} bytes")


def run_case(qemu, name, kernel, expected, harts=1, reset=False):
    serial = RESULTS / f"{name}.serial"
    exceptions = RESULTS / f"{name}.int.log"
    stderr = RESULTS / f"{name}.stderr"
    # Truncate previous test artifacts before QEMU opens them.
    serial.write_bytes(b"")
    exceptions.write_bytes(b"")
    command = [qemu, "-machine", "virt", "-bios", "none", "-kernel", str(kernel),
               "-nographic", "-monitor", "none", "-serial", f"file:{serial}",
               "-qmp", "stdio", "-S", "-smp", str(harts),
               "-d", "int", "-D", str(exceptions)]
    with stderr.open("wb") as errors:
        process = subprocess.Popen(command, stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=errors)
        try:
            qmp = QMP(process)
            qmp.command("cont")
            wait_for_output(process, serial, expected)
            qmp.command("stop")
            require(serial.read_bytes() == expected, "Unexpected trailing UART output")
            registers = qmp.command("human-monitor-command", {"command-line": "info registers"})
            (RESULTS / f"{name}.registers").write_text(registers)
            if reset:
                # Reset this same machine: validates reinitialization of RAM-backed state.
                qmp.command("system_reset")
                qmp.command("cont")
                wait_for_output(process, serial, expected * 2)
                qmp.command("stop")
                require(serial.read_bytes() == expected * 2, "Output changed after reset")
            qmp.command("quit")
            process.wait(timeout=5)
            require(process.returncode == 0, f"QEMU failed: see {stderr}")
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            process.stdin.close()
            process.stdout.close()
    require(exceptions.read_bytes() == b"", f"CPU exception detected: see {exceptions}")
    require(stderr.read_bytes() == b"", f"QEMU diagnostic output: see {stderr}")
    print(f"PASS {name}: {len(expected)} exact bytes, {harts} hart(s), "
          f"zero exceptions" + (", reset identical" if reset else ""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-riscv64")
    args = parser.parse_args()
    RESULTS.mkdir(parents=True, exist_ok=True)
    banner = expected_banner()
    require((ROOT / "expect_banner.txt").read_bytes() == banner,
            "expect_banner.txt disagrees with independently computed personal protocol")
    subprocess.run(["python3", "check_expect.py", str(parameter("COURSE_SID"))],
                   cwd=ROOT, check=True)
    normal = ROOT / "build/lab1-banner/kernel"
    printf_kernel = ROOT / "build/lab1-test/kernel"
    check_elf(normal)
    check_elf(printf_kernel)
    run_case(args.qemu, "banner-cold", normal, banner)
    run_case(args.qemu, "banner-reset", normal, banner, reset=True)
    run_case(args.qemu, "banner-smp4", normal, banner, harts=4, reset=True)
    run_case(args.qemu, "printf-boundaries", printf_kernel, expected_printf(), reset=True)
    print("PASS lab1: all checks passed; artifacts in build/lab1-results/")


if __name__ == "__main__":
    main()
