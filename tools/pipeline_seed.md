# Optional pipeline history reuse

Set LARP_PIPELINE_SEED to a trusted, frozen copy of your own earlier pipelines directory. Restart with the variable unset to disable import. Do not distribute profiles. No driver binaries or shader code are imported. The current cache continues to record its own draws.

The loader reads drawn-pipelines.txt and optional quad-pipelines.txt once. It accepts at most 8192 distinct lowercase 32-digit hexadecimal keys and 278528 bytes per file. Each row ends in LF or CRLF. A malformed file contributes no keys. Only exact graphics keys can be retained. Quad hints also require a matching base and quad support. The normal residency and low commit guards apply.

By itself the switch can spend more time and memory up front to reduce first-draw waits. For an experimental shorter startup, LARP_PROFILE_WARMUP=1 also permits deferring eligible unasked graphics work. With no local history, that path requires 512 imported base keys and eight distinct matches. These thresholds are heuristics. A partial profile can cause stalls on first use. Remove both switches to return to normal scheduling. Keep the asynchronous option off when comparing.

Compare the same driver, cache state, image settings and route. Record queue-to-ready time, peak commit, wait duration, frame time percentiles and dropped draws. Reject visual regressions, new crashes or increased frame spikes. A saved-key replay cannot establish runtime gains.
