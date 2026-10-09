#!/usr/bin/env python3
"""Disassembles the interpreter-use profile in a log (docs/jit.md, "Profiling").

usage: decode_profile.py [log] [--by-mnemonic]
  log: logcat or stderr text with "profile:" lines (default: stdin).

Sums the reports in the log per (kind, pc), or per (kind, mnemonic) with
--by-mnemonic, and prints them with the disassembly of each encoding
(aarch64-linux-gnu-objdump).
"""
import collections
import re
import subprocess
import sys
import tempfile

LINE = re.compile(r"profile: (\w+)\s+(\d+) pc=0x([0-9a-f]+) insn=([0-9a-f]{8})")


def disassemble(words):
    with tempfile.NamedTemporaryFile(suffix=".bin") as f:
        for w in words:
            f.write(w.to_bytes(4, "little"))
        f.flush()
        out = subprocess.run(["aarch64-linux-gnu-objdump", "-D", "-b", "binary", "-m", "aarch64",
                              f.name], capture_output=True, text=True, check=True).stdout
    text = []
    for line in out.splitlines():
        m = re.match(r"\s+[0-9a-f]+:\s+[0-9a-f]{8}\s+(.*)", line)
        if m:
            text.append(" ".join(m.group(1).split()))
    return text


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    by_mnemonic = "--by-mnemonic" in sys.argv
    src = open(args[0]) if args else sys.stdin
    counts = collections.Counter()
    insns = {}
    for line in src:
        m = LINE.search(line)
        if m:
            kind, n, pc, insn = m.group(1), int(m.group(2)), int(m.group(3), 16), int(m.group(4), 16)
            counts[(kind, pc)] += n
            insns[pc] = insn
    pcs = sorted(insns)
    text = dict(zip(pcs, disassemble([insns[pc] for pc in pcs]))) if pcs else {}
    if by_mnemonic:
        grouped = collections.Counter()
        for (kind, pc), n in counts.items():
            grouped[(kind, text[pc].split()[0] if text.get(pc) else "?")] += n
        for (kind, mnemonic), n in grouped.most_common(40):
            print(f"{n:12d}  {kind:6s} {mnemonic}")
        return
    for (kind, pc), n in counts.most_common(40):
        print(f"{n:12d}  {kind:6s} 0x{pc:x}  {insns[pc]:08x}  {text.get(pc, '?')}")


if __name__ == "__main__":
    main()
