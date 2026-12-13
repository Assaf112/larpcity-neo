# LarpCity Neo

LarpCity Neo is an experimental C++ compatibility layer for Windows. Use your own game files. This repository includes no game content and has no affiliation with the game's developer or publisher.

## Test 10

[Download a FULL package for AMD or NVIDIA](https://github.com/larpcity/larpcity-neo/releases/tag/neo-t10). Both builds use the C++ renderer and shader translator. The loader, system services and launcher are C++ as well. Opus decoding and memory allocation use libopus and mimalloc. The Rust graphics backend is optional in the source tree and disabled in both packages.

The AMD build uses AMD thread placement, device checks and matching replacement shaders. The legacy Anti-Lag 2 integration is unavailable. Experimental shader optimizations remain off by default.

## Changes in Test 10

- Ray-tracing builds now check the available destination range before recording. A build that cannot fit is skipped and logged. Missing geometry is possible if this happens.
- AMD preserves integer clamp calls in one compute shader implicated in startup crashes. The shader stays enabled. Validation on Radeon hardware is pending.
- Pipeline preparation avoids repeated decoding. Worker crash reports distinguish cached work from fresh compilation. Storage and graphics lifetime fixes address premature resource reuse.
- Start with defaults. Leave asynchronous pipelines and fast streaming off when investigating visual problems or crashes. A changed shader may need recompilation.

### Credits
- [jfm1894](https://github.com/jfm1894) contributed GPU resource retention [#316](https://github.com/larpcity/larpcity-neo/pull/316), storage file ownership [#111](https://github.com/larpcity/larpcity-neo/pull/111), real-time storage scheduling [#95](https://github.com/larpcity/larpcity-neo/pull/95) and async callback lifetime [#119](https://github.com/larpcity/larpcity-neo/pull/119).
- [Logan1h](https://github.com/Logan1h) contributed worker scratch reuse and direct reads into transient mip buffers [#79](https://github.com/larpcity/larpcity-neo/pull/79). This build limits retained scratch to 1 MiB per buffer.
- [mariocjun](https://github.com/mariocjun) contributed slab placement lifetime and heap reference fixes [#309](https://github.com/larpcity/larpcity-neo/pull/309) and faster alias heap placement [#310](https://github.com/larpcity/larpcity-neo/pull/310). This build keeps reference placement by default and makes tighter packing optional.
- [jfm1894](https://github.com/larpcity/larpcity-neo/pull/314) contributed ray-tracing update checks and ordering in #314.
- DixonEurAnoos provided the original upstream destination-range patch, adapted here for the C++ recorder.
- [LiquidChrist](https://github.com/larpcity/larpcity-neo/issues/324#issuecomment-7662293328) isolated the AMD compute shader and tested the workaround in #324.

## Install

1. Check the ZIP against its matching SHA-256 file. Extract into a new folder separate from earlier installs and your game files.
2. Open `LarpNeo` and run `configure.cmd` to select your files.
3. Start `LarpNeo.exe` or use `series-x.cmd` or `series-s.cmd`. Initial shader compilation can take 30 minutes or longer. Loading cached pipelines on later starts also takes time.

Keep the original installation and saves. For regular releases see [LarpCity](https://github.com/larpcity/larp/releases).

## Build the native executables

Use an x64 Native Tools command prompt for Visual Studio 2022 with MSVC 14.44 or newer, a Windows SDK, CMake 3.28 or newer and Ninja. Run from the repository root. These configurations need no Cargo toolchain.

```bat
cmake -S . -B build/nvidia -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLARP_CPP_GPU=ON -DLARP_RUST_GPU=OFF -DNEO_RELEASE=ON -DNEO_TEST=10
cmake --build build/nvidia
ctest --test-dir build/nvidia --output-on-failure

cmake -S . -B build/amd -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLARP_CPP_GPU=ON -DLARP_RUST_GPU=OFF -DLARP_RUST_SRC=amd -DLARP_BUILD=neo-t10-amd -DNEO_RELEASE=ON -DNEO_TEST=10
cmake --build build/amd
ctest --test-dir build/amd --output-on-failure
```

The historical `LARP_RUST_SRC=amd` selector also selects native AMD placement when the Rust backend is disabled. Use the corresponding FULL ZIP for runtime libraries, launch scripts and shader replacements.

## Reporting issues

[Open a Neo issue](https://github.com/larpcity/larpcity-neo/issues) with the build, GPU, driver, CPU, settings and steps to reproduce. Review logs and crash reports for private information before attaching them.


## Licence and credits

LarpCity Neo is licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)), as LarpCity is. Notices for the third-party code in this tree are in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Neo is a port of LarpCity and owes everything to it and to its foundations: CNF's original `larp`, [VIctory](https://github.com/Marvisak/VIctory) by Marvisak and contributors, [Darner](https://github.com/tyr0nsur/Darner) and contributors, and every contributor listed in the [LarpCity credits](https://github.com/larpcity/larp#credits-contributors--license).
