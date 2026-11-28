# PSP port

Target: PSP-2000 and later (64 MB RAM, 333 MHz); PSP-1000 is out of scope. Tested on a PSP Go
(internal storage, `ef0:`) and in PPSSPP.

## Building

GitHub Actions builds every push to `psp-port` / `psp-cleanup` (`.github/workflows/psp-build.yml`,
pspdev container) and publishes `OptiCraft-PSP.zip` as the prerelease **psp-latest**. Locally, with
pspdev installed:

    cmake --preset psp-release && cmake --build --preset psp-release

Output: `bin/psp/OptiCraft-PSP.zip` (extract at the Memory Stick root). `assets.pak` is not in the
repository; it stays on the console next to `EBOOT.PBP`. `PSP_APP=BRINGUP` / `DATACHECK` build the two
hardware test programs in `src/psp/tools`.

## How it is put together

The PSP game is the engine's low-end desktop profile (`PC_LEGACY_BUILD`, tuning in
`src/pc/tuning/PcLegacyTuning.h`, PSP values under `#ifdef PSP_PLATFORM`) with the SDL/OpenGL layers
replaced:

| Part | File |
|---|---|
| Entry point, crash/terminate handlers | `src/psp/main_psp.cpp` |
| boot.log, breadcrumbs, hang watchdog | `src/psp/system/PspSystem.cpp` |
| GE device: frame list, vertex arena, 30 fps pacing, OSK | `src/psp/render/PspGuDevice.cpp` |
| OpenGL-1.x-style API on sceGu (state cache, display lists, textures) | `src/platform/RenderAPI_GU_PSP.cpp` |
| Vertex packing with CPU lightmap | `src/psp/render/PspVertexPack.cpp` |
| Controls (mapper is hardware-free, host-tested) | `src/psp/input/` |
| Sound: mixer thread + music reader thread on sceAudio | `src/platform/audio/SoundManager_PSP.cpp` |
| Saves in `PSP/SAVEDATA/OPTICRAFT`, region files through sceIo | `src/platform/storage/StorageBackend_PSP.cpp`, `RegionFileStream.h` |
| PC world generator (`OptiCraft --pregen`) | `src/pc/world/WorldPregen.cpp`, `scripts/psp-worldgen/` |

Host tests (plain g++): `tests/PspControlsTests.cpp`, `tests/PspFramePacerTests.cpp`,
`tests/PspRenderTests.cpp`.

## Facts measured on hardware

- Heap with `MEMSIZE=1`: about 50 MB.
- `double` is ~57x slower than `float` (no double FPU): hot paths are float-only.
- Memory Stick: write 4.7 MB/s, read 1.3 MB/s, and every open/append/close costs tens of ms. Nothing
  is written while playing except the buffered boot.log (one write a minute at most).
- The GE starts drawing as soon as a primitive is issued (GU_DIRECT), so vertex memory must be written
  out of the data cache before each draw, and anything the frame points at must stay alive until
  `sceGuSync`.
- The toolchain's `std::fstream` cannot seek, and its pthread layer is unreliable: file access that
  seeks goes through sceIo, threads are native PSP threads, chunk saves run inline.
- Only about ten files can be open at once on the Memory Stick driver: the region file cache is
  capped at 4.

## Decisions

- 30 fps target (every 2nd vblank, `PspFramePacer`). A frame that misses its slot is shown as soon as
  it is drawn (`lateflip`, render.ini) rather than at the next vblank.
- Render distance 2 chunks (5x5), 16 live mobs, no autosave, no mipmaps, no title-screen music.
- GUI quads are drawn as plain triangle lists with a texture-cache flush (indexed GUI draws lost
  triangles on real hardware); world geometry is indexed and drawn straight from its mesh memory.
- Controls: nub moves, face buttons look, R break, L place, deadzone 25% (see INSTALL_GAME.txt).

## Diagnostics

`boot.log` next to the EBOOT: boot steps, one `status:` line a minute (fps, heap, frame arena),
`CRASH` / `HANG` / `OUT OF MEMORY` / `TERMINATE` reports with the last breadcrumbs. A crash address
maps to a function with `psp-addr2line -e OptiCraft.unstripped.elf <epc>` (the ELF is a build
artifact). `render.ini` switches are listed in `src/psp/render/PspGuDevice.h`. L+R+SELECT saves a
screenshot (`shotNN.bmp`).

## Credits

The PSP port was written by Claude (Anthropic) at the request of the repository owner, who directed
the work and tested every build on a real PSP Go: Claude Sonnet 5.5 and Claude Opus 5.5 for
test1-test111, Claude Fable 5.2 from test112. OptiCraft Heritage Edition itself is by OptiJuegos.
