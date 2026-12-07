#!/usr/bin/env python3
"""Lab 2 adaptation of the course UART driver.

Script commands: SEND [text], SENDRAW text, WAIT milliseconds,
REPEAT count text, and EXPECT regex. Each EXPECT starts after the last match.
"""

import argparse
import os
from pathlib import Path
import re
import selectors
import subprocess
import time


class SerialSession:
    def __init__(self, process, log):
        self.process = process
        self.log = log
        self.received = bytearray()
        self.cursor = 0
        self.selector = selectors.DefaultSelector()
        self.selector.register(process.stdout, selectors.EVENT_READ)

    def drain(self, timeout):
        if not self.selector.select(timeout):
            return
        data = os.read(self.process.stdout.fileno(), 4096)
        if not data:
            raise RuntimeError("QEMU closed its output")
        self.received.extend(data)
        self.log.write(data)
        self.log.flush()

    def expect(self, pattern):
        regex = re.compile(pattern.encode(), re.M)
        deadline = time.monotonic() + 8
        while True:
            match = regex.search(self.received, self.cursor)
            if match:
                self.cursor = match.end()
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise RuntimeError(f"timed out waiting for {pattern!r}")
            self.drain(remaining)

    def send(self, data):
        self.process.stdin.write(data)
        self.process.stdin.flush()

    def wait(self, seconds):
        deadline = time.monotonic() + seconds
        while (remaining := deadline - time.monotonic()) > 0:
            self.drain(remaining)


def run_script(session, script):
    session.expect(r"sh>\x20")
    for number, line in enumerate(script.read_text().splitlines(), 1):
        words = line.strip().split(maxsplit=1)
        if not words or words[0].startswith("#"):
            continue
        op = words[0].upper()
        arg = words[1] if len(words) > 1 else ""
        if op == "SEND":
            session.send(arg.encode() + b"\n")
        elif op == "SENDRAW":
            session.send(arg.encode())
        elif op == "WAIT":
            session.wait(int(arg) / 1000)
        elif op == "REPEAT":
            count, payload = arg.split(maxsplit=1)
            for _ in range(int(count)):
                session.send(payload.encode() + b"\n")
                session.wait(0.02)
        elif op == "EXPECT":
            session.expect(arg)
            print(f"PASS {script.name}:{number} {arg}")
        else:
            raise ValueError(f"{script}:{number}: unknown UART command {op!r}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tree", type=Path, required=True)
    parser.add_argument("--script", type=Path, required=True)
    parser.add_argument("--log", type=Path, default=Path("inject_uart.log"))
    parser.add_argument("--kernel", default="kernel/kernel")
    parser.add_argument("--qemu", default="qemu-system-riscv64")
    parser.add_argument("--trace", type=Path)
    args = parser.parse_args()

    command = [args.qemu, "-machine", "virt", "-bios", "none", "-kernel",
               args.kernel, "-m", "128M", "-smp", "1", "-nographic"]
    if args.trace:
        command.extend(["-d", "int", "-D", str(args.trace.resolve())])
    with args.log.open("wb") as log, subprocess.Popen(
        command, cwd=args.tree, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, bufsize=0,
    ) as process:
        session = SerialSession(process, log)
        try:
            run_script(session, args.script)
        finally:
            session.selector.close()
            try:
                if process.poll() is None:
                    session.send(b"\x01x")
                process.wait(timeout=2)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                process.kill()
                process.wait()


if __name__ == "__main__":
    main()
