// What the system check's run (syscheck.cpp) asks the system besides syscheck.h's probe(): answered in
// syscheck_win.cpp. And the one text helper both files use.
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "syscheck.h"

namespace larp::app::syscheck::platform {

// The variable `var` (ASCII) of this process' environment as UTF-8; none when it is not set.
[[nodiscard]] std::optional<std::string> env_text(std::string_view var);

// The folder options.ini is in, if it has the file.
[[nodiscard]] std::optional<Path> options_folder();

// `v` without the spaces at either end and the NULs at its end (syscheck.cpp).
[[nodiscard]] std::string trimmed(std::string v);

}  // namespace larp::app::syscheck::platform
