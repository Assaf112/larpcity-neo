# LarpCity Neo

LarpCity Neo is an experimental C++ compatibility layer for Windows. Both editions include the Direct3D 12 renderer, shader translator, launcher and configuration tools.

[Windows downloads](https://larpcity.xyz/wiki/downloads.html?v=1216#neo) · [All Neo releases](https://git.larpcity.xyz/larpcity/larpcity-neo/releases?view=latest) · [Issue tracker](https://git.larpcity.xyz/larpcity/larpcity-neo/issues) · [Setup guide](https://larpcity.xyz/wiki/neo.html) · [Source](https://git.larpcity.xyz/larpcity/larpcity-neo/src/branch/main)

Use Issues for bug reports and proposed changes. Pull requests are disabled. Numbers in the credits refer to the original contributions.

## Test 13

[**Download Test 13**](https://git.larpcity.xyz/larpcity/larpcity-neo/releases/tag/neo-t13?v=1216) · [**Controls**](CONTROLS.md) · [**Features and settings**](FEATURES.md) · [**Printable guide**](https://git.larpcity.xyz/larpcity/larpcity-neo/releases/download/neo-t13/LarpCity-Neo-Test-13-Guide.pdf)

Test 13 adds optional cache, audio and memory settings to the launcher. Both Windows editions include the C++ renderer and shader translator. The default key bindings stay the same.

Choose the edition for your adapter. Verify the ZIP with its matching SHA-256 file and extract it into a new folder. Back up your settings and data. Open **LarpNeo.exe** and keep **pipeline_misses = wait** for the first comparison. Allow time for initial shader preparation.

### What changed

- **Launcher**. Open **Settings → Advanced settings** to try one change at a time. The experimental packed pipeline cache groups new entries into fewer files and keeps existing loose entries readable. Audio decode workers move decoding and reverb to worker threads.
- **Memory**. Whole geometry buffers are optional and require at least 14 GiB of dedicated video memory and enough available budget. On supported NVIDIA adapters, ray-tracing counters can use mapped video memory automatically. Shared memory remains the fallback.
- **NVIDIA**. The optional Streamline backend requires a separate compatible runtime. Enable frame generation separately if you use it.
- **AMD**. Shader translation distinguishes shared texture indices from per-lane selections. Native AMD builds can simplify empty branches. Devices that support it can combine anisotropic filtering with point mip selection.
- **Recording and uploads**. Neo reuses descriptor records, avoids redundant lookups, skips unused upload timing work and retains resources across split submissions. The thread that queues previously listed pipelines now requests below-normal priority.
- **Diagnostics**. Reports separate GPU queue gaps, pipeline creation, memory pressure and device removal. Optional per-thread timing helps identify when recording and submission occur. Capture comparisons can flag differences between consecutive frames.

The advanced launcher choices start at **default**. Explicit settings in `bin/neo-switches.txt` take priority. Select **default** and remove any corresponding override to return to the standard behavior.

### Known issues

**Switching upscaling modes can cause a severe slowdown on an 8 GiB adapter.** A drop occurred after switching from Performance back to Balanced while video memory use exceeded the Windows budget. The cause is under investigation. If performance stays low, close Neo and restart with the preferred mode already selected.

First-use pipeline stalls can still occur with cached entries. Stale buffer reads, rendering artifacts, device removal and driver hangs remain under investigation. Both editions receive offline checks. Physical AMD verification is still needed.

For a repeatable issue, include the adapter, driver, profile, cache state and any settings changed just before the problem. Review diagnostics for personal information and keep memory dumps private. [Report an issue](https://git.larpcity.xyz/larpcity/larpcity-neo/issues).

## Test 13 contributors

| Area | Change | Contributors |
| --- | --- | --- |
| Command recording | Claim list state and resource records per operation. Readers and competing recorders wait for exclusive access. | leixner `#385` |
| Command recording | Pack small descriptor tables more tightly, reuse command list interfaces and allow concurrent view and texture lookups. | leixner `#413` |
| Descriptor tables | Skip scanning byte entries when a shader needs no slot-only views. | leixner `#434` |
| Descriptor tables | Reuse a descriptor record during table assembly and deferred reads while checking that its view is still current. | leixner `#412` |
| Buffer bindings | Reuse a recording list’s existing buffer hold for repeated bindings and keep a reference when the binding outlives its lookup. | leixner `#411` |
| Memory reports | Count refusals separately for the streaming budget and arena space, and calculate per-minute rates only for timed reports. | starmrgamer123-hub `#402` |
| Startup timing | Measure pipeline startup across midnight and UTC offsets, and flag unusable timestamps as unknown. | starmrgamer123-hub `#404` |
| Startup scheduling | Request below-normal priority for the thread that queues previously listed pipelines. | xXCrusaderXx `#439` |
| Kernel services | Separate shared module behavior from Windows calls for paths, thread diagnostics and exception handling. | xXCrusaderXx `#435` |
| Platform services | Share the networking, store, system and user modules across host implementations. | xXCrusaderXx `#436` |
| Text input | Keep the Windows dialog separate from shared text-entry and runtime logic. | xXCrusaderXx `#437` |
| Audio | Separate decoder, DSP and audio memory logic from Windows worker and allocation calls. | xXCrusaderXx `#438` |
| Loader | Separate shared loader logic from Windows-specific services and stack collection. | xXCrusaderXx `#440` |
| Save data and networking | Separate shared save and networking logic from Windows file and socket operations. | xXCrusaderXx `#427` |
| Shared modules | Build the speech, async, package and graphics layout modules from shared sources. | xXCrusaderXx `#428` |
| Loader | Separate shared loader code from Windows memory and platform services. | xXCrusaderXx `#429` |
| Pipeline diagnostics | Include eligible worker creations in pipeline totals and show their share separately from the waiting thread’s own work. | starmrgamer123-hub `#431` |
| GPU diagnostics | Report device loss, removal codes, diagnostic availability and subsequent pipeline errors. | starmrgamer123-hub `#403` |
| Build diagnostics | Read current build names and identify adapters when DXGI and Windows report different vendors. | starmrgamer123-hub `#406` |
| Capture comparison | Compare render targets by frame and pass, locate the first difference above a threshold and flag unusual pixel patterns. | starmrgamer123-hub `#409` |
| Capture sequences | Check consecutive frames for flicker and avoid treating cleared 16-bit depth as a NaN marker. | starmrgamer123-hub `#423` |
| Command validation | Check copy regions, depth and stencil clears, indirect arguments and query destinations before recording. | starmrgamer123-hub `#408` |
| Sampler compatibility | Check sampler settings and use point mip selection with anisotropic filtering on supported devices. | starmrgamer123-hub `#410` |
| GPU timing | Show per-queue gaps in benchmark reports with separate window medians and frame-weighted averages. | starmrgamer123-hub `#405` |
| Descriptor staging | Let readers share cached views and avoid updating the range index for views without tracked memory ranges. | leixner `#399` |
| Draw bindings | Avoid copying resource references when a constant buffer only needs a GPU address. Use the installed callback for each command list query. | leixner `#400` |
| Draw tables | Reuse lookups for descriptor tables, buffer views and constants while bounding retained storage. | leixner `#395` |
| Command list tracking | Reuse flat lookup tables for texture and buffer references, with a limit on memory retained after reset. | leixner `#394` |
| Command submission | Skip locks when no shadow writes are pending, reuse submission buffers and visit only active vertex slots. | leixner `#398` |
| Pipeline diagnostics | Track pipeline names during recording and sort them only when a report needs them. Small command lists skip the hash index. | leixner `#396` |
| Log reports | Read UTF-16 logs redirected by Windows PowerShell and preserve the original byte counts in GPU pass names. | timorjay `#401` |
| Command recording | Read the installed command callback once per draw command and skip a full copy of the callback table. | leixner `#397` |
| Ray-tracing counters | On native Windows, discrete NVIDIA adapters with GPU upload support automatically try mapped video memory for counters. Shared memory remains the fallback. | Based on the mapped counter work from leixner `#223` and mariocjun `#346` |
| Texture conversion | Optionally split large tiled surfaces into rows for up to three CPU helpers. | mariocjun `#336` |
| Texture and buffer uploads | Retire shared uploads once per submission, refresh each affected mip slot once per batch and reuse GPU heaps for fully initialized buffer copies. | popcoinm8-stack `#376` (upload changes only) |
| GPU timing | Report the four sources of gaps between command lists separately for each queue. | leixner `#389` |
| DirectStorage | Separate scheduling and cache policy from Windows file and thread operations. | xXCrusaderXx `#388` |
| Core containers | Check ring capacity rounding and handle empty bitsets and invalid ranges. | Assaf112 `#359` `#360` |
| AMD shaders | Simplify empty branches and keep uniform and non-uniform heap indices distinct. | IxMxAMAR `#19` |
| AMD compute shaders | Mark views globally coherent in compute shaders that write and read them across a group barrier. RDNA runs a group on two compute units with separate caches, so a read after the barrier could see stale data (tearing mouths). | DuckCaller, a port of the coherent-views fix from CNF-Larp-linux-amd (larp `#1119`), as carried in larp's AMD build and vodka-rdna |
| Pipeline cache | Optionally group new pipeline blobs into a pack and share work on simultaneous requests for the same key. Existing loose files remain readable. | mariocjun `#344` |
| Compute queue | Allow more eligible commands with the optional compute lane. Split transitions and unsupported operations stay on the direct queue. | leixner `#384` |
| Uploads | Reuse space for small uploads in 64 KiB blocks. | leixner `#386` |
| AMD tile mappings | On AMD, new tile mappings of streamed buffers wait for copy-queue writes still in flight, as unmappings already did. D3D12 reports the earlier order as a race. | DuckCaller, a port of the larp-amd and port-gellhorn change carried in vodka-rdna |
| Settings and input | Separate platform-specific code from shared settings and input handling. | xXCrusaderXx `#382`, `#383` |
| Developer tools | Filter reports by draw range and compare C++ shader translations with the optional offline Rust reference. | leixner `#381`, DuckCaller `#378` |
| Boundary checks | Cover cache flush timing limits and check output pointers, text encoding and buffer lengths in the optional Rust interface. | Assaf112 `#371`, `#372`, `#373`, `#374`, `#375` |
| Build options | Opt into link-time GPU optimization and AVX2 on supported x64 MSVC builds. Both options default to off. | leixner `#387` |

The [launcher’s advanced settings](FEATURES.md#advanced-launcher-settings) now offer packed caching, audio workers, whole geometry buffers and NVIDIA Streamline. All four start at **default**. Test one change at a time.

## Test 12 archive

[**Download the Windows FULL packages**](https://git.larpcity.xyz/larpcity/larpcity-neo/releases/tag/neo-t12?v=1216) · [**Controls**](CONTROLS.md) · [**Features and settings**](FEATURES.md)

Choose the edition for your adapter. Check the ZIP against its matching SHA-256 file, then extract it into a new folder. Keep a backup of your settings and data. Open `LarpNeo.exe`, choose an input mode and select **Play**. Updated shader metadata can add preparation time on the first run.

| What changed | What to expect |
| --- | --- |
| NVIDIA memory | Cards with up to 8 GiB of dedicated memory use smaller buffer blocks. Tier 2 devices in this group share compact texture heaps. Neither setting lowers image quality. |
| NVIDIA shader compatibility | Adapters with a maximum wave size of 32 now use SDK-compatible metadata. The 64-lane compatibility path remains available. |
| AMD shader compatibility | Neo reads uniform pixel shader descriptor indices from the first active lane. On identified RDNA 2 adapters one compute shader keeps distinct indices for different lanes. |
| AMD preparation | When available Windows commit falls below 4 GiB, at most two workers start speculative pipelines. Other workers can still serve immediate requests. Normal preparation resumes at 6 GiB of headroom. |
| Both editions | Neo submits the final buffer comparison separately so preceding copies can finish their state transitions. The buffer allocator rechecks free space before keeping a new block. |

**Verification still needed.** Device removal, driver hangs and visual artifacts remain under investigation. If the problem returns, follow the [diagnostics guide](FEATURES.md#troubleshooting-and-private-diagnostics) and add the build, adapter, driver and steps to [the matching issue](https://git.larpcity.xyz/larpcity/larpcity-neo/issues). Review reports for personal information before sharing.

Thanks to iceboerg00 and the larp-amd contributors for the pixel shader investigation (`iceboerg00/larp-amd@9fc9808c00`) and RDNA 2, preparation and queue-ordering work (`iceboerg00/larp-amd@3b762b7915`). Neo adapts those findings to its C++ implementation. Thanks to everyone who shared crash reports and comparison runs.

## Test 11 archive

Choose the **Windows AMD** or **Windows NVIDIA** FULL package on the [Test 11 page](https://git.larpcity.xyz/larpcity/larpcity-neo/releases/tag/neo-t11?v=1216). Extract it into a new folder. Keep your existing saves and configuration backed up. Both packages use the C++ GPU layer and shader translator. Test 10 remains available for comparison.

Test 11 includes fixes for pipeline preparation, buffer lifetime, input, audio decoding and frame generation. Some driver hangs and visual issues remain under investigation. If a problem persists, include the exact build, GPU and driver, how to reproduce it, and the log and crash text from the same run. Review files for personal information before sharing them. Keep memory dumps private.

### Changes since Test 10

- **Controls.** Neo uses the [keyboard and mouse layout](config/controls.ini) when it finds no user file. To customize it, copy the template to the launcher folder as `controls.ini`. Keep your existing file if you have one. F10 shows whether keyboard driving is active and which settings the renderer can apply. On the Untested page, you can switch off five shadow effects together. This changes image quality and requires a manual selection.
- **Launcher language.** The optional Windows launcher follows the Windows display language. It uses Simplified Chinese for zh-CN, zh-SG and zh-Hans, and English otherwise. Use `LarpNeo.exe --launcher-language zh-CN` or `--launcher-language en` to choose a language for one run. The default is `auto`. The F9 and F10 panels, release notes, raw diagnostic output and saved settings keep their original values.
- **Pipeline preparation.** [Optional history reuse](tools/pipeline_seed.md) can prepare related mesh states before first use. The offline tool can also make a plan from an earlier wait log and matching local history. Prediction is off by default. It can add startup time and memory use and still miss a pipeline.
- **First use of a pipeline.** Both packages set `pipeline_misses = wait` in `options.ini` so a missing graphics pipeline can hold the frame until it is ready. The optional `worker` setting can omit affected draws while the pipeline compiles during play. This can cause visible gaps. Use `wait` for a visual comparison.
- **Texture sampling.** When a shader supplies a minimum mip level, the translator preserves it when deriving an explicit level from cube gradients or from vertex and mesh samples.
- **Crash reports.** GPU removal reports distinguish auxiliary command lists from the primary list. A match identifies a possible owner. It does not prove which command caused a fault.
- **Graphics.** The C++ renderer checks device format support, clears retired descriptors and orders graphics queue work with presentation. Neo uses SDK-compatible shader metadata on AMD and Intel, and when a device reports both an NVIDIA vendor ID and support for 64-lane waves. When a mesh exceeds the SDK output limit, Neo can remove fields that the matching pixel shader never reads. When the inputs for frame generation are invalid, Neo presents the original frame. Driver hangs remain under investigation.
- **Audio.** The XMA decoder preserves queued input order across refills and handles a frame split across two queued packets when their lengths match. The decoder holds audio allocations through completion. Convolution ignores non-finite input and the optional DSP worker records a ticket before publishing each command. The decoder checks its input and output buffers. A bad pitch value can no longer carry over into the next converted packet. Timing logs count commands that take longer than one 256-frame interval at 48 kHz. Audio dropouts remain under investigation.
- **Diagnostics.** [Pass timing](tools/neo_pass_report.py) and [memory reports](tools/neo_perf_report.py) help separate startup memory pressure from time spent on the GPU. Diagnostics distinguish process commit, working set and remaining system commit. Sampled pipeline waits now identify the frame and separate the waiting thread’s driver calls from cumulative totals. Device removal reports distinguish a missing progress counter from a recorded zero and flag repeated command list indices. If a crash leaves a `.partial` file, use the matching text report. Review logs for personal information before sharing. Keep memory dumps private.

<details>
<summary>Development settings for comparisons</summary>

These settings apply to the current development source. Change one setting at a time and record the GPU, driver and cache state. Leave the variable unset to restore its default.

| Environment setting | What to compare |
| --- | --- |
| `LARP_NEO_GEOMETRY_WHOLE=1` | Try whole streamed geometry buffers on cards with at least 14 GiB of dedicated memory. Neo checks the current budget and can fall back to tiled allocation. This can increase memory use. |
| `LARP_SHADER_OPT=grouped` | Group translation retries for complex shaders. Compare preparation time with equivalent caches. |
| `LARP_HEAP_SCATTER=1` | Use a compute queue for uploads and batch eligible graphics heap writes. Compare CPU submission time, GPU gaps, frame times and matching images. Compute uploads can compete with rendering. Leave unset for the standard copy queue. |
| `LARP_PLANE_MAIN_HEAP=1` | Reserve 256 descriptors in the main view heap for depth-plane passes. By default, passes lease descriptors from a private heap and use an overflow heap if needed. Leases survive repeat submissions. On direct host lists, descriptor heap binds and `State::set_again` take `twins_mu` to track the bound heap even with this switch off. |
| `LARP_TILES_AFTER_COPIES=0` | On AMD, new tile mappings wait for copy-queue writes in flight by default. Set `0` to compare with the earlier order, or `1` to try the wait on another vendor. |
| `LARP_COMPACT_HALF=1` | Use a shorter integer sequence to round 32-bit values to 16-bit floats. Arithmetic precision stays the same. Allow shaders to recompile, then compare GPU frame times and matching images with warm caches. |
| `LARP_FAST_LEGACY_MUL=1` | Diagnostic for NVIDIA only: translate console legacy multiplies (`0 × anything = 0`) as plain multiplies. This is not exact: `0 × inf` and `0 × NaN` give NaN, which can show as black or flickering pixels. Allow shaders to recompile, then compare GPU frame times and check images closely. |
| `LARP_BUFFER_HEAP_MB=128` | NVIDIA adapters with up to 8 GiB use 32 MiB blocks by default. Select `32`, `64` or `128` to compare. Other adapters still default to 128 MiB. |
| `LARP_COMPACT_TEXHEAPS=0` | NVIDIA adapters with up to 8 GiB and Tier 2 support now share compact texture heaps automatically. Use `0` for separate 64 MiB pools, `1` for compact separate pools or `shared` to request sharing on Tier 2. |
| `LARP_HEAP_FIRST_LANE=0` | On AMD, Neo reads uniform pixel shader descriptor indices from the first active lane by default. Set this to `0` in `bin/neo-switches.txt` to compare with the earlier behavior. |
| `LARP_D3D12_DRED=1` | Request Direct3D breadcrumbs and page fault information before device creation. Use this for a device loss report. Recording can affect performance. |
| `LARP_HEAP_NONUNIFORM=0` | Disable the RX 6000 compute workaround for comparison. It preserves per-lane descriptor selection in one compute shader on identified RDNA 2 cards. |
| `LARP_COHERENT_VIEWS=0` | On AMD, compute shaders that pass data between their threads through views across a group barrier get globally coherent views by default. Set `0` to compare with the earlier behavior. Allow shaders to recompile. |
| `LARP_DXIL_LAYOUT=original` | Compare the earlier shader metadata on AMD, Intel or an NVIDIA device reporting a maximum wave size of 32 or 64. |
| `LARP_NO_LIVE_QUADS=all` | Discard pixels early. This is the default on native Windows with Intel graphics. Use `0` to disable it or a comma-separated list of 16-digit hexadecimal program hashes to target specific programs. Compare foliage and cutout edges. |
| `LARP_COMMITTED_GUARD=1` | Read committed triangle data only for a triangle hit. Native Windows on Intel enables this by default. Use `0` to compare. |
| `LARP_EXPOSURE_WAIT=1` | Order the histogram and metering passes. Intel defaults to both waits on native Windows and the histogram wait under Wine. Use `0` to disable both. |
| `LARP_D3D12_DRED_NUMERIC=1` | With `LARP_D3D12_DRED=1`, omit object names from the device removal diagnostic block. Other parts of the log can still contain personal information. |
| `LARP_FRAME_INTERVALS=1` | Log title frame intervals, intervals between successful swap chain present returns and time spent creating NGX features. CPU timestamps do not measure display scanout. |
| `LARP_NEO_EPOCH_WATCH=1` | Try the two-level map for tracking writes to memory pages. It can speed up dense synthetic workloads and use more memory for sparse writes. Check both time and memory use. |
| `LARP_OPT_RECORD_PRIORITY=ab` | Compare command recording with and without a priority change in alternating windows. Neo restores the saved priorities of eligible workers between windows. Use [the performance report](tools/neo_perf_report.py) to compare complete pairs. |

</details>

### Test 11 contributors

Thanks to the authors of these 42 pull requests. The table describes the changes we carried into the C++ implementation.

| PR | Contributor | What landed |
| --- | --- | --- |
| `#305` | Habluer | Recognize a loaded ViceHook host when the build omits the ASI host list. Keep an explicit empty list effective. |
| `#312` | jfm1894 | Locate Streamline in configured folders before the C++ renderer starts. |
| `#280` | RedactedMule | Cover reopening a storage writer in either test order using an isolated store. Production initialization stays unchanged. |
| `#313` | jfm1894 | Update the frame clock when the cap changes and preserve elapsed time on repeated requests. |
| `#264` | leixner | Serialize graphics queue work and presentation while leaving independent queues available. |
| `#320` | jfm1894 | Check which typed buffer formats the active device supports. |
| `#311` | jfm1894 | Clear retired staging descriptors before reusing their slots. |
| `#274` | leixner | Add an opt-in path for whole geometry buffers with budget checks and a tiled fallback. |
| `#85` | jfm1894 | Share the title shutdown state with the audio hook. |
| `#292` | jfm1894 | Report audio device loss and recovery only during playback. |
| `#11` | VazirAPI | Keep callhook test targets distinct when the linker folds identical functions. Test 3 already included the change. This merge restores the original commit to the history. |
| `#126` | jfm1894 | Keep APU memory alive through decoding and check the bounds of completion writes. |
| `#104` | jfm1894 | Replace non-finite convolution samples with silence before they enter the audio delay line. |
| `#349` | Assaf112 | Check arena sizes, alignment and arithmetic before allocating memory. |
| `#350` | Assaf112 | Return no overlaps for empty or reversed interval queries. |
| `#351` | al-elessar | Update the legacy AMD settings example. The common example and compile-time vendor checks were also fixed independently. |
| `#189` | leixner | Exercise XMA packet parsing, decoder resets, stream continuation and truncated input in twelve tests. |
| `#279` | RedactedMule | Wait for the relay to enter its settling period and isolate the DSP worker tests from earlier activity. |
| `#84` | jfm1894 | Warn about limited Windows commit space. Neo compares the measured limit and remaining headroom, and still checks scheduling on the actual adapter. |
| `#89` | jfm1894 | Read the processor’s rated frequency from Windows and identify when the registry supplies the fallback value. |
| `#100` | jfm1894 | Keep cache paths absolute and trim whitespace around log levels. |
| `#307` | Habluer | Prefer English Windows error text in reference comparisons when available. |
| `#129` | jfm1894 | Bound reads when recording a crash report. |
| `#352` | mariocjun | Add an opt-in two-level map for tracking writes to memory pages. |
| `#91` | jfm1894 | Keep overflowing item counts out of chunked file reads. |
| `#92` | jfm1894 | Check the number of blobs before accepting a new save manifest. Existing saves stay readable. |
| `#93` | jfm1894 | Clear stale result pointers when network policy denies a lookup. |
| `#236` | RedactedMule | Give draw tests their own hooks, even when run individually. |
| `#249` | RedactedMule | Restore mock devices and clear ray-tracing state between tests. |
| `#278` | RedactedMule | Mark table fill complete in the GPU porting guide and its generator. |
| `#184` | Doctordefector | Compare frame times in adjacent windows of the same run, grouped by the active setting. |
| `#169` | maple-quartz18 | Let users turn five shadow effects off together from the F10 menu. |
| `#227` | leixner | Compare recording thread priorities in alternating windows with `LARP_OPT_RECORD_PRIORITY=ab`. Restore the saved priorities between windows. |
| `#353` | al-elessar | Read and write pipeline cache entries with long Windows paths. |
| `#356` | Assaf112 | Check Opus decoder handles and buffers in the optional wrapper. Neo also checks the same inputs in its C++ decoder. |
| `#325` | LiquidChrist | Preserve the integer clamps in one compute shader implicated in an AMD driver crash. The safeguard also applies when a generic C++ build selects AMD. |
| `#212` | al-elessar | Validate export tables when reading a D3D12 SDK version. |
| `#275` | Excaliburcccc | Add an optional Simplified Chinese interface for the Windows launcher. |
| `#121` | RedactedMule | Track candidate skin texture bindings for debug reports. This does not change how faces render. |
| `#369` | Assaf112 | Check flat map capacity arithmetic before growing. |
| `#370` | Assaf112 | Preserve descriptor table tracking at the address limit. |
| `#377` | popcoinm8-stack | Wait for steady inputs before resuming Streamline frame generation after a gap. Independently identified the missing meter callbacks and supplied regression coverage. |

For two compute shaders that reuse the same lanes for different values, the translator now retries a refused conversion only when it can match the saved masks to their restores. This adapts work by Bruno Magalhães in upstream #432 and rufi in upstream #5459.

mariocjun identified the meter callback in `#346` that now drives the recording priority comparison.

The Intel changes adapt upstream work from MaxiMaster3557, gamingwithhomie and Dyll-Dot on exposure ordering, ray queries and early pixel discard (`cbbd4f196`, `8c870864e`, `55edfe65`, `b69ac242c`, `0ecb14e51`).

al-elessar traced the startup behavior reported by Habluer in `#300` and vitalik6243 in `#304`.

The AMD pixel shader workaround builds on dana's upstream `e63f5f133` and iceboerg00's original shader change (`iceboerg00/larp-amd@5d7f95f`) and RX 6000 investigation (`iceboerg00/larp-amd@9fc9808`). Neo keeps the first active lane read ahead of the heap clamp for uniform dynamic indices. Constant and per-lane indices retain their existing behavior.

### Earlier development merges

Thanks to al-elessar, DuckCaller, Habluer, jfm1894, leixner, mariocjun and starmrgamer123-hub for the fixes and tests below. See the [Test 10 credits](#test-10-credits) for earlier work.

The earlier development snapshot (`336f30b2ac`) already included the fixes in the next five tables. Of those 52 merges, 50 preserved the reviewed files and brought the original commits into the project history. `#114` and `#201` added more tests. The tables show which parts of each proposal we used. We closed `#341` with credit for two compiler changes.

<details>
<summary>Controls and settings (10)</summary>

| PR | Contributor | What landed |
| --- | --- | --- |
| `#123` | jfm1894 | Keep mouse triggers active in the vehicle radial menu. |
| `#132` | al-elessar | Trim Unicode whitespace around keys and values in `controls.ini`. |
| `#209` | al-elessar | Use a saved F10 setting when the startup variable is blank. |
| `#284` | jfm1894 | Keep brief button presses between input polls and expire stale presses. |
| `#285` | jfm1894 | Respect directional mouse bindings without adding an unintended click. |
| `#286` | jfm1894 | Restore controller input when a stick is still held after closing F10. |
| `#287` | jfm1894 | Send mouse motion to the most recently started stick drag. |
| `#288` | jfm1894 | Clear drags on F10 and suppress shortcut keys until release. |
| `#289` | jfm1894 | Preserve punctuation and comment characters in quoted settings paths. |
| `#306` | Habluer | Read UTF-8 switch values and fall back to the Windows code page for older files. |

</details>

<details>
<summary>Startup and diagnostics (7)</summary>

| PR | Contributor | What landed |
| --- | --- | --- |
| `#114` | al-elessar | Name confirmed callers from the call site, preserve fault addresses and compare a live caller with the Windows stack trace. |
| `#115` | al-elessar | Recognize help after subcommands and reject flags in place of executable names. |
| `#208` | al-elessar | Check the active settings directory when locating controls for diagnostics. |
| `#268` | al-elessar | Look up the NVIDIA profile by the original executable path. |
| `#291` | jfm1894 | Report hardware scheduling support and state for each adapter. |
| `#295` | jfm1894 | Warn when the driver and runtime disagree on the vendor of the same physical adapter. |
| `#322` | jfm1894 | Stop retrying unsupported DLSS creation while allowing retries after temporary failures. |

</details>

<details>
<summary>Storage and memory (12)</summary>

| PR | Contributor | What landed |
| --- | --- | --- |
| `#94` | jfm1894 | Release queued writes if the cache file cannot open. |
| `#97` | jfm1894 | Reserve disk space for cache data and index writes together. |
| `#258` | leixner | Register GPU copies before other threads can mark them dirty. |
| `#260` | leixner | Preserve pending writes when a read unlock or an invalid range shares their address. |
| `#270` | leixner | Keep the mapped shifts buffer alive with its table. |
| `#271` | leixner | Retire released copies after dropping the table lock. |
| `#272` | leixner | Publish the CPU address, size and GPU address together for streamed buffers. |
| `#309` | mariocjun | Extend Test 10 coverage for resources awaiting GPU completion. |
| `#310` | mariocjun | Extend Test 10 placement tests with dense overlaps and timing checks. |
| `#331` | mariocjun | Fix a queued remap waiting on its own reader in `on_gap` and add a regression. The page directory is unchanged. |
| `#343` | mariocjun | Check growth and placement for overflow. The streaming policy is unchanged. |
| `#346` | mariocjun | Guard heap size rounding and contribute to optional ray tracing counters. Keep the existing heap and priority defaults. |

</details>

<details>
<summary>Shaders, textures and pipelines (12)</summary>

| PR | Contributor | What landed |
| --- | --- | --- |
| `#29` | DuckCaller | Use static tables for MSVC compatibility in the shader comparison tool. |
| `#201` | leixner | Extend texture layout tests to cover volume mips, padded rows and partially resident data. |
| `#206` | leixner | Test pipeline cache names and manifest updates across sampler generations. |
| `#210` | leixner | Spread descriptor checks across frames and release detached views outside the locks. |
| `#252` | leixner | Validate texture readback footprints, including depth slices. |
| `#254` | leixner | Limit texture copy ranges and stream indices to valid bounds. |
| `#256` | leixner | Bound texture layout updates and combine uniform ranges. |
| `#317` | jfm1894 | Refresh the layout before the first texture copy after alias reuse. |
| `#327` | mariocjun | Precompute shader opcode names and control flow properties. |
| `#328` | mariocjun | Use precomputed swizzle tables and direct column offsets in the checked texture loops. |
| `#341` | starmrgamer123-hub | Cache conditional expressions with a compact node table and improve scalar interning and lookup. Closed with credit for these two changes. |
| `#345` | mariocjun | Add synthetic shader bitcode cases alongside the existing NVIDIA saturation tests. |

</details>

<details>
<summary>Ray tracing, rendering and synchronization (6)</summary>

| PR | Contributor | What landed |
| --- | --- | --- |
| `#223` | leixner | Add an opt-in path for mapped ray tracing counters with a fallback if allocation fails. |
| `#276` | leixner | Order acceleration structure copies when destinations or position buffers are reused. |
| `#277` | leixner | Synchronize conflicting acceleration structure accesses across queues. |
| `#315` | jfm1894 | Check packed geometry reads and aligned offsets while keeping existing position handling. |
| `#330` | jfm1894 | Validate global barrier access masks. |
| `#339` | starmrgamer123-hub | Bound fog tile writes and check inline ray intervals on AMD. Includes the upstream fog fix by geektechniquestudios. |

</details>

## Test 10 downloads

[Download a FULL package for AMD or NVIDIA](https://git.larpcity.xyz/larpcity/larpcity-neo/releases/tag/neo-t10?v=1216). Both builds use the C++ renderer and shader translator. The loader, system services and launcher are C++ as well. Opus decoding and memory allocation use libopus and mimalloc. The Rust graphics backend is optional in the source tree and disabled in both packages.

The AMD build uses AMD thread placement, device checks and matching replacement shaders. The legacy Anti-Lag 2 integration is unavailable. Experimental shader optimizations remain off by default.

### Changes in Test 10

- Ray-tracing builds now check the available destination range before recording. A build that cannot fit is skipped and logged. Missing geometry is possible if this happens.
- AMD preserves integer clamp calls in one compute shader implicated in startup crashes. The shader stays enabled. Validation on Radeon hardware is pending.
- Pipeline preparation avoids repeated decoding. Worker crash reports distinguish cached work from fresh compilation. Storage and graphics lifetime fixes address premature resource reuse.
- Start with defaults. Leave asynchronous pipelines and fast streaming off when investigating visual problems or crashes. A changed shader may need recompilation.

### Test 10 credits
- jfm1894 contributed GPU resource retention `#316`, storage file ownership `#111`, real-time storage scheduling `#95` and async callback lifetime `#119`.
- Logan1h contributed worker scratch reuse and direct reads into transient mip buffers `#79`. This build limits retained scratch to 1 MiB per buffer.
- mariocjun contributed slab placement lifetime and heap reference fixes `#309` and faster alias heap placement `#310`. This build keeps reference placement by default and makes tighter packing optional.
- jfm1894 contributed ray-tracing update checks and ordering in `#314`.
- DixonEurAnoos provided the original upstream destination-range patch, adapted here for the C++ recorder.
- LiquidChrist isolated the AMD compute shader and tested the workaround in #324.

### Install Test 10

1. Check the ZIP against its matching SHA-256 file. Extract into a new folder separate from earlier installs.
2. Open `LarpNeo` and run `configure.cmd` for setup.
3. Start `LarpNeo.exe` or use `series-x.cmd` or `series-s.cmd`. Initial shader compilation can take 30 minutes or longer. Loading cached pipelines on later starts also takes time.

Keep the original installation and saves. For regular releases see [LarpCity](https://git.larpcity.xyz/larpcity/larp/releases).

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

### Optional MSVC optimizations

Both options default to off. For x64 MSVC builds in `Release` or `RelWithDebInfo`, add either option to the CMake configure command above. Use a separate build directory for each comparison.

- `-DLARP_GPU_LTCG=ON` enables link-time optimization for the GPU library. Linking the runtime and tests can take longer and use more memory.
- `-DLARP_AVX2=ON` requires a CPU and operating system with AVX2 support. The compiler can emit AVX2 instructions before CPU detection, so `LARP_CPU=baseline` cannot restore compatibility. Leave this off for general distribution.

## Reporting issues

[Open a Neo issue](https://git.larpcity.xyz/larpcity/larpcity-neo/issues) with the build, GPU, driver, CPU, settings and steps to reproduce. Review logs and crash reports for private information before attaching them.

## Licence and credits

LarpCity Neo is licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)), as LarpCity is. Notices for the third-party code in this tree are in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Neo is a port of LarpCity and owes everything to it and to its foundations: CNF's original `larp`, VIctory by Marvisak and contributors, Darner and contributors, and every contributor listed in the [LarpCity credits](https://git.larpcity.xyz/larpcity/larp#credits-contributors--license).
