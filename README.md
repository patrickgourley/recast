# recast

Run classic PC games natively on Apple Silicon Macs and iPad from their original files, starting
with **Harry Potter and the Chamber of Secrets (PC, 2002)**.

The main path statically recompiles the retail engine DLLs from x86 to C++ and runs them
natively on macOS and iPadOS, with Win32, DirectDraw/Direct3D 7 and OpenAL provided by a small
host runtime. No game files are included: you supply your own copy of the game. Builds bundle or
point at your game files, so share the code, not built apps.

An earlier path ported the game to [SurrealEngine](https://github.com/dpjudas/SurrealEngine), an
open-source UE1 reimplementation. `tools/fetch_surrealengine.sh` downloads it into
`third_party/SurrealEngine` at the commit used here (the main path only uses its bundled OpenAL
Soft). Our changes to it are in `patches/surrealengine.patch`, under SurrealEngine's zlib licence;
they are not sent upstream.

## Layout

```
tools/recomp/               x86 -> C++ recompiler, host runtime, macOS build and app packaging
tools/reflaunch/            launcher Game.exe (recompiled with the engine; also runs under Wine)
tools/ios/                  iPad build: dependencies, app bundle, touch-control art
tools/*.py                  UE1 package, animation and vtable inspection tools
third_party/SurrealEngine   SurrealEngine, downloaded by tools/fetch_surrealengine.sh
patches/                    our SurrealEngine changes (zlib licence, like SurrealEngine)
gamedata/                   your own extracted game files (gitignored)
build/                      build output (gitignored)
```

## Requirements

macOS on Apple Silicon with Xcode, plus Homebrew `llvm`, `lld`, `cmake`, `ninja`, `sdl3`,
`libvorbis` and `unshield`. The recompiler runs in a Python venv with `capstone` and `pillow`:

```
python3 -m venv build/recomp-venv && build/recomp-venv/bin/pip install capstone pillow
tools/fetch_surrealengine.sh
cmake -S third_party/SurrealEngine -B build/macos -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/macos    # the macOS build links the OpenAL Soft it builds
```

## Game data (HP2)

The retail disc keeps the game in InstallShield cabinets. To extract them, use
`brew install unshield` and run `unshield -D 0 x <disc>/setup/data1.cab`. Then lay
the components out as a UE1 install:

| Component | Destination |
| --- | --- |
| `Component_5` (+ `Component_6/*.int`, disc `setup/hgame.u` → `HGame.u`) | `System/` |
| `Component_2` (`*.unr`) | `Maps/` |
| `Component_3` (`*.ogg`) | `Music/` |
| `Component_4` (`*.utx`) | `Textures/` |
| `Component_13` (`AllDialog.uax`, English) | `Sounds/` |

The UK `Game.exe` (sha1 `3a43d9ec…`) is already recognised by SurrealEngine as HP2.

## Native build of the original engine (main path)

The original HP2 engine DLLs are statically recompiled from x86 to C and run
natively, so the game behaves exactly like the PC release.

```
tools/reflaunch/build.sh      # the launcher Game.exe (also used for the Wine reference)
tools/recomp/build.sh         # recompile the DLLs to C, build build/recomp/hp2native
tools/recomp/run.sh           # play: new game, or continue from save slot 0
tools/recomp/run.sh Adv1Willow.unr   # start a specific map
```

- `tools/recomp/x86recomp.py` turns each x86 function into C over an emulated register
  file and a flat 32-bit guest memory. It handles MSVC C++ exception frames (landing
  points) and Fire.dll's self-modifying code (patched operands are read at run time).
- Generated code is C++ compiled at -O2: flags are function locals computed only where a later
  instruction reads them (backward liveness per function), CPU state and guest memory are
  `__restrict`, and MSVC exception frames use host C++ exceptions (free until thrown).
  `tools/recomp/bench.sh` measures headless frame rate.
- `tools/recomp/runtime/` provides the loader, guest heap, dispatch and host versions of
  the imported Win32/MSVCRT functions: `gui.inc` (windows, messages, GDI), `host_sdl.inc`
  (SDL3 window and input), `audio.inc` (OpenAL Soft and libvorbisfile), `d3d7.inc`
  (DirectDraw 7 / Direct3D 7 on SDL3 GPU, i.e. Metal).
- Recompiled modules: Core, Engine, Render, Window, WinDrv, D3DDrv, SoftDrv, Fire, Editor,
  ALAudio. Fire, Editor and ALAudio are relocated because their preferred bases collide.
- The sandboxed "My Documents" (config and saves) is `build/recomp-docs/Harry Potter II`.
  Settings are written back on a normal quit; saves go through the game's own Save.tmp → slot rename.
- `tools/recomp/make_app.sh` builds `build/Harry Potter and the Chamber of Secrets.app` (bundled
  SDL3/OpenAL/Vorbis, ad-hoc signed, icon from Game.exe). It shares the game data and sandbox above;
  its log is `build/recomp-docs/hp2native.log`.
- Starts fullscreen (letterboxed 4:3, game gamma applied); ⌘F / ⌘Return toggles, `RECOMP_WINDOWED=1`
  starts windowed. Click to capture the mouse, ⌘ releases it, ⌘Q quits (twice forces it).
- `REFLAUNCH_EXEC=frame:command;...` runs console commands (e.g. `400:SaveGame 3`); `-LOADGAME=n` loads a slot.
- `RECOMP_HEADLESS=1`, `RECOMP_SHOT_DIR`/`RECOMP_SHOT_EVERY` (frame captures),
  `RECOMP_INPUT=frame:Key:press|release,...`, `RECOMP_FPS=1`, `REFLAUNCH_FIXEDSTEP`,
  `REFLAUNCH_TRACE=<path>` (actor state trace, as for the Wine reference).

`tools/reflaunch/run.sh` runs the same launcher under Wine as a reference, and
`tools/statediff.py` compares actor-state traces from two runs.

## iPad

```
tools/ios/build_deps.sh            # SDL3, OpenAL Soft, Ogg and Vorbis for device and Simulator (once)
tools/ios/make_controls.sh         # touch-control art, cut from the game's own pause menu
tools/ios/build_ios.sh device      # build/ios/HP2-unsigned.ipa (sign and install with Sideloadly)
tools/ios/build_ios.sh simulator   # build/ios/HP2-simulator.app
```

The game data goes inside the app bundle; settings, saves and the log (`hp2native.log`) are in the
app's Documents folder, visible in Files. The game runs at 1024x768 (4:3, the mode its menus and
fonts were made for), letterboxed.

Controls (`tools/recomp/runtime/touch.inc`, `input.inc`, `ios_pencil.mm`):

- **Touch:** a floating stick on the left moves Harry; dragging elsewhere turns the camera; tapping
  something casts at it (the camera swings onto the tapped point, then the spell goes off). Buttons
  cast straight ahead, jump, drink a potion, open the map and the menu; a skip button appears in
  cutscenes. In menus a tap clicks where it lands.
- **Apple Pencil:** works like a finger (never as the stick). Holding a squeeze (Pencil Pro) raises
  the wand facing ahead and letting go casts; drag while squeezing to aim. Double-tap casts at once.
  Hovering points in menus.
- **Game controller:** left stick moves, right stick turns, A jumps, X or right trigger casts,
  B drinks a potion, Y skips a cutscene, Menu opens the menu, View shows the map.
- **Keyboard and trackpad:** as on the PC.

The touch controls hide while a controller or keyboard is in use and come back with the next touch.
The launcher reports menu, cutscene, cursor and camera state to the runtime each frame
(`tools/reflaunch/refbridge.h`), which is how taps steer the menu cursor and aim spells.

## SurrealEngine build (earlier path)

Fetch SurrealEngine with our changes applied first: `tools/fetch_surrealengine.sh --patch`.

```
cmake --build build/macos
build/macos/SurrealEngine.app/Contents/MacOS/SurrealEngine --direct gamedata/hp2
```

`--direct` is ours: it skips the launcher, streams the engine log to stderr, and
prints exceptions instead of opening an error window.

Debug switches: `UE1PAD_TRACE_PROPS=1` traces default-property tags, and
`UE1PAD_TRACE_FUNC=<name>` dumps the bytecode token stream of one function.

## HP2 format differences found so far (all fixed in the patch)

All packages are version 79, licensee 0, and the embedded UnrealScript source is
present, so bytes can be matched against source.

1. **Static arrays inside structs.** Struct defaults serialise every element of a
   fixed-size array member, but SurrealEngine read only element 0. This is a generic
   bug; HP2 hits it in `cHeadLookAnimChannel.AnimTable`.
2. **Bytecode tokens.** HP2 inserts one opcode at `0x38`, shifting UT99 tokens
   `0x38–0x45` (GlobalFunction … FloatToBool) up by one into the unused `0x46`
   slot. Tokens from `0x47` on are unchanged. They are remapped at load time. The
   meaning of raw `0x38` is still unknown; the loader throws if it ever appears.
   HP1's `DynArrayToInt` (`0x37`) also applies to HP2.
3. **Sound objects.** After `Format`, HP2 stores a 24-byte header (flags, duration,
   samples, bits, channels, rate). 812 of the 1114 sounds in `HPSounds.u` are
   **EA-XA ADPCM** ("XA"): mono, 15-byte frames of 28 4-bit samples (no raw-PCM `0xEE`
   frames occur), decoded high nibble first as vgmstream does. Low-first drifts speech
   into clipping; confirmed by listening.
4. **No `IpDrv`.** Optional packages (IpDrv, RMusicPlayer) may now be absent.

5. **Skeletal animation.** `SkeletalMesh` loads as-is (UT 436 layout). `Animation`
   is HP2-specific and validated byte-exact on all 368 animations in HPModels/HProps
   (`tools/hp2anim.py`):
   - Ref bones, then moves (root speed, track time, start bone, flags, bone indices,
     tracks). Each track holds only key counts (rot, pos, time) plus a position scale
     and a time step (1/30).
   - Then `AnimSeqs` (name, group, start, frames, notifies, rate).
   - Then three shared key pools: rotations (3×int16), positions (3×int16),
     times (uint8 frame deltas).
   - **Rotation components are stored as asin(q) in Unreal angle units**:
     q = sin(raw·π/65536), with w = +√(1−|xyz|²). This was confirmed on bones that
     never move, which match the bind pose to 4 decimals.
   - Positions = raw/32767 × track scale. Tracks map to mesh bones by name.
   - Bones use the conjugate quaternion convention. The reference-pose skinning check
     (`UE1PAD_SKELETAL_CHECK=1`) reproduces `Points` to 0.001 units.

## How HP2 starts

The retail main menu (New Game / Load Game / Options) is **native Win32 code in
`Game.exe`** (`IDDIALOG_FrontEndPage*` in `Startup.int`, with art in cabinet
`Component_1`). It starts the engine with `PrivetDr.unr` for a new game or
`-LOADGAME=N` to load `SaveN.usa`. The in-engine `FEBook` is the pause menu, and its
`FEMainPage` is a developer level-select. The port needs its own front end that
passes those same arguments:

```
build/macos/SurrealEngine.app/Contents/MacOS/SurrealEngine --direct --url=PrivetDr.unr gamedata/hp2
```

## Debugging aids (SurrealEngine path only)

- `--direct`: no launcher; log to stderr; exceptions printed.
- `UE1PAD_SHOT_FRAMES=10,40 UE1PAD_SHOT_DIR=shots`: write those frames as BMP files
  (`sips -s format png` converts them). This works without Screen Recording permission.
- `UE1PAD_DUMP_CLASS=HGame.FEBook,HGame.*`: decompile classes (functions, states and
  jump targets) to stdout. `HGame.u` ships with its source stripped, so this is how to
  read HP2's game code.
- `UE1PAD_TRACE_PROPS=1` and `UE1PAD_TRACE_FUNC=<name>`: trace property and bytecode
  loading.
- `tools/hp_natives.py`: lists every native declaration from embedded source.
- `tools/ue1props.py`: prints tagged properties of exports (handles state frames, vectors).
- `tools/runfor SECONDS cmd...`: hard-kills the engine after a timeout (its crash handler
  swallows SIGALRM).
- `UE1PAD_HEADLESS=1`: render without presenting (fast tests with the display asleep or locked).
- `UE1PAD_HP2_DEBUG=1`: sets `Version.bDebugEnabled` so HP2 logs its cutscene traces (`CutLog`).
- `UE1PAD_TRACE_CALLS=Func,Class.Func,Class.*`: logs script calls (with state name).
- `UE1PAD_INPUT=frame:Key:press|release,...`: scripted key events for headless tests (key names as in User.ini;
  `frame:MouseX:-40` moves the mouse).
- `UE1PAD_DUMP_ACTOR=<name part>`: prints every property of matching actors after the map loads.
- `UE1PAD_FIND_PROP=<property>`: lists actors where that property is set (e.g. `eVulnerableToSpell`).
- `UE1PAD_TRACE_VIEW=1`: logs the view actor, location and rotation every second. Add
  `UE1PAD_TRACE_MESH=<mesh name part>` to list matching mesh actors (anim, state, owner).
- `UE1PAD_TRACE_SURFACES=<texture name part>`: logs BSP surfaces near surfaces using that texture.

Headless runs reach about 130 fps on an M1.

## Status of the SurrealEngine path

- [x] Engine builds natively on Apple Silicon macOS (Vulkan via MoltenVK)
- [x] All HP2 packages load; EA-XA sounds decode; Ogg music plays via HP2's
  `PlayMusic` natives
- [x] HP2-only natives registered (`Native/NHarryPotter2.cpp`); HP1's shared natives
  enabled for HP2; `CreateAnimChannel` uses HP2's 5-argument signature
- [x] Fixed: `AddPawn` double-insert loop, `Package.Group.Name` lookups in
  `DynamicLoadObject`, runaway scripts now abort with a location
- [x] `startup.unr` and `PrivetDr.unr` render (BSP, textures, lighting, skybox, HUD)
- [x] Skeletal meshes render with CPU skinning (`Render/SkeletalPose.cpp`); HP2
  animations decode and play through the standard `PlayAnim`/`LoopAnim` state;
  `BoneNumber`/`BoneName`/`BonePos`/`BoneRot` are real
- [x] Animation channels (`CreateAnimChannel`): each channel is a hidden child actor playing its owner's
  animations on the bone subtree under its root bone (upper body, head look, eye blink, brows). An
  `AT_Replace` animation on the owner switches off channels without `bAnimNotReplaceable`; `AT_Combine`
  leaves them layered. Sequence changes tween over the requested tween time
- [ ] Sub-bone animations on the actor itself (`PlayAnim(..., AT_Combine, Bone)` from cutscenes) play on the
  whole skeleton
- [x] Cutscenes run: scripts load from `System/Cutscenes\*.int` (case/backslash-insensitive
  lookup), case-insensitive string `==`/`switch` (UE1 `appStricmp` semantics), game-state
  screening (`Engine::ScreenActorsByGameState`, reimplementing HP2's native
  `ULevelBase::ScreenActorsByGameState`), the placed Harry is possessed instead of a duplicate being
  spawned, and HP2 spline interpolation (`TickInterpolatingHarryPotter2`: Bezier segments from
  `StartControlPoint`/`EndControlPoint`, validated against stored `PathDist`) drives cutscene cameras
- [ ] Cutscene polish: some shots look wrong (Harry's outfit/position inside the bedroom); facial
  animation, tweening
- [x] Sound: HP2 stores audio device volumes as 0-1 fractions (ini and `get/set ini:` from the
  options page); music handles are tracked so stopping an old song does not cut the current one
- [x] Skeletal meshes stand on the floor (HP2 meshes have their base at z=0; drawn at the bottom of
  the collision cylinder); root bone uses the same quaternion convention as the others
- [x] UI drawn into a centred 4:3 canvas on wide screens (HP UI scales by width from 640x480)
- [x] Crash fixes: null hit actor and null zones in falling physics
- [x] BSP surfaces seen from behind are skipped unless two-sided (as in UE1). The black box behind the title
  logo was the back face of the slab it is painted on
- [x] Letterbox bars, fades and black screens (solid-colour tiles spanning the 4:3 canvas) cover the full width
- [x] Player pawn turns through DesiredRotation in HP2 (cutscene turn-to/walk-to no longer glide)
- [x] `Game.ini`/`User.ini` are created from `Default.ini`/`DefUser.ini` on first run
- [x] The opening plays through on its own: Privet Drive intro (3 parts), Flying Ford cutscene, then
  `Adv1Willow` (first playable level). Travel properties (`CurrentGameState`, inventory) carry over to the
  placed Harry; quoted strings round-trip through travel data; struct properties import at the right offsets
- [x] HP2 console commands: `SETVOLUMES` (options sliders), `IsFullscreen`, `MLOD`, `SavePActors` (persistent
  characters keep location/state when a level is re-entered; not yet saved to disk)
- [x] Fixed a crash when a looping Ogg song wrapped around (decoder frame pointer kept after reopening)
- [ ] Cutscene skip shows a black screen and mutes sound effects; needs confirming in play
- [x] Skeletal meshes are mirrored across Y when drawn: HP2 stores them in 3ds Max's right-handed space
  (`R Hand`, `eye_rt` at -Y). Bone positions and attachments use the same mirror
- [x] `Pawn.WeaponLoc/WeaponRot` follow the `WeaponRight` bone every tick; the wand (`ThirdPersonMesh`) is drawn
  there unless `Weapon.bHidden`; `AttachToOwner(Bone)` (PHYS_Trailer + `AnimBone`) follows the owner's bone
- [x] Input fixes: key binding sub-commands are trimmed and aliases are case-insensitive (`LeftMouse=AltFire | ...`
  never matched the AltFire alias), held buttons write `byte` input properties correctly, and `Canvas.DrawActor`
  no longer leaves the drawn actor hidden (it hid the wand)
- [x] Ledge grabbing: falling into a wall below a reachable ledge (`MaxMountHeight`, room on top) fires
  HP2's native `Mount(Delta)` event (`UActor::TryLedgeMount`; `UE1PAD_TRACE_MOUNT=1` logs candidates)
- [x] Unknown sequence names hold the first frame of the mesh's first sequence (the Willow plays 'Idle',
  which it lacks, and looped its branch-whip animation)
- [ ] Spell casting: aiming works; locking onto targets (SpellCursor traces) still to verify
- [ ] ParticleFX natives (spell cursor, dust, sparkles), lip sync
- [ ] Our own front end: New Game → `PrivetDr.unr`, Load → `-LOADGAME=N`
- [ ] iOS target: UIKit window and input backend in SurrealWidgets, iOS MoltenVK,
  app bundle, game-data import, touch controls

## Licence

MIT (see `LICENSE`), except `patches/surrealengine.patch`, which modifies SurrealEngine and is under
its zlib licence. Harry Potter games and their files belong to their publishers and are not part
of this project.
