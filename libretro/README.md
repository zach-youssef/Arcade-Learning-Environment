# ALE as a libretro core

`ale_libretro.<dylib|so|dll>` is the Arcade Learning Environment as a
[libretro](https://docs.libretro.com/development/cores/developing-cores/) core. One
`retro_run` is one Atari 2600 frame through ALE's own `act()`, so the rewards, lives and game
over are ALE's, and a libretro host such as
[game-transformer-harness](https://github.com/zach-youssef/game-transformer-harness) can run the
ALE games beside its other cores. It lives on the `ale-core` branch of this fork, which is
ALE v0.12.1 without the bundled ROM, the ROM-downloading scripts and the upstream workflows
that fetch ROMs.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_PYTHON_LIB=OFF -DBUILD_CPP_LIB=ON \
  -DBUILD_LIBRETRO_CORE=ON -DBUILD_LIBRETRO_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure        # the unit test; needs no ROM
```

The core is `build/libretro/ale_libretro.<ext>`. It needs zlib and nothing from vcpkg. On
Windows, build with MinGW-w64 under MSYS2 (`-G "MSYS Makefiles" -DZLIB_USE_STATIC_LIBS=ON`) so
the DLL imports only system DLLs. Only the `retro_*` entry points are exported
(`exports.txt`, `exports.map`). `library_version` is `<ALE version> <commit>`, the commit
abbreviated to 7 characters when configured in a git checkout (`unknown` otherwise).

The unit test (`tests/test_ale_libretro.cpp`) checks the action map, the memory region, the
savestate envelope, option parsing and that loads fail cleanly with no ROM, a missing path and
a file whose MD5 is no supported game's. Set `ALE_LIBRETRO_TEST_ROM` to a supported ROM to
also play it: savestate determinism, reset, reloads and the grayscale option. CI
(`.github/workflows/libretro.yml`) has no ROM and never fetches one.

## Content

The content is an Atari 2600 ROM file (`.bin` or `.a26`) that ALE supports, loaded by path
(`need_fullpath`). The core checks its MD5 against ALE's game table first, since ALE's
`loadROM` exits the process for a missing or unknown ROM: a load of anything else fails with a
logged reason. This fork has no ROMs; bring your own (ale-py's wheel bundles them).

## Frames, input, audio

- Settings fixed at load so a frame is deterministic: `random_seed` 0,
  `repeat_action_probability` 0 (no sticky actions), `frame_skip` 1, no colour averaging, no
  episode frame cap, no truncation on a lost life.
- Video: 160x210 XRGB8888 at 60 fps (50 for PAL and SECAM games), aspect 4:3. ALE's colour
  palette for the game's TV format (as ALE's RGB screen) by default; `ale_gray` gives ALE's grayscale palette as r = g = b.
- Input: port 0 RetroPad. The d-pad and B (fire) map to ALE's 18 actions (`NOOP` 0 to
  `DOWNLEFTFIRE` 17); opposite directions held together cancel.
- Audio: silence at 48 kHz. ALE produces sound only as an observation whose state isn't in its
  savestates, so the core doesn't play it.
- `retro_reset` is ALE's `reset_game()` (its noops, soft reset, mode and starting actions) and
  zeroes the score.

## Options

| Key | Values | |
|---|---|---|
| `ale_mode` | `default`, `0`-`255` | ALE's `setMode`; a mode the game doesn't list fails the load |
| `ale_difficulty` | `default`, `0`-`3` | ALE's `setDifficulty`; likewise |
| `ale_gray` | `off`, `on` | grayscale palette |

`default` is the game's own default mode or difficulty. Options are read at load.

## Memory

`RETRO_MEMORY_SYSTEM_RAM` is the 2600's 128 bytes of RAM, read-only: it is ALE's copy, which
ALE refreshes every frame, so a write is lost at the next one. The memory map
(`SET_MEMORY_MAPS`, both descriptors `RETRO_MEMDESC_CONST`) has that RAM at `$80` and a synthetic region at `0x10000`, outside the 6507's
address space, with ALE's view of the game, little-endian:

| Offset | Type | Value |
|---|---|---|
| 0 | i32 | score: the sum of `act()`'s rewards since the reset (or load), signed (Pong, Skiing and others go negative), saturating at the i32 limits (no Atari game's score comes near them) |
| 8 | u32 | `lives()` (0 if negative) |
| 12 | u8 | 1 once `game_over()`, else 0 |
| 16 | u32 | `getEpisodeFrameNumber()` |
| 20 | u32 | `getFrameNumber()` since the load |
| 4-7, 13-15, 24-31 | | zero |

## Savestates

`retro_serialize` is ALE's `cloneSystemState()` (the system state with its RNG) serialized, in
an envelope (little-endian):

| Offset | Type | Value |
|---|---|---|
| 0 | 4 bytes | `"GALE"` |
| 4 | u32 | version, 2 |
| 8 | 32 bytes | the cartridge's MD5, lowercase hex |
| 40 | i64 | the score |
| 48 | u64 | 64-bit FNV-1a of the 48 bytes before it and the state |
| 56 | u32 | the state's length |
| 60 | | the state, then zeros up to `retro_serialize_size` |

`retro_serialize_size` is the state's size at load plus 256 bytes; ALE's state has a fixed
size per game, so it doesn't change. `retro_unserialize` refuses, with a logged reason and
before ALE reads anything, what isn't an envelope of this version, another cartridge's state
(ALE's own check comes too late: it reads on into the wrong game's state and then throws) and
a truncated or damaged one (the hash; it catches damage, not tampering). If ALE still fails
part-way through a restore, the core puts the state from before back, so a refused savestate
changes nothing; if that fails too, the game stays loaded, so the memory maps stay valid, but
does nothing (`retro_run` and `retro_reset` return at once, the savestate calls fail and
`retro_get_memory_*` return nothing) until it is unloaded. A restore replays the same frames
for the same input. No exception leaves an entry point: a failure is logged and the call
returns false (or does nothing).

## Licence

GPL-2.0, as ALE (`LICENSE.md`). `libretro.h` is libretro-common's (MIT), from commit
`ae22debd425c33fe355ac2e51d9a140d7e8b3fa6`.
