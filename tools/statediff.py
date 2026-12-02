#!/usr/bin/env python3
"""Compare an actor-state trace from the original engine (tools/reflaunch, REFLAUNCH_TRACE) with one
from the port (UE1PAD_STATE_TRACE).

Both traces are delta-encoded per frame (see tools/reflaunch/reftrace.h). The two runs are aligned
per map visit (the Nth visit of a map in one trace pairs with the Nth in the other) and by the
level's TimeSeconds, then compared actor by actor using tolerances per property.

Usage:
  statediff.py REF PORT [--map NAME] [--actor SUBSTR] [--anims] [--every SECONDS] [--max N]

  --anims     print the animation timeline (sequence changes) of matching actors from both runs
  --actor     restrict the report to actors whose name contains SUBSTR (comma separated)
  --every     sample interval in seconds of game time (default 0.1)
"""
import argparse
import math
import re
import sys
from collections import defaultdict

ZERO_TOKENS = {"", "none", "false", "0", "0.0", "0.000000"}
STRUCT_RE = re.compile(r"(\w+)=([^,()]+)")
OBJECT_RE = re.compile(r"^\w+'([^']*)'$")


def normalize(raw):
    raw = raw.strip()
    if raw.startswith("(") and raw.endswith(")"):
        out = {}
        for key, value in STRUCT_RE.findall(raw):
            try:
                out[key] = float(value)
            except ValueError:
                out[key] = value.strip().lower()
        return out
    m = OBJECT_RE.match(raw)
    if m:
        return m.group(1).split(".")[-1].lower()
    low = raw.lower()
    if low in ZERO_TOKENS or low.endswith("_none"):
        return 0.0
    if low == "true":
        return 1.0
    try:
        return float(raw)
    except ValueError:
        return low


def parse(path):
    """Yield (map, time, frame, state) snapshots; state maps actor name -> record dict."""
    state = {}
    current = None
    visits = defaultdict(int)
    last_map = None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line:
                continue
            if line[0] == "@":
                if current is not None:
                    yield current + (state,)
                parts = line[1:].split("\t")
                frame = int(parts[0])
                map_name = parts[1].lower() if len(parts) > 1 else ""
                try:
                    time = float(parts[2]) if len(parts) > 2 and parts[2] else 0.0
                except ValueError:
                    time = 0.0
                if map_name != last_map:
                    visits[map_name] += 1
                    last_map = map_name
                current = ((map_name, visits[map_name]), time, frame)
                continue
            if line[0] == "-":
                state.pop(line[1:].split(".", 1)[-1].lower(), None)
                continue
            fields = line.split("\t")
            if len(fields) < 3:
                continue
            name = fields[0].split(".", 1)[-1].lower()
            rec = {"_path": fields[0], "_class": fields[1].lower(), "_state": fields[2].lower()}
            for kv in fields[3:]:
                key, _, value = kv.partition("=")
                rec[key] = value
            state[name] = rec
    if current is not None:
        yield current + (state,)


def sample(path, every):
    """Collect snapshots per map visit at most every `every` seconds of game time."""
    visits = defaultdict(list)
    next_time = {}
    for visit, time, frame, state in parse(path):
        if visit not in next_time or time >= next_time[visit] or time < next_time[visit] - every * 2:
            visits[visit].append((time, frame, {k: dict(v) for k, v in state.items()}))
            next_time[visit] = time + every
    return visits


def angle_diff(a, b):
    d = (a - b) % 65536
    return min(d, 65536 - d)


def differs(prop, a, b):
    """Return a short description when two normalized values differ beyond tolerance."""
    if isinstance(a, dict) or isinstance(b, dict):
        a = a if isinstance(a, dict) else {}
        b = b if isinstance(b, dict) else {}
        keys = set(a) | set(b)
        if prop == "Rotation":
            worst = max((angle_diff(float(a.get(k, 0)), float(b.get(k, 0))) for k in keys), default=0)
            return worst > 800
        if prop in ("Location", "Velocity"):
            dist = math.sqrt(sum((float(a.get(k, 0)) - float(b.get(k, 0))) ** 2 for k in keys
                                 if isinstance(a.get(k, 0), float) and isinstance(b.get(k, 0), float)))
            return dist > (8.0 if prop == "Location" else 25.0)
        return any(a.get(k, 0) != b.get(k, 0) for k in keys)
    if isinstance(a, float) and isinstance(b, float):
        if prop == "AnimFrame":
            return abs(a - b) > 0.15
        tol = 0.05 * max(abs(a), abs(b), 1.0)
        return abs(a - b) > tol
    return a != b


def fmt(value):
    if isinstance(value, dict):
        return "(" + ",".join(f"{k}={v:.1f}" if isinstance(v, float) else f"{k}={v}" for k, v in value.items()) + ")"
    if isinstance(value, float):
        return f"{value:g}"
    return str(value)


def nearest(snapshots, time):
    best = None
    for snap in snapshots:
        if snap[0] <= time + 1e-4:
            best = snap
        else:
            break
    return best


def first_seen(snapshots):
    seen = {}
    for time, _, state in snapshots:
        for name, rec in state.items():
            if name not in seen:
                seen[name] = (time, rec["_class"], normalize(rec.get("Owner", "")))
    return seen


def pair_spawned(rsnaps, psnaps):
    """Map port actor names onto original names. Spawned actors are numbered per engine, so a
    shared name only identifies the same actor when class and owner agree too; the rest pair by
    (class, owner) and then by class, in order of appearance."""
    rseen, pseen = first_seen(rsnaps), first_seen(psnaps)
    mapping = {}
    for name, (_, cls, owner) in pseen.items():
        if name in rseen and rseen[name][1] == cls and rseen[name][2] == owner:
            mapping[name] = name
    for key in (lambda v: (v[1], v[2]), lambda v: v[1]):
        taken = set(mapping.values())
        rgroups, pgroups = defaultdict(list), defaultdict(list)
        for name, v in rseen.items():
            if name not in taken:
                rgroups[key(v)].append((v[0], name))
        for name, v in pseen.items():
            if name not in mapping:
                pgroups[key(v)].append((v[0], name))
        for k, plist in pgroups.items():
            for (_, pname), (_, rname) in zip(sorted(plist), sorted(rgroups.get(k, []))):
                mapping[pname] = rname
    return mapping, rseen, pseen


def rename(snapshots, mapping):
    out = []
    for time, frame, state in snapshots:
        out.append((time, frame, {mapping.get(k, k + "~port"): v for k, v in state.items()}))
    return out


def state_name(rec):
    state = rec["_state"]
    return "none" if state == rec["_class"] else state


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ref")
    ap.add_argument("port")
    ap.add_argument("--map")
    ap.add_argument("--actor")
    ap.add_argument("--anims", action="store_true")
    ap.add_argument("--every", type=float, default=0.1)
    ap.add_argument("--max", type=int, default=60)
    ap.add_argument("--spawn-drift", type=float, default=0.5)
    ap.add_argument("--min-samples", type=int, default=3, help="ignore divergences seen in fewer samples")
    args = ap.parse_args()

    actor_filter = [a.lower() for a in args.actor.split(",")] if args.actor else None
    wanted = (lambda n: any(a in n for a in actor_filter)) if actor_filter else (lambda n: True)
    ref = sample(args.ref, args.every)
    port = sample(args.port, args.every)

    print("map visits (original): " + ", ".join(f"{m}#{n}" for m, n in ref))
    print("map visits (port):     " + ", ".join(f"{m}#{n}" for m, n in port))

    for visit in ref:
        if args.map and visit[0] != args.map.lower():
            continue
        if visit not in port:
            print(f"\n== {visit[0]}#{visit[1]}: not reached by the port")
            continue
        rsnaps = ref[visit]
        mapping, rseen, pseen = pair_spawned(rsnaps, port[visit])
        psnaps = rename(port[visit], mapping)
        end = min(rsnaps[-1][0], psnaps[-1][0])
        print(f"\n== {visit[0]}#{visit[1]}  compared 0..{end:.2f}s  (original to {rsnaps[-1][0]:.2f}s, port to {psnaps[-1][0]:.2f}s)")

        unpaired_r = sorted((t, n, c) for n, (t, c, _) in rseen.items() if n not in mapping.values() and t <= end and wanted(n))
        unpaired_p = sorted((t, n, c) for n, (t, c, _) in pseen.items() if n not in mapping and t <= end and wanted(n))
        if unpaired_r:
            print(f"  only in the original ({len(unpaired_r)}):")
            for t, n, c in unpaired_r[:args.max]:
                print(f"    t={t:6.2f}  {n} ({c})")
        if unpaired_p:
            print(f"  only in the port ({len(unpaired_p)}):")
            for t, n, c in unpaired_p[:args.max]:
                print(f"    t={t:6.2f}  {n} ({c})")

        drift = []
        for pname, rname in mapping.items():
            if not wanted(rname):
                continue
            rt, pt = rseen[rname][0], pseen[pname][0]
            if abs(rt - pt) > args.spawn_drift and min(rt, pt) <= end:
                drift.append((min(rt, pt), rname, rseen[rname][1], rt, pt, pname))
        if drift:
            print(f"  appears at a different time ({len(drift)}):")
            for _, rname, cls, rt, pt, pname in sorted(drift)[:args.max]:
                alias = f" [port: {pname}]" if pname != rname else ""
                print(f"    {rname} ({cls}){alias}: original t={rt:.2f}  port t={pt:.2f}  ({pt - rt:+.2f}s)")

        diffs = defaultdict(dict)
        counts = defaultdict(int)
        compared = defaultdict(int)
        anim_ref, anim_port = defaultdict(list), defaultdict(list)
        for time, _, rstate in rsnaps:
            if time > end:
                break
            psnap = nearest(psnaps, time)
            if not psnap:
                continue
            pstate = psnap[2]
            for name, rrec in rstate.items():
                if not wanted(name):
                    continue
                anim = rrec.get("AnimSequence", "")
                if not anim_ref[name] or anim_ref[name][-1][1] != anim:
                    anim_ref[name].append((time, anim))
                prec = pstate.get(name)
                if prec is None:
                    continue
                panim = prec.get("AnimSequence", "")
                if not anim_port[name] or anim_port[name][-1][1] != panim:
                    anim_port[name].append((time, panim))
                compared[name] += 1
                if state_name(rrec) != state_name(prec):
                    diffs[name].setdefault("state", (time, state_name(rrec), state_name(prec), rrec["_class"]))
                    counts[(name, "state")] += 1
                for prop, rvalue in rrec.items():
                    if prop.startswith("_") or prop not in prec:
                        continue
                    a, b = normalize(rvalue), normalize(prec[prop])
                    if differs(prop, a, b):
                        diffs[name].setdefault(prop, (time, fmt(a), fmt(b), rrec["_class"]))
                        counts[(name, prop)] += 1

        for name in list(diffs):
            for prop in list(diffs[name]):
                if counts[(name, prop)] < args.min_samples:
                    del diffs[name][prop]
            if not diffs[name]:
                del diffs[name]
        if diffs:
            order = sorted(diffs.items(), key=lambda kv: min(v[0] for v in kv[1].values()))
            print(f"  diverging actors ({len(order)}), first divergence per property:")
            for name, props in order[:args.max]:
                cls = next(iter(props.values()))[3]
                print(f"    {name} ({cls})")
                for prop, (time, a, b, _) in sorted(props.items(), key=lambda kv: kv[1][0]):
                    share = 100 * counts[(name, prop)] // max(compared[name], 1)
                    print(f"      t={time:6.2f} {prop}: original={a}  port={b}  ({share}% of samples)")

        if args.anims:
            print("  animation timelines (original | port):")
            for name in sorted(set(anim_ref) | set(anim_port)):
                r = anim_ref.get(name, [])
                p = anim_port.get(name, [])
                if [x[1] for x in r] == [x[1] for x in p] and len(r) <= 1:
                    continue
                print(f"    {name}:")
                print("      original: " + " ".join(f"{t:.1f}:{a or '-'}" for t, a in r[:40]))
                print("      port:     " + " ".join(f"{t:.1f}:{a or '-'}" for t, a in p[:40]))


if __name__ == "__main__":
    main()
