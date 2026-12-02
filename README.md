# recast

Classic PC games running natively on Apple Silicon Macs and iPad, recompiled from their original
x86 files. First up: **Harry Potter and the Chamber of Secrets** (PC, 2002).

No game files are included; you need your own copy. Builds contain your game files, so share the
code, not the builds.

## How it works

`tools/recomp/x86recomp.py` translates the game's engine DLLs from x86 to C++, and a small runtime
(`tools/recomp/runtime/`) stands in for Windows: Win32, Direct3D 7 on Metal (via SDL3) and OpenAL.
The result runs the original engine code, so the game plays exactly like the PC release.

## Setup

Needs an Apple Silicon Mac with Xcode and Homebrew `llvm lld cmake ninja sdl3 libvorbis unshield`.

```
python3 -m venv build/recomp-venv && build/recomp-venv/bin/pip install capstone pillow
tools/fetch_surrealengine.sh       # provides OpenAL Soft
cmake -S third_party/SurrealEngine -B build/macos -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/macos
```

Extract the game from the disc with `unshield -D 0 x <disc>/setup/data1.cab`, then lay it out in
`gamedata/hp2`:

| From | To |
| --- | --- |
| `Component_5`, `Component_6/*.int`, disc `setup/hgame.u` (as `HGame.u`) | `System/` |
| `Component_2` | `Maps/` |
| `Component_3` | `Music/` |
| `Component_4` | `Textures/` |
| `Component_13` | `Sounds/` |

## Mac

```
tools/reflaunch/build.sh       # launcher
tools/recomp/build.sh          # recompile and build
tools/recomp/run.sh            # play
tools/recomp/make_app.sh       # optional: build a .app
```

## iPad

```
tools/ios/build_deps.sh        # once
tools/ios/make_controls.sh     # touch-control art, taken from the game's menus
tools/ios/build_ios.sh device  # build/ios/HP2-unsigned.ipa, install with Sideloadly
```

Controls:

- **Touch:** left stick moves, drag to look, tap something to cast at it, plus on-screen buttons.
- **Apple Pencil:** works like a finger. Squeeze and hold to aim, release to cast.
- **Game controller** and **keyboard/trackpad** also work.

## Licence

MIT, except `patches/`, which is under SurrealEngine's zlib licence. Harry Potter and its game files
belong to their publishers.
