#!/usr/bin/env python3
"""Patch yaagl's ARM64 Wine so an unaligned IO_STATUS_BLOCK no longer kills a game thread.

Wine's `set_async_iosb` stores the I/O status with `stlr` (store-release). On Apple Silicon a
`stlr` to an unaligned address raises an alignment fault. x86 games may place the IOSB anywhere,
and on ARM64EC the async I/O completion can run inside the SIGUSR1 handler, on the signal stack,
where Wine cannot handle the fault: it logs "nested exception on signal stack" and aborts the
thread. In Petit Planet this is the thread that uploads photos, so posting or saving a favorite
fails until the game restarts.

The patch sends the `stlr` to three unreachable `nop`s nearby and runs `dmb ish` followed by a
plain `str` there, which accepts unaligned addresses and keeps the release ordering.

Usage: fix-ntdll-iosb.py [path/to/ntdll.so]
"""

import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

NOP = 0xD503201F
DMB_ISH = 0xD5033BBF
RET = 0xD65F03C0


def is_b(word: int) -> bool:
    """Return whether the instruction is an unconditional `b`.

    Args:
        word: The instruction.

    Returns:
        True for `b <imm26>`.
    """
    return word & 0xFC000000 == 0x14000000


def b_target(word: int, pc: int) -> int:
    """Return the target of an unconditional `b`.

    Args:
        word: The `b` instruction.
        pc: Its address.

    Returns:
        The branch target address.
    """
    imm = word & 0x03FFFFFF
    if imm & 0x02000000:
        imm -= 0x04000000
    return pc + imm * 4


def encode_b(pc: int, target: int) -> int:
    """Encode `b target` placed at `pc`.

    Args:
        pc: Address of the branch.
        target: Address to branch to.

    Returns:
        The instruction.
    """
    return 0x14000000 | (((target - pc) // 4) & 0x03FFFFFF)


def find_site(words: tuple[int, ...]) -> int:
    """Find the IOSB status store: `str wX, [xN, #4]; stlr wS, [xN]; b <exit>`.

    Args:
        words: The file as 32-bit little-endian words.

    Returns:
        The word index of the `stlr`.

    Raises:
        SystemExit: If the sequence is missing or not unique.
    """
    sites = [
        i
        for i in range(1, len(words) - 1)
        if words[i] & 0xFFFFFC00 == 0x889FFC00
        and words[i - 1] & 0xFFC00000 == 0xB9000000
        and (words[i - 1] >> 10) & 0xFFF == 1
        and (words[i - 1] >> 5) & 31 == (words[i] >> 5) & 31
        and is_b(words[i + 1])
    ]
    if len(sites) != 1:
        sys.exit(
            f"expected one IOSB status store, found {len(sites)}: unknown ntdll.so build"
        )
    return sites[0]


def find_cave(words: tuple[int, ...], near: int) -> int:
    """Find three `nop`s that follow an unconditional `b` or `ret`, so nothing falls into them.

    Args:
        words: The file as 32-bit little-endian words.
        near: Word index to search around.

    Returns:
        The word index of the first `nop`, the nearest one to `near`.

    Raises:
        SystemExit: If there is no such padding.
    """
    caves = [
        i
        for i in range(1, len(words) - 2)
        if words[i : i + 3] == (NOP, NOP, NOP)
        and (is_b(words[i - 1]) or words[i - 1] == RET)
    ]
    if not caves:
        sys.exit("no 3-nop padding found for the patch")
    return min(caves, key=lambda i: abs(i - near))


def main() -> None:
    """Patch ntdll.so in place, keep the original as ntdll.so.orig and re-sign it ad hoc."""
    path = Path(
        sys.argv[1]
        if len(sys.argv) > 1
        else Path.home()
        / "Library/Application Support/Yaagl PP OS/wine/lib/wine/aarch64-unix/ntdll.so"
    )
    data = bytearray(path.read_bytes())
    words = struct.unpack_from(f"<{len(data) // 4}I", data)

    if any(
        words[i] == DMB_ISH
        and words[i + 1] & 0xFFFFFC00 == 0xB9000000
        and is_b(words[i + 2])
        and (is_b(words[i - 1]) or words[i - 1] == RET)
        for i in range(1, len(words) - 2)
    ):
        print(f"already patched: {path}")
        return

    site = find_site(words)
    cave = find_cave(words, site)
    stlr = words[site]
    exit_pc = b_target(words[site + 1], (site + 1) * 4)
    patch = {
        site: encode_b(site * 4, cave * 4),
        cave: DMB_ISH,
        cave + 1: 0xB9000000 | (stlr & 0x3FF),
        cave + 2: encode_b((cave + 2) * 4, exit_pc),
    }
    for index, word in patch.items():
        struct.pack_into("<I", data, index * 4, word)

    backup = path.with_name(path.name + ".orig")
    if not backup.exists():
        shutil.copy2(path, backup)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.chmod(tmp, path.stat().st_mode)
    subprocess.run(
        ["codesign", "-f", "-s", "-", str(tmp)], check=True, capture_output=True
    )
    os.replace(tmp, path)
    print(
        f"patched {path}: stlr at {site * 4:#x} -> {cave * 4:#x}; original kept as {backup.name}"
    )


if __name__ == "__main__":
    main()
