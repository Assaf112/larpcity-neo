# LarpCity Neo

LarpCity Neo is an experimental C++ compatibility layer for Windows. Use your own game files. This repository includes no game content and has no affiliation with the game's developer or publisher.

## Development since Test 10

`main` contains work in progress. The [Test 10 downloads](https://github.com/larpcity/larpcity-neo/releases/tag/neo-t10) still correspond to the [Test 10 source](https://github.com/larpcity/larpcity-neo/tree/neo-t10). The changes below have source checks only. The combined revision still needs a Windows build and hardware testing.

- **Controls.** Neo uses the [keyboard and mouse layout](config/controls.ini) when it finds no user file. To customize it, copy the template to the launcher folder as `controls.ini`. Preserve your existing file. F10 shows which settings are active. The update covers driving, flight, menus, short presses and mouse drags.
- **Pipeline preparation.** [Optional history reuse](tools/pipeline_seed.md) can prepare related mesh states before first use. It can add startup work and still miss a state. The default settings leave prediction off.
- **Rendering.** Changes cover resource lifetimes, texture bounds, shader translation, cache writes and ordering across queues. The AMD path adds bounds checks for fog tiles. Radeon stability remains under investigation.
- **Diagnostics.** [Pass timing](tools/neo_pass_report.py) and [memory reports](tools/neo_perf_report.py) help separate startup memory pressure from time spent on the GPU.

### Contributors to this update

The following pull requests supplied fixes, tests or ideas adapted for Neo. Some entries cover only part of the proposal. For example, #309 and #310 extend earlier tests, #331 contributes the remap fix, and #341 contributes compiler lookups.

| Contributor | Work included | Pull requests |
| --- | --- | --- |
| [al-elessar](https://github.com/al-elessar) | Crash reports, help text, controls lookup, startup settings and NVIDIA profile checks | [#114](https://github.com/larpcity/larpcity-neo/pull/114) [#115](https://github.com/larpcity/larpcity-neo/pull/115) [#132](https://github.com/larpcity/larpcity-neo/pull/132) [#208](https://github.com/larpcity/larpcity-neo/pull/208) [#209](https://github.com/larpcity/larpcity-neo/pull/209) [#268](https://github.com/larpcity/larpcity-neo/pull/268) |
| [DuckCaller](https://github.com/DuckCaller) | MSVC compatibility in the shader comparison tool | [#29](https://github.com/larpcity/larpcity-neo/pull/29) |
| [Habluer](https://github.com/Habluer) | UTF-8 switch values and Windows paths | [#306](https://github.com/larpcity/larpcity-neo/pull/306) |
| [jfm1894](https://github.com/jfm1894) | Cache writes, input, adapter checks, ray tracing, texture copies and barriers | [#94](https://github.com/larpcity/larpcity-neo/pull/94) [#97](https://github.com/larpcity/larpcity-neo/pull/97) [#123](https://github.com/larpcity/larpcity-neo/pull/123) [#284](https://github.com/larpcity/larpcity-neo/pull/284) [#285](https://github.com/larpcity/larpcity-neo/pull/285) [#286](https://github.com/larpcity/larpcity-neo/pull/286) [#287](https://github.com/larpcity/larpcity-neo/pull/287) [#288](https://github.com/larpcity/larpcity-neo/pull/288) [#289](https://github.com/larpcity/larpcity-neo/pull/289) [#291](https://github.com/larpcity/larpcity-neo/pull/291) [#295](https://github.com/larpcity/larpcity-neo/pull/295) [#315](https://github.com/larpcity/larpcity-neo/pull/315) [#317](https://github.com/larpcity/larpcity-neo/pull/317) [#322](https://github.com/larpcity/larpcity-neo/pull/322) [#330](https://github.com/larpcity/larpcity-neo/pull/330) |
| [leixner](https://github.com/leixner) | Texture layout, GPU resource lifetimes, queue ordering and optional ray-tracing counters | [#201](https://github.com/larpcity/larpcity-neo/pull/201) [#206](https://github.com/larpcity/larpcity-neo/pull/206) [#210](https://github.com/larpcity/larpcity-neo/pull/210) [#223](https://github.com/larpcity/larpcity-neo/pull/223) [#252](https://github.com/larpcity/larpcity-neo/pull/252) [#254](https://github.com/larpcity/larpcity-neo/pull/254) [#256](https://github.com/larpcity/larpcity-neo/pull/256) [#258](https://github.com/larpcity/larpcity-neo/pull/258) [#260](https://github.com/larpcity/larpcity-neo/pull/260) [#270](https://github.com/larpcity/larpcity-neo/pull/270) [#271](https://github.com/larpcity/larpcity-neo/pull/271) [#272](https://github.com/larpcity/larpcity-neo/pull/272) [#276](https://github.com/larpcity/larpcity-neo/pull/276) [#277](https://github.com/larpcity/larpcity-neo/pull/277) |
| [mariocjun](https://github.com/mariocjun) | Shader and texture lookups, remap ordering, allocation checks and regression tests | [#309](https://github.com/larpcity/larpcity-neo/pull/309) [#310](https://github.com/larpcity/larpcity-neo/pull/310) [#327](https://github.com/larpcity/larpcity-neo/pull/327) [#328](https://github.com/larpcity/larpcity-neo/pull/328) [#331](https://github.com/larpcity/larpcity-neo/pull/331) [#343](https://github.com/larpcity/larpcity-neo/pull/343) [#345](https://github.com/larpcity/larpcity-neo/pull/345) [#346](https://github.com/larpcity/larpcity-neo/pull/346) |
| [starmrgamer123-hub](https://github.com/starmrgamer123-hub) | AMD fog bounds, inline ray queries and shader compiler lookups | [#339](https://github.com/larpcity/larpcity-neo/pull/339) [#341](https://github.com/larpcity/larpcity-neo/pull/341) |

Thanks to [geektechniquestudios](https://github.com/geektechniquestudios) for the [upstream fog tile bounds check](https://github.com/larpcity/larp/pull/2998) adapted in #339.

## Test 10 downloads

[Download a FULL package for AMD or NVIDIA](https://github.com/larpcity/larpcity-neo/releases/tag/neo-t10). Both builds use the C++ renderer and shader translator. The loader, system services and launcher are C++ as well. Opus decoding and memory allocation use libopus and mimalloc. The Rust graphics backend is optional in the source tree and disabled in both packages.

The AMD build uses AMD thread placement, device checks and matching replacement shaders. The legacy Anti-Lag 2 integration is unavailable. Experimental shader optimizations remain off by default.

### Changes in Test 10

- Ray-tracing builds now check the available destination range before recording. A build that cannot fit is skipped and logged. Missing geometry is possible if this happens.
- AMD preserves integer clamp calls in one compute shader implicated in startup crashes. The shader stays enabled. Validation on Radeon hardware is pending.
- Pipeline preparation avoids repeated decoding. Worker crash reports distinguish cached work from fresh compilation. Storage and graphics lifetime fixes address premature resource reuse.
- Start with defaults. Leave asynchronous pipelines and fast streaming off when investigating visual problems or crashes. A changed shader may need recompilation.

### Test 10 credits
- [jfm1894](https://github.com/jfm1894) contributed GPU resource retention [#316](https://github.com/larpcity/larpcity-neo/pull/316), storage file ownership [#111](https://github.com/larpcity/larpcity-neo/pull/111), real-time storage scheduling [#95](https://github.com/larpcity/larpcity-neo/pull/95) and async callback lifetime [#119](https://github.com/larpcity/larpcity-neo/pull/119).
- [Logan1h](https://github.com/Logan1h) contributed worker scratch reuse and direct reads into transient mip buffers [#79](https://github.com/larpcity/larpcity-neo/pull/79). This build limits retained scratch to 1 MiB per buffer.
- [mariocjun](https://github.com/mariocjun) contributed slab placement lifetime and heap reference fixes [#309](https://github.com/larpcity/larpcity-neo/pull/309) and faster alias heap placement [#310](https://github.com/larpcity/larpcity-neo/pull/310). This build keeps reference placement by default and makes tighter packing optional.
- [jfm1894](https://github.com/larpcity/larpcity-neo/pull/314) contributed ray-tracing update checks and ordering in #314.
- DixonEurAnoos provided the original upstream destination-range patch, adapted here for the C++ recorder.
- [LiquidChrist](https://github.com/larpcity/larpcity-neo/issues/324#issuecomment-7662293328) isolated the AMD compute shader and tested the workaround in #324.

### Install Test 10

1. Check the ZIP against its matching SHA-256 file. Extract into a new folder separate from earlier installs and your game files.
2. Open `LarpNeo` and run `configure.cmd` to select your files.
3. Start `LarpNeo.exe` or use `series-x.cmd` or `series-s.cmd`. Initial shader compilation can take 30 minutes or longer. Loading cached pipelines on later starts also takes time.

Keep the original installation and saves. For regular releases see [LarpCity](https://github.com/larpcity/larp/releases).

## Build the development source

Use an x64 Native Tools command prompt for Visual Studio 2022 with MSVC 14.44 or newer, a Windows SDK, CMake 3.28 or newer and Ninja. Run from the repository root. The native presets and the commands below use C++ and need no Cargo toolchain. Choose the section for your adapter. Use a separate build directory for each configuration.

### NVIDIA

```bat
cmake -S . -B build/nvidia -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLARP_CPP_GPU=ON -DLARP_RUST_GPU=OFF -DNEO_RELEASE=OFF
cmake --build build/nvidia
ctest --test-dir build/nvidia --output-on-failure
```

### AMD

```bat
cmake -S . -B build/amd -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLARP_CPP_GPU=ON -DLARP_RUST_GPU=OFF -DLARP_RUST_SRC=amd -DNEO_RELEASE=OFF
cmake --build build/amd
ctest --test-dir build/amd --output-on-failure
```

The historical `LARP_RUST_SRC=amd` selector also selects native AMD placement when the Rust backend is disabled. Use the corresponding FULL ZIP for runtime libraries, launch scripts and shader replacements.

## Reporting issues

[Open a Neo issue](https://github.com/larpcity/larpcity-neo/issues) with the build, GPU, driver, CPU, settings and steps to reproduce. Review logs and crash reports for private information before attaching them.

## Licence and credits

LarpCity Neo is licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)), as LarpCity is. Notices for the third-party code in this tree are in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Neo is a port of LarpCity and owes everything to it and to its foundations: CNF's original `larp`, [VIctory](https://github.com/Marvisak/VIctory) by Marvisak and contributors, [Darner](https://github.com/tyr0nsur/Darner) and contributors, and every contributor listed in the [LarpCity credits](https://github.com/larpcity/larp#credits-contributors--license).
