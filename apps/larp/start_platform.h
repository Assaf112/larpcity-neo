// The Windows parts of start.cpp (start_win.cpp): the watchdog worker's name
// and its interlocked byte.
#pragma once

#include "larp/core/base.h"

namespace larp::app::start::platform {

// Names the calling thread "larp-watchdog-off".
void name_watchdog_thread() noexcept;

// Sets bit 0 of the byte at `flag`, atomically.
void set_flag_bit(uptr flag) noexcept;

}  // namespace larp::app::start::platform
