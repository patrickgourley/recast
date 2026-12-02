#!/bin/sh
# Headless benchmark: frames/second of the native build over a fixed run (PrivetDr intro by default).
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
MAP="${1:-PrivetDr.unr}"
FRAMES="${2:-2400}"
start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
RECOMP_HEADLESS=1 RECOMP_FPS=1 REFLAUNCH_FIXEDSTEP=0.0333333 REFLAUNCH_MAXFRAMES="$FRAMES" \
  "$ROOT/tools/runfor" 600 "$ROOT/tools/recomp/run.sh" "$MAP" > "$ROOT/build/recomp/bench.log" 2>&1
end=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
grep -a "fps" "$ROOT/build/recomp/bench.log" | awk '{gsub("recomp: ",""); s+=$1; n++} END{ if (n) printf "average %.1f fps over %d samples\n", s/n, n}'
echo "wall $(echo "$end - $start" | bc) s for $FRAMES frames"
