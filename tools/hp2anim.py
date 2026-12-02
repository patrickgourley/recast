#!/usr/bin/env python3
"""Parse Harry Potter 2 'Animation' objects and validate the layout against every export.

Usage: hp2anim.py <package.u> [animation-name]
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ue1pkg import Package, Reader


def read_float(r):
    v = struct.unpack_from("<f", r.data, r.pos)[0]
    r.pos += 4
    return v


def read_i16(r):
    v = struct.unpack_from("<h", r.data, r.pos)[0]
    r.pos += 2
    return v


def parse_animation(pkg, export):
    r = Reader(pkg.data, export["offset"])
    end = export["offset"] + export["size"]
    if r.index() != 0:
        raise ValueError("expected empty property block")

    anim = {"bones": [], "moves": [], "seqs": []}
    for _ in range(r.index()):
        name = pkg.names[r.index()]
        flags = r.u32()
        parent = r.u32()
        anim["bones"].append((name, flags, parent))

    for _ in range(r.index()):
        move = {
            "root_speed": (read_float(r), read_float(r), read_float(r)),
            "track_time": read_float(r),
            "start_bone": r.u32(),
            "flags": r.u32(),
        }
        move["bone_indices"] = [r.u32() for _ in range(r.index())]
        tracks = []
        for _ in range(r.index()):
            flags = r.u32()
            nrot, npos, ntime = r.index(), r.index(), r.index()
            pos_scale = read_float(r)
            time_step = read_float(r)
            tracks.append(dict(flags=flags, nrot=nrot, npos=npos, ntime=ntime,
                               pos_scale=pos_scale, time_step=time_step))
        move["tracks"] = tracks
        anim["moves"].append(move)

    for _ in range(r.index()):
        seq = {"name": pkg.names[r.index()], "group": pkg.names[r.index()],
               "start": r.u32(), "frames": r.u32()}
        notifies = []
        for _ in range(r.index()):
            notifies.append((read_float(r), pkg.names[r.index()]))
        seq["notifies"] = notifies
        seq["rate"] = read_float(r)
        anim["seqs"].append(seq)

    anim["rotations"] = [(read_i16(r), read_i16(r), read_i16(r)) for _ in range(r.index())]
    anim["positions"] = [(read_i16(r), read_i16(r), read_i16(r)) for _ in range(r.index())]
    anim["times"] = [r.u8() for _ in range(r.index())]
    anim["leftover"] = end - r.pos
    return anim


def main():
    pkg = Package(sys.argv[1])
    wanted = sys.argv[2] if len(sys.argv) > 2 else None
    ok = bad = 0
    for e in pkg.exports:
        if pkg.ref_name(e["class_ref"]) != "Animation":
            continue
        if wanted and e["name"] != wanted:
            continue
        try:
            anim = parse_animation(pkg, e)
            tracks = [t for m in anim["moves"] for t in m["tracks"]]
            sums = (sum(t["nrot"] for t in tracks), sum(t["npos"] for t in tracks), sum(t["ntime"] for t in tracks))
            pools = (len(anim["rotations"]), len(anim["positions"]), len(anim["times"]))
            good = anim["leftover"] == 0 and sums == pools
            ok += good
            bad += not good
            if wanted or not good:
                print(f"{e['name']}: bones={len(anim['bones'])} moves={len(anim['moves'])} seqs={len(anim['seqs'])} "
                      f"leftover={anim['leftover']} track-sums={sums} pools={pools}")
            if wanted:
                for s in anim["seqs"][:20]:
                    print("  seq", s)
        except Exception as ex:
            bad += 1
            print(f"{e['name']}: parse error {ex}")
    print(f"ok={ok} bad={bad}")


if __name__ == "__main__":
    main()
