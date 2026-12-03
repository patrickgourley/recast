"""Checks that an EMPIRES2.EXE is one recast can recompile: the 2.0 build (14 Sep 1999) with its code
readable. Retail discs ship the code SafeDisc-encrypted, which recast can't use and won't decrypt."""
import collections
import math
import struct
import sys

SUPPORTED_BUILD = 0x37DDFC16


def entropy(data):
    counts = collections.Counter(data)
    return -sum(n / len(data) * math.log2(n / len(data)) for n in counts.values()) if data else 0.0


def main(path):
    d = open(path, "rb").read()
    if d[:2] != b"MZ":
        return f"{path} isn't a Windows program"
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    build = struct.unpack_from("<I", d, pe + 8)[0]
    count = struct.unpack_from("<H", d, pe + 6)[0]
    first = pe + 24 + struct.unpack_from("<H", d, pe + 20)[0]
    sections = {}
    for i in range(count):
        o = first + 40 * i
        size, offset = struct.unpack_from("<II", d, o + 16)
        sections[d[o:o + 8].rstrip(b"\0").decode(errors="replace")] = d[offset:offset + size]
    if build != SUPPORTED_BUILD or ".text" not in sections or len(sections[".text"]) < 0x100000:
        return (f"{path} isn't the Age of Kings 2.0 program recast supports (EMPIRES2.EXE built 14 Sep 1999). "
                "A retail disc's GAME/EMPIRES2.EXE is a small SafeDisc loader, which recast can't use.")
    # Compiled x86 sits around 6.5 bits per byte; encrypted code is indistinguishable from noise (8.0).
    if entropy(sections[".text"]) > 7.5:
        return f"{path} has SafeDisc-encrypted code. recast can't use it and doesn't decrypt copy protection."
    return None


if __name__ == "__main__":
    problem = main(sys.argv[1])
    if problem:
        sys.exit(problem)
