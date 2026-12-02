# recast

Classic PC games running natively on Apple Silicon Macs, iPhone and iPad, recompiled from their original
x86 files. First up: **Harry Potter and the Chamber of Secrets** (PC, 2002).

<p>
  <img src="docs/screenshots/flying-ford.jpg" width="32%" alt="The Flying Ford over Privet Drive">
  <img src="docs/screenshots/casting.jpg" width="32%" alt="Harry casting a spell">
  <img src="docs/screenshots/menu.jpg" width="32%" alt="The pause menu">
  <img src="docs/screenshots/iphone.jpg" width="97%" alt="Playing on iPhone with the touch controls">
</p>

No game files are included: you need your own copy of the PC game. The builds contain your game
files, so share the code, not the builds.

## Quick start

You need an Apple Silicon Mac with Xcode, [Homebrew](https://brew.sh) and the PC disc (or an ISO of
it).

```sh
brew install llvm lld cmake ninja sdl3 libvorbis unshield
git clone https://github.com/patrickgourley/recast.git
cd recast
tools/build_all.sh /path/to/disc.iso
```

That extracts the game, recompiles it and builds both apps (add `--mac-only` to skip iPhone and iPad):

- **Mac:** `build/Harry Potter and the Chamber of Secrets.app`
- **iPhone and iPad:** `build/ios/HP2-unsigned.ipa` (one app for both), installed with
  [Sideloadly](https://sideloadly.io) or AltStore

The first build takes about 10 minutes. Afterwards, `tools/recomp/run.sh` plays it straight from
the checkout.

## Controls on iPhone and iPad

- **Touch:** left stick moves, drag to look, tap something to cast at it, plus on-screen buttons.
- **Apple Pencil:** works like a finger. Squeeze and hold to aim, release to cast.
- **Game controller** and **keyboard/trackpad** also work.

## How it works

`tools/recomp/x86recomp.py` translates the game's engine DLLs from x86 to C++, and a small runtime
(`tools/recomp/runtime/`) stands in for Windows: Win32, Direct3D 7 on Metal (via SDL3) and OpenAL.
The result runs the original engine code, so the game plays exactly like the PC release.

## Licence

MIT, except `patches/`, which is under SurrealEngine's zlib licence. Harry Potter and its game files
belong to their publishers.
