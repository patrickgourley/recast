# Contributing to recast

Thanks for helping! Bug reports, fixes, new controls, new platforms and new games are all welcome.

## Ground rules

- **Never commit game files**, or anything derived from them: extracted data, recompiled output or
  built apps. `gamedata/` and `build/` are git-ignored; keep it that way. Everyone builds from their
  own copy of the game.
- **No copy-protection removal.** recast replaces a game's protected launcher with its own and only
  recompiles code that ships unprotected. If a game only exists as protected code, it's out of scope.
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

## Adding a game

1. Add `games/<id>/game.conf` (copy an existing one): title, the retail executable the launcher
   replaces, where settings live, and the DLLs to recompile.
2. Add `games/<id>/extract.sh`, which lays the game out from its disc (`games/disc.sh` mounts ISO
   and raw CD images).
3. Run `./build.sh <id> <disc>` and fix what's missing. The runtime stops with
   `unimplemented import DLL!Function` when a game calls a Windows function it doesn't provide yet;
   those live in `recomp/runtime/` (`runtime.cpp`, `gui.inc`, `sync.inc`, `winmm.inc`, `d3d7.inc`, ...).

## Code style

Match the surrounding code. Comments explain why, not what; keep them for non-obvious constraints
and platform quirks.
