# recast

Classic PC games running natively on Apple Silicon Macs, iPhone, iPad and Android, recompiled from
their original x86 files.

| Game | Id | Status |
| --- | --- | --- |
| Harry Potter and the Philosopher's / Sorcerer's Stone (PC, 2001) | `hp1` | Runs on Mac, iPhone, iPad and [Android](#android); being tested |
| Harry Potter and the Chamber of Secrets (PC, 2002) | `hp2` | Playable on Mac, iPhone and iPad; runs on [Android](#android) |
| Harry Potter and the Prisoner of Azkaban (PC, 2004) | `hp3` | Runs on Mac, iPhone, iPad and [Android](#android); being tested |
| Age of Empires (PC, 1997) | `aoe1` | Runs on Mac, iPhone, iPad and [Android](#android); being tested. Needs the [Age of Empires Collector's Edition DVD](#age-of-empires), the release without copy protection |
| Age of Empires: The Rise of Rome (PC, 1998) | `aoe1ror` | Runs on Mac, iPhone, iPad and [Android](#android); being tested. Same DVD |
| Age of Empires II: The Age of Kings (PC, 1999) | `aoe2` | Runs on Mac, iPhone, iPad and [Android](#android); being tested. Same DVD |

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
  <img src="docs/screenshots/hp3-iphone.jpg" width="97%" alt="Playing on iPhone with the touch controls">
</p>

### Age of Empires and The Rise of Rome

<p>
  <img src="docs/screenshots/aoe1-menu.jpg" width="32%" alt="Age of Empires' main menu">
  <img src="docs/screenshots/aoe1ror-menu.jpg" width="32%" alt="The Rise of Rome's main menu">
  <img src="docs/screenshots/aoe1-town-center.jpg" width="32%" alt="A Town Center training a villager in a random map game">
  <img src="docs/screenshots/aoe1-iphone.jpg" width="97%" alt="Playing on iPhone: tap to select and command, drag with two fingers to scroll">
</p>

### Age of Empires II: The Age of Kings

<p>
  <img src="docs/screenshots/aoe2-menu.jpg" width="32%" alt="The main menu">
  <img src="docs/screenshots/aoe2-setup.jpg" width="32%" alt="Setting up a random map game">
  <img src="docs/screenshots/aoe2-town-center.jpg" width="32%" alt="A Town Center selected in a random map game">
  <img src="docs/screenshots/aoe2-iphone.jpg" width="97%" alt="Playing on iPhone: tap to select and command, drag with two fingers to scroll">
</p>

No game files are included: you need your own copy of each PC game. The Harry Potter games have
been built from their English retail discs. The builds contain your game files, so share the code,
not the builds.

Building needs an Apple Silicon Mac; the apps it makes run on Macs, iPhone and iPad, and Android.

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
about 10 minutes; the disc is only needed the first time. Installed with a free Apple ID, the
iPhone/iPad app stops opening after 7 days until you install it again; a paid developer account
makes that a year.

Build any of the games, together or separately, for any platforms (without `--mac`, `--ios` or
`--android`, every platform whose tools are installed):

```sh
./build.sh hp1 hp1.img hp3 hp3.iso      # HP1 and HP3 in one app (for each platform) with a game picker
./build.sh --ios hp1 hp2 hp3            # all three, already extracted, in one iPhone/iPad app
./build.sh --mac --separate hp2 hp3     # an app per game, Mac only
./build.sh --android aoe1 aoe2          # one Android app with both
```

| You built | Mac | iPhone and iPad | Android |
| --- | --- | --- | --- |
| one game | `build/<game>/<title>.app` | `build/<game>/<game>.ipa` | `build/<game>/<game>.apk` |
| several games | `build/recast/Recast.app` | `build/recast/recast.ipa` | `build/recast/recast.apk` |

`platform/mac/run.sh <game>` also plays a game straight from the checkout.

## Android

> **Barely tested on real hardware.** The Android builds have been run in Google's Android emulator
> and briefly on a real phone. They should work on 64-bit ARM devices running Android 8 or later,
> but expect rough edges, and please open an issue with what you find.

Every game builds for Android (the Harry Potter games need a device with Vulkan, which is nearly all
of them since Android 10). The build needs the Android SDK with an NDK, build tools and a platform (with Android Studio, or
`brew install --cask android-commandlinetools` and `sdkmanager "platforms;android-36"
"build-tools;37.0.0" "ndk;30.0.16248370"`) and a JDK (`brew install openjdk`).

The games' files are too big to put inside the app, so the APK holds only the code. After installing
it (`adb install build/recast/recast.apk`, or by opening the APK on the device), copy each game's
folder to the device: over USB, `platform/android/push_game.sh <game>`; or by hand, `gamedata/<game>`
to `Android/data/local.recast.app/files/Games/<game>/Game` on the device's storage (with a game's own
app, its app id in place of `local.recast.app`). The app shows only the games it finds there, and
says where to put them if there are none. APKs are signed with a local debug key.

### Android emulators on a PC

Android emulators on Windows PCs (BlueStacks, LDPlayer, MuMu, Google's own) run x86_64 Android, where
an ARM app runs only through a translator far too slow for these games. Build for them with
`RECAST_ANDROID_ABI=x86_64`, e.g. `RECAST_ANDROID_ABI=x86_64 ./build.sh --android hp1 hp2 hp3`, which
makes `recast-x86_64.apk` (or `<game>-x86_64.apk`) beside the ARM one. Set the emulator's graphics to
Vulkan for the Harry Potter games. This build hasn't been tried in a Windows emulator yet.

### Performance

Each game runs its logic on one processor core, as on the PC, so a phone's single-core speed matters
far more than its core count or graphics. As a rough guide:

| Device | Expect |
| --- | --- |
| Older or budget phones (around 2017 and earlier, or processors with only small Cortex-A53/A55 cores) | Runs, but choppily: around 12-15 fps |
| Mid-range phones from about 2020 on | Playable |
| Flagships from about 2019 on, and recent mid-range or better phones | Smooth |

Prisoner of Azkaban is the most demanding of the three. Have at least 3 GB of RAM.

## Controls on iPhone, iPad and Android

- **Touch:** left stick moves, drag to look, tap something to cast at it, plus on-screen buttons.
- **Apple Pencil:** works like a finger. Squeeze and hold to aim, release to cast.
- **Game controller** and **keyboard/trackpad** also work.

## Age of Empires

recast builds Age of Empires, The Rise of Rome and The Age of Kings from the **Age of Empires
Collector's Edition DVD** (Microsoft, 2006), which holds all four games: those three and The
Conquerors. Earlier CD releases of The Age of Kings, and Microsoft's patches for it, ship the game
program encrypted by SafeDisc copy protection. On this DVD, Microsoft shipped every game's program
unencrypted (The Age of Kings as patched version 2.0a), so building them involves no copy-protection
removal by recast or by you.

```sh
./build.sh aoe1 /path/to/AOE.iso aoe1ror /path/to/AOE.iso aoe2 /path/to/AOE.iso
```

Each game's import (`games/<id>/extract.sh`) takes the DVD or an image of it, uses the English edition
(`AOE2_LANGUAGE=DE`, `FR` or `SP` picks another), and checks the program: any other version, or an
encrypted one, stops it with an explanation. recast never decrypts or bypasses copy protection and
doesn't point to anything that does. The movies need ffmpeg (`brew install ffmpeg`) to convert them
for macOS and iOS.

Music:

- **Age of Empires and The Rise of Rome** play MIDI music. The import renders it with macOS's own
  General MIDI synthesizer (iOS has none), so it sounds as it did through Windows'.
- **The Age of Kings'** music was CD audio on its original CD, which the DVD doesn't have, so in play
  recast uses the DVD's soundtrack folder instead: 20 tracks from across the series. To hear the
  original soundtrack, also give a raw image of an Age of Kings CD (BIN/IMG or BlindWrite's B6I, not
  an ISO) when the game is first imported (or after deleting `gamedata/aoe2`); only its audio is read:

  ```sh
  AOE2_MUSIC_CD=/path/to/aok-cd.bin ./build.sh aoe2 /path/to/AOE.iso
  ```

## How it works

`recomp/x86recomp.py` translates a game's engine DLLs from x86 to C++, and a small runtime
(`recomp/runtime/`) stands in for Windows: Win32, Direct3D 7 and 8 on Metal or Vulkan (via SDL3), DirectInput,
OpenAL and waveOut audio. The original game logic runs unchanged, so the games should play like the
PC releases; see [Known issues](#known-issues) for where they don't yet. The Age of Empires games run on Ensemble's Genie engine, which has its own recompiler
and runtime (`engines/genie/`); recast's starts it when one is picked.

```
build.sh            disc → Mac app and iPhone/iPad app, for any game
games/<id>/         per-game settings (game.conf) and disc extraction
recomp/             the recompiler and the shared runtime
engines/genie/      the Age of Empires games' recompiler and runtime
launcher/           stands in for each game's copy-protected launcher executable
platform/mac, ios   app packaging
tools/              research and debugging tools
```

## Known issues

- **Prisoner of Azkaban:** the sky around the Whomping Willow renders blue.
- **Age of Empires games:** the minimap stays black.
- **Android:** tested on one real phone so far (see [Android](#android)).
- **Speedruns:** timing, glitches and skips haven't been checked against the PC releases yet. If
  something behaves differently, please open an issue.

## Contributing

recast is open source and pull requests are welcome, whether that's a bug fix, better controls, a
new platform or another game. See [CONTRIBUTING.md](CONTRIBUTING.md) for how to get started.

## Licence

MIT, except `patches/`, which is under SurrealEngine's zlib licence. Harry Potter, Age of Empires and
their game files belong to their owners; recast isn't affiliated with or endorsed by them.
