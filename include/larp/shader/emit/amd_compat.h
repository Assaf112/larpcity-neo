#pragma once

#include "larp/shader/emit/by_hash.h"

namespace larp::shader::emit::by_hash {

// Neo #324. Reusing the integer clamps in this program triggers a fault
// during AMD compute pipeline creation. Keep the arithmetic and loads.
constexpr bool keep_integer_calls(u64 program) noexcept {
#ifdef LARP_CPP_AMD
  return program == 0xc1ee'e35d'bc50'a9efull;
#else
  (void)program;
  return false;
#endif
}

}  // namespace larp::shader::emit::by_hash
