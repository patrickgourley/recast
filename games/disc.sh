# Disc helpers for the games' extract scripts (sourced).
# mount_disc <disc.iso | raw .img/.bin | mounted folder>: sets DISC to a folder with the disc's files.
# Raw CD images (2352-byte sectors: BIN, IMG, BlindWrite's B6I) are converted to an ISO first, which
# hdiutil can mount.
mount_disc() {
  DISC_MOUNT=""; DISC_TMP=""
  if [ -d "$1" ]; then DISC="$1"; return; fi
  [ -f "$1" ] || { echo "no such disc image: $1" >&2; exit 1; }
  DISC_MOUNT="$(hdiutil attach -readonly -nobrowse "$1" 2>/dev/null | awk -F'\t' '/\/Volumes\// { print $NF }' | tail -1)"
  if [ ! -d "$DISC_MOUNT" ]; then
    DISC_TMP="$(mktemp -d)"
    python3 - "$1" "$DISC_TMP/disc.iso" <<'PY' || { echo "$1 isn't a disc image hdiutil or recast can read" >&2; exit 1; }
import sys
src, dst = sys.argv[1], sys.argv[2]
bcd = lambda v: (v >> 4) * 10 + (v & 15)
with open(src, 'rb') as f, open(dst, 'wb') as out:
    head = f.read(16)
    if head[:12] != b'\x00' + b'\xff' * 10 + b'\x00':
        sys.exit(1)
    # Some dumps start with the 2-second pregap: sector addresses (minutes:seconds:frames) say where
    # the data's first sector (address 00:02:00) is.
    first = (bcd(head[12]) * 60 + bcd(head[13])) * 75 + bcd(head[14]) - 150
    f.seek(max(0, -first) * 2352)
    while True:
        sector = f.read(2352)
        if len(sector) < 2352:
            break
        out.write(sector[16:2064] if sector[15] == 1 else sector[24:2072])
PY
    DISC_MOUNT="$(hdiutil attach -readonly -nobrowse "$DISC_TMP/disc.iso" | awk -F'\t' '/\/Volumes\// { print $NF }' | tail -1)"
  fi
  [ -d "$DISC_MOUNT" ] || { echo "could not mount $1" >&2; exit 1; }
  DISC="$DISC_MOUNT"
}

unmount_disc() {
  if [ -n "$DISC_MOUNT" ]; then hdiutil detach "$DISC_MOUNT" -quiet || hdiutil detach "$DISC_MOUNT" -force -quiet || true; fi
  [ -n "$DISC_TMP" ] && rm -rf "${DISC_TMP:?}"
  DISC_MOUNT=""; DISC_TMP=""
}
