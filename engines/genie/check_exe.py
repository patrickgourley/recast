"""Checks that a game's executable is the one recast recompiles: the build its game.conf names
(EXE_BUILD, the PE header's timestamp) with readable code. recast supports the releases Microsoft
shipped without copy protection; others ship their programs SafeDisc-encrypted, which recast can't
use and doesn't decrypt.

    check_exe.py <exe> <build stamp> <the release, for messages>"""
import collections
import math
import struct
import sys


def entropy(data):
    counts = collections.Counter(data)
    return -sum(n / len(data) * math.log2(n / len(data)) for n in counts.values()) if data else 0.0


def main(path, build_wanted, release):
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
    if build != build_wanted or ".text" not in sections or len(sections[".text"]) < 0x80000:
        return (f"{path} isn't the program recast supports: {release}, "
                "which Microsoft shipped without copy protection.")
    # Compiled x86 sits around 6.5 bits per byte; encrypted code is indistinguishable from noise (8.0).
    if entropy(sections[".text"]) > 7.5:
        return f"{path} has SafeDisc-encrypted code. recast can't use it and doesn't decrypt copy protection."
    return None


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    problem = main(sys.argv[1], int(sys.argv[2], 16), sys.argv[3])
    if problem:
        sys.exit(problem)
