# recast

Classic PC games running natively on Apple Silicon Macs, iPhone and iPad, recompiled from their
original x86 files.

| Game | Id | Status |
| --- | --- | --- |
| Harry Potter and the Philosopher's / Sorcerer's Stone (PC, 2001) | `hp1` | Runs on Mac, iPhone and iPad; being tested |
| Harry Potter and the Chamber of Secrets (PC, 2002) | `hp2` | Playable on Mac, iPhone and iPad |
| Harry Potter and the Prisoner of Azkaban (PC, 2004) | `hp3` | Planned |

### Philosopher's / Sorcerer's Stone

<p>
  <img src="docs/screenshots/hp1-menu.jpg" width="32%" alt="The main menu">
  <img src="docs/screenshots/hp1-storybook.jpg" width="32%" alt="The storybook intro">
  <img src="docs/screenshots/hp1-dumbledore.jpg" width="32%" alt="Harry and Dumbledore at the grand staircase">
  <img src="docs/screenshots/hp1-iphone.jpg" width="97%" alt="Playing on iPhone with the touch controls">
</p>

### Chamber of Secrets

<p>
  <img src="docs/screenshots/flying-ford.jpg" width="32%" alt="The Flying Ford over Privet Drive">
  <img src="docs/screenshots/casting.jpg" width="32%" alt="Harry casting a spell">
  <img src="docs/screenshots/menu.jpg" width="32%" alt="The pause menu">
  <img src="docs/screenshots/iphone.jpg" width="97%" alt="Playing on iPhone with the touch controls">
</p>

No game files are included: you need your own copy of the PC game. The builds contain your game
files, so share the code, not the builds.

## Quick start

You need an Apple Silicon Mac with Xcode, [Homebrew](https://brew.sh) and the game's PC disc (or an
image of it: ISO, or a raw BIN/IMG).

```sh
brew install llvm lld cmake ninja sdl3 libvorbis unshield
git clone https://github.com/patrickgourley/recast.git
cd recast
./build.sh hp1 /path/to/disc.iso      # or hp2
```

That extracts the game, recompiles it and builds both apps (add `--mac-only` to skip iPhone and iPad):

- **Mac:** `build/<game>/<title>.app`, e.g. `build/hp1/Harry Potter and the Sorcerer's Stone.app`
- **iPhone and iPad:** `build/<game>/<game>.ipa` (one app for both), installed with
  [Sideloadly](https://sideloadly.io) or AltStore

The first build takes about 10 minutes. Afterwards, `platform/mac/run.sh <game>` plays it straight
from the checkout.

## Controls on iPhone and iPad

- **Touch:** left stick moves, drag to look, tap something to cast at it, plus on-screen buttons.
- **Apple Pencil:** works like a finger. Squeeze and hold to aim, release to cast.
- **Game controller** and **keyboard/trackpad** also work.

## How it works

`recomp/x86recomp.py` translates a game's engine DLLs from x86 to C++, and a small runtime
(`recomp/runtime/`) stands in for Windows: Win32, Direct3D 7 on Metal (via SDL3), OpenAL and waveOut
audio. The original engine code runs unchanged, so the games play exactly like the PC releases.

```
build.sh            disc → Mac app and iPhone/iPad app, for any game
games/<id>/         per-game settings (game.conf) and disc extraction
recomp/             the recompiler and the shared runtime
launcher/           stands in for each game's copy-protected launcher executable
platform/mac, ios   app packaging
tools/              research and debugging tools
```

## Contributing

recast is open source and pull requests are welcome, whether that's a bug fix, better controls, a
new platform or another game. See [CONTRIBUTING.md](CONTRIBUTING.md) for how to get started.

## Licence

MIT, except `patches/`, which is under SurrealEngine's zlib licence. Harry Potter and its game files
belong to their publishers.
