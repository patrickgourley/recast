"""Copies the soundtrack off a raw image of an original Age of Kings CD (2352-byte sectors: BIN, IMG,
BlindWrite's B6I) into a WAV file: everything after the data track, which is CD audio.

    cd_audio.py <CD image> <out.wav>

Only the audio sectors are read; the data track (and the copy-protected program on it) is not."""
import os
import sys
import wave

SECTOR = 2352
SYNC = bytes.fromhex("00ffffffffffffffffffff00")  # starts every raw data sector, never audio


def main(image, out):
    if os.path.getsize(image) % SECTOR:
        return f"{image} isn't a raw CD image (2352-byte sectors); the soundtrack needs one, not an ISO"
    count = os.path.getsize(image) // SECTOR
    with open(image, "rb") as f:
        label = None
        for s in range(400):
            f.seek(s * SECTOR)
            head = f.read(SECTOR)
            if head[:12] == SYNC and head[16:22] == b"\x01CD001":
                label = head[56:88].strip()
                break
        if label != b"AOE2":
            return f"{image} isn't an original Age of Kings CD (volume label {label!r}, expected AOE2)"
        last = 0
        for s in range(count - 1, -1, -1):
            f.seek(s * SECTOR)
            if f.read(12) == SYNC:
                last = s
                break
        if count - last - 1 < 75 * 60:
            return f"{image} has no soundtrack (no CD audio after the data track)"
        with wave.open(out, "wb") as w:
            w.setnchannels(2)
            w.setsampwidth(2)
            w.setframerate(44100)
            f.seek((last + 1) * SECTOR)
            for _ in range(last + 1, count):
                w.writeframes(f.read(SECTOR))
    return None


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    problem = main(sys.argv[1], sys.argv[2])
    if problem:
        sys.exit(problem)
