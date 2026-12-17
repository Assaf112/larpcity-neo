# Performance findings and ruled-out experiments

Living document for measured CPU and GPU optimization findings on LarpCity Neo.
Companion to `design/PERF-ROADMAP.md`, `design/PERF-RESEARCH.md`, and `design/GRAPHICS-GAPS.md`.

**Purpose:** Record measured wins, dead ends, and open targets in one place inside the repository
so contributors and agents can check prior measurements before implementing an optimization, and
append results from additional GPUs, drivers, and CPUs via PR.

**Rules for entries in this file:**
- Report **measured numbers only** (from `play.log`, benchmark JSONs, WPR/Tracy traces, or
  offline DXIL/micro-probe tools). Clearly mark anything that is an estimate or offline-only count.
- Never include local machine paths, personal data, or title/franchise names.
- Record the exact hardware, driver, resolution/upscaler, commit/PR, switches, cache state, and
  error/dropped-draw counts beside every measurement.
- Keep results from different routes, builds, or draw-count bands separate.

---

## 1. Reference profile (Ryzen 7 5700X 8C/16T + RTX 3070 8 GB, 2026-12-16/17)

- **Setup:** NVIDIA GeForce RTX 3070 8 GB (driver `32.0.16.2114`, `WaveLaneCountMax=32`,
  `GPU_UPLOAD` supported), Ryzen 7 5700X (8C/16T), `graphics_mode=low`, `1920x1080` output,
  DLSS Performance (`960x544 → 1920x1080`, Preset M), frame generation off.
- **Workload:** 7-stop deterministic tour with `LARP_SUBMIT_AHEAD=1 LARP_ASYNC_SIGNAL=1 LARP_CARD_TIMES=1`,
  warm caches, `upstream/main` (`5a1b4058`–`57662dfd` era).

### CPU breakdown (5 s WPR trace, 1 kHz sampling, profiler stack walk excluded)

Game-stack threads use **5.67 cores** total:
- **2.55 cores:** title's own native x64 code (flat profile; hottest single address is `0.02 core`, no spin loop).
- **3.00 cores:** Neo code called by the title:
  - Command-list recording: **~2.0 cores** (`execute_indirect` 1.17, `dispatch` 0.47; `draw::bind` 1.50 inclusive, of which `table_lists → stage_lists → stand` is 0.91 and `list_entry_with_record` is 0.37).
  - D3D12 driver under Neo: **0.61 cores** (spread across ~9 sites of `0.04–0.08 core` each).
  - Heap write tracking (`heapfeed::written`): **0.27 cores** (`0.25` waiting on global `g_feed_mu` before `#96`).
  - Audio HLE: **0.17 cores** (`opus_decode` 0.10, scalar reverb convolution `0.07`).
  - Descriptor creation (`create_placed_srv`, `copy_simple`, `create_cbv`): **0.16 cores**.
  - Submission (`queue::execute`): **0.12 cores**.
  - Texture unlock hook (`tex_unlocking`): **0.08 cores**.
- Across the entire GPU layer, heap allocation/freeing is `0.12 core`, `memcpy`/`memcmp` is `0.06 core`,
  and locks outside `heapfeed::written` are `~0.08 core`.

### GPU breakdown (3 baseline tours, 13,587 in-world frames, `41.76 ms/frame` / `24.22 fps`)

| Component | ms / frame | Share | Notes |
|---|---:|---:|---|
| **Active graphics queue work** | **30.16** | **72.2%** | `27.38–35.57 ms` across stops (76–83% of frame at 4 of 7 stops) |
| — Game shaders (draws + compute) | ~27.11 | 64.9% | Flat tail: top 25 pipelines = `10.84 ms`; 18/20 top shaders are translated GFX10 → DXIL; mesh + pixel dominate |
| — `layer: DLSS upscaling` | 1.68 | 4.0% | `960x544 → 1080p`, Preset M (transformer model on Ampere) |
| — Other layer GPU passes combined | 1.37 | 3.3% | `rt builds` 0.76, `depth twins` 0.17, `copies back` 0.16, `list start` 0.13, `mip copies` 0.10, `tex uploads` 0.06 |
| **Active compute queue work** | **0.00** | **0.0%** | 8 recording threads patch title async compute off (`apps/larp/subrender.cpp`: 12 context track slots limit) |
| **Between-list GPU idle gaps** | **11.50** | **27.5%** | |
| — `a submission not yet sent` (CPU gap) | 8.64 | 20.7% | `4.50 ms` (`middleofnowhere`) to `15.57 ms` (`busydowntown`) |
| — `a submission sent and not begun` | 2.00 | 4.8% | **`1.91 ms` (95%) is `behind a wait for the copy queue`** (`~36.1 MB/frame`, `25.8` copy lists/frame, `24.9/25.8` unfinished) |
| — `lists of one submission` | 0.86 | 2.0% | `161.5` intra-submission list boundaries/frame |
| *(Instrumentation subset: timestamp read-backs)* | *(0.84)* | *(2.0%)* | *`LARP_CARD_TIMES=1` overhead only; zero in normal play* |

---

## 2. Ruled-out experiments (do not repeat without a fundamentally different design)

All entries below were built, validated (`larp_unit` + `refdiff`), and A/B measured on the reference setup
(0 errors, 0 dropped draws in counted on-runs):

| Experiment | Measured result | Why it did not pay off |
|---|---|---|
| **Split recording / recording behind** (8 helper threads, 64-draw chunks, join at submit) | `24.55 off vs 24.81 on` (+1.0%, within ~0.8 fps noise; 2 A/B pairs) | CPU is already saturated (`5.67` game+Neo cores on 8C/16T); helpers steal the same cores and add queueing/context-switch overhead. |
| **Content-keyed table-list reuse** | `9.5%` hit rate (`2.9%` of resolved entries) | Constants and per-frame descriptor records change on almost every draw; unchanged heaps/roots/standing lists are already skipped. |
| **Per-list entry-level resolve cache** | `43.7%` cacheable repeats, but only `13.0%` of resolve time (`≤0.05 core`) | Existing `Seen` state already makes repeated resolves cheap (`138 ns` vs `462 ns` avg). |
| **Cross-frame draw & command-list reuse** (4-frame window, 13-part key) | Bound repeats `0.1%` (`0.004 core`); content repeats `4.9%` (`≤0.08 core`); whole lists `0.1%` of draws | Title allocates fresh transient descriptor tables and per-frame placed views every frame (`table_view` / `table_bytes` differ in `95–97%` of paired draws, even on the static menu). |
| **Barrier batching** (`LARP_OPT_BARRIER_BATCH`) | `25.22 → 24.74 fps` (`-1.9%`, 2 A/B pairs) | Title records something between almost every barrier call (`65,535–65,536` title calls per `65,536` host `Barrier` calls — nothing to merge). |
| **Mimalloc-only large pages** (1 GiB `MEM_LARGE_PAGES` arena) | `24.92 → 24.76 fps` (`-0.6%`, 9 A/B pairs) | Title's own heaps use `MEM_WRITE_WATCH`, which Windows forbids on large pages; only `XMemAllocDefault` (mimalloc) can use them. |
| **1:1 GPU-side descriptor mirror** | Scrapped | Transient fills bypass `CopyDescriptorsSimple` via direct CPU stores; breaks on `half_twins`, `every_slot`, non-fed CBVs, and `stage::moved()`. |
| **`LARP_NATIVE_F16=1`** (offline DXIL on top 8 shaders) | **`+31%` instructions** on f16-heavy compute `f8425d3c` (`11,299 → 14,851`) | `half_arithmetic` emits both a range-checked fast arm and an exact slow arm per op. Use `LARP_NATIVE_F16=convert` instead. |
| **`LARP_MESH_COUNTS=1` & `livemesh`** (offline DXIL on top 8 shaders) | `0` instructions saved on the top 3 hot mesh shaders | `mesh_counts()` requires a single basic block; hot mesh shaders have `159–339` branches. |
| **`LARP_WIDE_SMEM=1`** (RTX 3070 micro-probe) | `16 × 1-dword` uniform raw loads (`2.337 ms`) ≈ `4 × Load4` (`2.335 ms`) | NVIDIA driver already merges uniform 1-dword loads; static `-4.7%` DXIL reduction may not translate to GPU time (needs in-game A/B on AMD/Intel too). |

---

## 3. Confirmed wins

### CPU and uploads
- **Feed lanes (#96, `LARP_OPT_FEED_LANES=1 LARP_OPT_FEED_FILL_OUT=1`):** `24.09 → 24.99 fps`
  (**+3.7%**, all 4 alternating pairs ahead), cuts fed-heap `CopyBufferRegion` calls ~5× (`4,234 → 736–835/frame`).
  Note: leaves the `~1.91 ms` copy-queue wait mostly unchanged because total PCIe MB/frame (`~36.4 MB`) and fence count stay the same.
- **Buffer-object partial-range upload dedupe (#32):** skips `96.6%` unchanged bytes (`~16.9 → 0.56–0.66 MB/frame`
  buffer-object copy traffic).
- **AVX2/FMA reverb convolution (`LARP_OPT_DSP_FMA=1`):** `24.59 → 24.84 fps` (`+1.0%`, 3 of 4 pairs ahead,
  within noise — opt-in only).

### GPU and shader translation (RTX 3070, 7-stop tour spin phases, warm caches)

Offline DXIL scan of all `19,054` cached GFX10 programs weighted by tour pipeline times, paired with
RTX 3070 strict-IEEE (`-Gis`) micro-probes and warm A/B tours:

| Variant | Valid runs | Static DXIL (top 8 shaders) | Active GPU ms/frame | Median frame | Mean fps | Notes |
|---|---:|---:|---:|---:|---:|---|
| Baseline | 1 | `61,903` | `31.96` | `53.6 ms` | `18.5` | 7/10 baseline + Bundle A runs hit pre-existing `DXGI_ERROR_DEVICE_REMOVED` (DRED pending) |
| **Bundle A** (`LARP_SHADER_OPT=saturate LARP_NATIVE_F16=convert LARP_FAST_MINMAX=1`) | 2 | `48,622` (`-21.5%`) | `27.50` (`27.15–27.85`) | `48.5 ms` | `20.6` | All 8 shaders `dxil.dll`-validated; `f8425d3c` `-55.5%` DXIL (f16 narrowing `-70%` in probe) |
| **Bundle A + `LARP_FAST_LEGACY_MUL=1`** (diagnostic PR #165, NVIDIA only) | 5 | `40,980` (`-33.8%`) | **`25.02`** (`24.73–25.33`) | **`42.5 ms`** | **`23.2`** | **`-2.5 ms` (`-9%`)** on top of Bundle A; non-overlapping ranges; 0/5 crashes; visually clean on watched tour; non-exact (`0 × inf/NaN → NaN`) |

**Why legacy multiply matters:**
- Console `v_*_legacy_f32` (`0 × anything = +0`) expands to 5 DXIL ops (`fmul + 2× fcmp oeq + or + select`),
  costing **`2.44×`** a plain `mul+add` in the RTX 3070 micro-probe (not folded by the driver).
- It accounts for **13.4% of all ms-weighted GFX10 instructions** (`18–25%` of hot mesh/compute DXIL,
  covering `91%` of listed shader time).
- **Offline coverage check for safer passes** (across all 253 shaders of the 175 listed pipelines, `89,114` products):
  - Strictly exact (no assumptions): eliminates only `6.7%` GPU-weighted (`~0.17 ms` est.) because most operands trace to memory loads.
  - **ALU-only guard (`LARP_SHADER_OPT=legacy`):** assumes texture/buffer/CBV loads are finite while keeping guards for `rcp`/`rsq`/`log`/`exp`/`sqrt`/`fdiv`/`frem`/`tan`/`acos`/`asin`. Eliminates `34.3%` GPU-weighted DXIL instructions (`~0.86–1.0 ms` est.; offline validated, tour A/B pending). The remaining `~1.5 ms` is mostly `rsq`/`rcp` (e.g. `normalize(0)`), which genuinely needs legacy semantics.

**Ruled out as major bottlenecks on the top 8 translated shaders:**
- `alloca` local-memory spills: `0` in all 8 shaders.
- Wave64 → Wave32 lane-pairing: not used in any of the 8 shaders.
- `NonUniformResourceIndex` waterfalls: only `4` handles total (in `adc5…`).
- Non-DLSS layer GPU passes: only `1.37 ms/frame` combined (`rt builds` is `0.76 ms/frame`).

---

## 4. Open high-leverage targets (seeking multi-vendor & multi-CPU data)

1. **Multi-vendor shader A/B:** Test **Bundle A** and **`LARP_SHADER_OPT=legacy`** / **`LARP_FAST_LEGACY_MUL=1`**
   on Ada/Blackwell NVIDIA, RDNA 2/3/4 AMD, and Intel Arc (and confirm `LARP_D3D12_DRED=1` on the baseline
   device-removed crash).
2. **Late mesh output counts (`5.37 of 5.39 ms` of listed mesh time):** Hot mesh shaders allocate late after
   culling (`GS_ALLOC_REQ` in the last 20%, requesting `1/1` when a whole wave is culled), yet the host
   unconditionally declares `SetMeshOutputCounts(128, 128)`, pre-writes degenerate indices, and exports
   7–10 vec4s per vertex (`14–20 KiB`/group). Needs an Nsight/RGP frame capture to confirm how much
   primitive/attribute throughput is wasted on culled groups before designing a late-counts mesh lowering.
3. **Copy-queue waits (`~1.91 ms/frame`):** A/B test `LARP_OPT_EARLY_COPY_SIGNAL=1`, `LARP_HEAP_SCATTER=1`,
   and direct `GPU_UPLOAD` rings for transient fed-heap / taken-buffer traffic (`~36 MB/frame`).
4. **Async compute vs recording-thread count:** Retest 5 recording threads + async compute ON (after `#384`
   expanded compute-lane eligibility) vs 8 recording threads + async compute OFF on GPU-bound setups.
5. **DLSS preset cost on Turing/Ampere:** Compare Preset M (transformer, `1.68 ms` at `960x544 → 1080p` on
   RTX 3070) against lighter CNN presets.
6. **Non-`MEM_WRITE_WATCH` write tracking (long-term CPU/memory):** The only remaining path to unlock 2 MiB
   large pages for the title's own heaps (and touch the title's `2.55 cores` via lower TLB miss rates).

---

## 5. Community A/B log (add your rows via PR)

Follow this capture checklist for new rows:
1. Use warm caches and alternating A/B pairs (`≥2` pairs when delta `< 3%`).
2. Record exact GPU, CPU, driver, output + internal render resolution, upscaler/preset, commit/PR, and `LARP_*` switches.
3. Report active graphics/compute ms and gap breakdown from `LARP_CARD_TIMES=1`, plus error / crash / dropped-draw counts and visual check.

| Date | Hardware & driver | Resolution / upscaler | Build & switches | Pairs (valid) | Active GPU ms (off → on) | Median frame ms (off → on) | Mean FPS (off → on) | Errors / visual notes |
|---|---|---|---|---:|---:|---:|---:|---|
| 2026-12-17 | R7 5700X / RTX 3070 8 GB (`32.0.16.2114`) | 1080p / DLSS Perf `960x544` Preset M | `5a1b4058` + `#96` (`FEED_LANES` + `FEED_FILL_OUT`) | 4 | `30.19 → 28.82` | — | `24.09 → 24.99` (+3.7%) | 0 errors, 0 dropped draws |
| 2026-12-17 | R7 5700X / RTX 3070 8 GB (`32.0.16.2114`) | 1080p / DLSS Perf `960x544` Preset M | `57662dfd` + Bundle A (`saturate`, `NATIVE_F16=convert`, `FAST_MINMAX=1`) | 1 vs 2 | `31.96 → 27.50` | `53.6 → 48.5` | `18.5 → 20.6` | 7/10 baseline+A hit pre-existing TDR; 0 dropped draws |
| 2026-12-17 | R7 5700X / RTX 3070 8 GB (`32.0.16.2114`) | 1080p / DLSS Perf `960x544` Preset M | `57662dfd` + Bundle A + `#165` (`LARP_FAST_LEGACY_MUL=1`) | 2 vs 5 | `27.50 → 25.02` (−9%) | `48.5 → 42.5` | `20.6 → 23.2` | 0/5 crashes, visually clean |
