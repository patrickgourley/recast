# recast

Classic PC games running natively on Apple Silicon Macs, iPhone and iPad, recompiled from their
original x86 files.

| Game | Id | Status |
| --- | --- | --- |
| Harry Potter and the Philosopher's / Sorcerer's Stone (PC, 2001) | `hp1` | Runs on Mac, iPhone and iPad; being tested |
| Harry Potter and the Chamber of Secrets (PC, 2002) | `hp2` | Playable on Mac, iPhone and iPad |
| Harry Potter and the Prisoner of Azkaban (PC, 2004) | `hp3` | Runs on Mac, iPhone and iPad; being tested |
| Age of Empires II: The Age of Kings (PC, 1999) | `aoe2` | Runs on Mac and iPad. Imported from an installed 2.0 copy (`./build.sh aoe2 /path/to/installed/game`) whose `EMPIRES2.EXE` isn't encrypted; see [Age of Empires II](#age-of-empires-ii) |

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

### Prisoner of Azkaban

<p>
  <img src="docs/screenshots/hp3-menu.jpg" width="32%" alt="The main menu">
  <img src="docs/screenshots/hp3-castle-steps.jpg" width="32%" alt="Harry and Hermione on the castle steps">
  <img src="docs/screenshots/hp3-courtyard.jpg" width="32%" alt="Harry, Ron and Hermione in the courtyard">
</p>

### Age of Empires II: The Age of Kings

<p>
  <img src="docs/screenshots/aoe2-menu.jpg" width="32%" alt="The main menu">
  <img src="docs/screenshots/aoe2-setup.jpg" width="32%" alt="Setting up a random map game">
  <img src="docs/screenshots/aoe2-town-center.jpg" width="32%" alt="A Town Center selected in a random map game">
</p>

No game files are included: you need your own copy of each PC game. The builds contain your game
files, so share the code, not the builds.

## Quick start

You need an Apple Silicon Mac with Xcode, [Homebrew](https://brew.sh) and the game's PC disc (or an
image of it: ISO, or a raw BIN/IMG).

```sh
brew install llvm lld cmake ninja sdl3 libvorbis unshield
git clone https://github.com/patrickgourley/recast.git
cd recast
./build.sh hp1 /path/to/disc.iso
```

That extracts the game, recompiles it and builds a Mac app and an iPhone/iPad app (one app for
both), which you install with [Sideloadly](https://sideloadly.io) or AltStore. The first build takes
about 10 minutes; the disc is only needed the first time.

Build any of the games, together or separately, for either platform or both:

```sh
./build.sh hp1 hp1.img hp3 hp3.iso      # HP1 and HP3 in one app (for each platform) with a game picker
./build.sh --ios hp1 hp2 hp3            # all three, already extracted, in one iPhone/iPad app
./build.sh --mac --separate hp2 hp3     # an app per game, Mac only
```

| You built | Mac | iPhone and iPad |
| --- | --- | --- |
| one game | `build/<game>/<title>.app` | `build/<game>/<game>.ipa` |
| several games | `build/recast/Recast.app` | `build/recast/recast.ipa` |

`platform/mac/run.sh <game>` also plays a game straight from the checkout.

## Controls on iPhone and iPad

- **Touch:** left stick moves, drag to look, tap something to cast at it, plus on-screen buttons.
- **Apple Pencil:** works like a finger. Squeeze and hold to aim, release to cast.
- **Game controller** and **keyboard/trackpad** also work.

## Age of Empires II

recast supports The Age of Kings version 2.0 (`EMPIRES2.EXE` built 14 September 1999). Retail discs
and Microsoft's patches ship that program encrypted by SafeDisc copy protection, and recast can't use
an encrypted program: it doesn't decrypt or bypass copy protection, and it doesn't include or point to
anything that does. The import (`games/aoe2/extract.sh`) checks the program and stops with an
explanation if its code is encrypted. recast contains none of Microsoft's code; you supply the game.

## How it works

`recomp/x86recomp.py` translates a game's engine DLLs from x86 to C++, and a small runtime
(`recomp/runtime/`) stands in for Windows: Win32, Direct3D 7 and 8 on Metal (via SDL3), DirectInput,
OpenAL and waveOut audio. The original engine code runs unchanged, so the games play exactly like the
PC releases. Age of Empires II has its own recompiler and runtime (`engines/aoe2/`), which recast's
starts when it's picked.

```
build.sh            disc → Mac app and iPhone/iPad app, for any game
games/<id>/         per-game settings (game.conf) and disc extraction
recomp/             the recompiler and the shared runtime
engines/aoe2/       Age of Empires II's own recompiler and runtime
launcher/           stands in for each game's copy-protected launcher executable
platform/mac, ios   app packaging
tools/              research and debugging tools
```

## Contributing

recast is open source and pull requests are welcome, whether that's a bug fix, better controls, a
new platform or another game. See [CONTRIBUTING.md](CONTRIBUTING.md) for how to get started.

## Licence

MIT, except `patches/`, which is under SurrealEngine's zlib licence. Harry Potter, Age of Empires and
their game files belong to their owners; recast isn't affiliated with or endorsed by them.
