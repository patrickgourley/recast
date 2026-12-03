# Disc helpers for the games' extract scripts (sourced).
# mount_disc <disc.iso | raw .img/.bin | mounted folder>: sets DISC to a folder with the disc's files.
# Raw CD images (2352-byte sectors) are converted to an ISO first, which hdiutil can mount.
mount_disc() {
  DISC_MOUNT=""; DISC_TMP=""
  if [ -d "$1" ]; then DISC="$1"; return; fi
  [ -f "$1" ] || { echo "no such disc image: $1" >&2; exit 1; }
  image="$1"
  if ! hdiutil imageinfo "$image" >/dev/null 2>&1; then
    DISC_TMP="$(mktemp -d)"
    python3 - "$image" "$DISC_TMP/disc.iso" <<'PY' || { echo "$1 isn't a disc image hdiutil or recast can read" >&2; exit 1; }
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, 'rb') as f, open(dst, 'wb') as out:
    if f.read(12) != b'\x00' + b'\xff' * 10 + b'\x00':
        sys.exit(1)
    f.seek(0)
    while True:
        sector = f.read(2352)
        if len(sector) < 2352:
            break
        out.write(sector[16:2064] if sector[15] == 1 else sector[24:2072])
PY
    image="$DISC_TMP/disc.iso"
  fi
  DISC_MOUNT="$(hdiutil attach -readonly -nobrowse "$image" | awk -F'\t' '/\/Volumes\// { print $NF }' | tail -1)"
  [ -d "$DISC_MOUNT" ] || { echo "could not mount $1" >&2; exit 1; }
  DISC="$DISC_MOUNT"
}

unmount_disc() {
  if [ -n "$DISC_MOUNT" ]; then hdiutil detach "$DISC_MOUNT" -quiet || hdiutil detach "$DISC_MOUNT" -force -quiet || true; fi
  [ -n "$DISC_TMP" ] && rm -rf "${DISC_TMP:?}"
  DISC_MOUNT=""; DISC_TMP=""
}
