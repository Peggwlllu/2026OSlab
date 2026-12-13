#!/usr/bin/env python3
"""Generate kernel/userimg.S with ELF segment boundaries for SV39 loading."""

import argparse
from pathlib import Path
import re
import subprocess
import sys

PGSIZE = 4096


def pgroundup(val: int) -> int:
    return (val + PGSIZE - 1) & ~(PGSIZE - 1)


def inspect_elf(readelf: str, elf_path: Path):
    out = subprocess.check_output([readelf, "-W", "-h", "-S", str(elf_path)], text=True)

    entry_match = re.search(r"Entry point address:\s*0x([0-9a-fA-F]+)", out)
    if not entry_match:
        raise RuntimeError(f"{elf_path}: missing ELF entry point")
    entry_va = int(entry_match.group(1), 16)

    ro_end = 0
    rw_min = None
    rw_end = 0

    sec_re = re.compile(
        r"^\s*\[\s*\d+\]\s+\S+\s+\S+\s+([0-9a-fA-F]+)\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)\s+\S+\s+(\S*)"
    )
    for line in out.splitlines():
        m = sec_re.match(line)
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = int(m.group(2), 16)
        flags = m.group(3)
        if "A" not in flags or size == 0:
            continue
        end = addr + size
        if "W" in flags:
            if rw_min is None or addr < rw_min:
                rw_min = addr
            if end > rw_end:
                rw_end = end
        else:
            if end > ro_end:
                ro_end = end

    if ro_end == 0:
        raise RuntimeError(f"{elf_path}: no read-only allocatable sections found")

    text_limit = pgroundup(ro_end)
    if rw_min is not None and rw_min < text_limit:
        raise RuntimeError(
            f"{elf_path}: writable section at 0x{rw_min:x} overlaps text page limit 0x{text_limit:x}"
        )

    memsz = max(ro_end, rw_end)
    return entry_va, text_limit, memsz


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--readelf", default="riscv64-unknown-elf-readelf")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--bindir", required=True, type=Path)
    parser.add_argument("progs", nargs="+")
    args = parser.parse_args()

    lines = [
        ".section .rodata",
        " .balign 8",
        " .global _uprog_table",
        "_uprog_table:",
    ]

    for prog in args.progs:
        elf_path = args.bindir / f"{prog}.elf"
        bin_path = (args.bindir / f"{prog}.bin").as_posix()
        entry_va, text_limit, memsz = inspect_elf(args.readelf, elf_path)
        lines.extend([
            f" .quad _uprog_{prog}_start",
            f" .quad _uprog_{prog}_end",
            f" .quad 0x{text_limit:x}",
            f" .quad 0x{memsz:x}",
            f" .quad 0x{entry_va:x}",
            f' .asciz "{prog}"',
            " .balign 8",
            f" .global _uprog_{prog}_start",
            f"_uprog_{prog}_start:",
            f' .incbin "{bin_path}"',
            f" .global _uprog_{prog}_end",
            f"_uprog_{prog}_end:",
            " .balign 8",
        ])

    lines.extend([
        " .quad 0",
        " .quad 0",
        " .quad 0",
        " .quad 0",
        " .quad 0",
        "",
    ])

    tmp_path = args.out.with_suffix(args.out.suffix + ".tmp")
    tmp_path.write_text("\n".join(lines), encoding="ascii")
    tmp_path.replace(args.out)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"gen_userimg.py error: {exc}", file=sys.stderr)
        sys.exit(1)
