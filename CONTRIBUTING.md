# Contributing to recast

Thanks for helping! Bug reports, fixes, new controls, new platforms and new games are all welcome.

## Ground rules

- **Never commit game files**, or anything derived from them: extracted data, recompiled output or
  built apps. `gamedata/` and `build/` are git-ignored; keep it that way. Everyone builds from their
  own copy of the game.
- **No copy-protection removal.** recast never decrypts or bypasses copy protection, and the repo
  never includes, links to or explains anything that does. It replaces a protected launcher with its
  own, and recompiles only program code that the player supplies in readable form: if a game's
  program is encrypted, recast says so and stops.
- Keep changes focused, and describe how you tested them (which game, Mac or iPhone/iPad).

## Getting set up

Follow the quick start in the README to build a game you own. Useful commands while working:

```sh
platform/mac/run.sh hp2 Adv1Willow.unr     # run from the checkout, optionally at a map
recomp/build.sh hp2                        # rebuild after runtime changes
platform/ios/build_ios.sh hp2 simulator    # build for the iOS Simulator
```

Headless runs are handy for testing without a window: `RECOMP_HEADLESS=1`, plus
`REFLAUNCH_MAXFRAMES=<n>`, `RECOMP_SHOT_DIR=<dir>` / `RECOMP_SHOT_EVERY=<n>` for frame captures and
`RECOMP_INPUT=frame:Key:press|release,...` for scripted input.

`RECOMP_FPS=1` logs the frame rate every 300 frames; for the Harry Potter games' GPU renderer, also
how each frame's time splits between the game, recording and submitting the GPU commands, and waiting
for the display. Android has no command line, so settings go in `Android/data/<app>/files/env.txt` on
the device, one `NAME=value` per line (`chmod 644` it if written with `adb shell`):
`RECOMP_GAME_ID=<game>` skips the picker, and for the Harry Potter games `RECOMP_ARGS=<arguments>`
passes the game arguments, such as a map to start in.

## Adding a game

1. Add `games/<id>/game.conf` (copy an existing one): title, the retail executable the launcher
   replaces, where settings live, and the DLLs to recompile.
2. Add `games/<id>/extract.sh`, which lays the game out from its disc (`games/disc.sh` mounts ISO
   and raw CD images).
3. Run `./build.sh <id> <disc>` and fix what's missing. The runtime stops with
   `unimplemented import DLL!Function` when a game calls a Windows function it doesn't provide yet;
   those live in `recomp/runtime/` (`runtime.cpp`, `crt.inc`, `gui.inc`, `sync.inc`, `winmm.inc`, `d3d7.inc`,
   `d3d8.inc`, `dinput.inc`, ...). Unreal Engine 2 games set `ENGINE=ue2` in their `game.conf`.

Games on Ensemble's Genie engine (the Age of Empires games) set `ENGINE=genie` and are built by
`engines/genie/`, which recompiles the whole game program. Their `game.conf` also names the program's
build (`EXE_BUILD`), its folder and registry key (`GENIE_DIR`, `GENIE_REGISTRY`) and, for two-finger
scrolling on iOS, its view functions (`VIEW_PAN`); `games/<id>/overrides.txt` lists the functions the
runtime replaces, by address. Missing Windows functions live in `engines/genie/runtime/win32/`.

The Genie runtime also builds for Android. What differs by platform sits behind small interfaces in
`engines/genie/runtime/win32/` (`text.h`, `audio_file.h`, `movie.h`), implemented in `runtime/apple/`
and `runtime/android/`; recast's own Android start-up is `recomp/runtime/android.inc`. To try a
change on Android, with Google's emulator (or a device) attached:

```sh
platform/android/build_android.sh aoe2      # build/aoe2/aoe2.apk
adb install -r build/aoe2/aoe2.apk
platform/android/push_game.sh aoe2          # copy the game's files over, once
```

The game's log is at `Android/data/<app id>/files/Documents/recast.log` on the device
(`adb shell cat /sdcard/Android/data/local.recast.aoe2/files/Documents/recast.log`). Android apps
have no command line, so settings for testing (`RECOMP_FPS=1`, `RECOMP_SHOT_DIR=...` and the like) go
one per line in `Android/data/<app id>/files/env.txt`, which the app reads at start-up.

The Unreal games build for Android the same way (`recomp/build.sh <game>` first, which generates
their C++). Their renderer runs on SDL's GPU API with Metal shaders on Apple and Vulkan elsewhere: the
Metal source is in `recomp/runtime/d3d7.inc` and `touch.inc`, its GLSL twin in `recomp/runtime/shaders/`
(compiled to SPIR-V by the Android build), and a change to one needs the same change to the other.
`RECOMP_GPU_DEBUG=1` turns on SDL's GPU checks.

## Code style

Match the surrounding code. Comments explain why, not what; keep them for non-obvious constraints
and platform quirks.
