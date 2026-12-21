// relocate.h's move_data with the system's own calls. Windows only for now: tls::near_block has no Linux version yet.
#include "larp/core/platform.h"
#include "larp/loader/relocate.h"
#include "larp/loader/tls.h"

namespace larp::relocate {

std::expected<std::vector<uptr>, MoveError> move_data(uptr base, std::span<const Moved> moved) {
  constexpr detail::MoveCalls calls{
      &tls::near_block,
      [](void* at, usize len, vm::FunctionRef<void()> write) noexcept { return vm::patch_code(at, len, write); },
      &vm::release};
  return detail::move_data(base, moved, calls);
}

}  // namespace larp::relocate
