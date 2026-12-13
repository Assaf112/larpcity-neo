#pragma once

#include "larp/shader/emit/emit.h"

namespace larp::shader::emit::by_hash {

// Neo #324 and #325 (LiquidChrist). Reusing the integer clamps here triggers a fault
// during AMD compute pipeline creation. Keep the arithmetic and loads.
inline bool keep_integer_calls(u64 program) noexcept {
  if (program != 0xc1ee'e35d'bc50'a9efull) return false;
#ifdef LARP_CPP_AMD
  // Keep the AMD package protected even before an adapter is known.
  return true;
#else
  // A generic build can select an AMD adapter, including an offline
  // translation with shader_index --vendor=amd.
  return host_amd();
#endif
}

}  // namespace larp::shader::emit::by_hash
