// Class and idle-stock cases adapted from larp-more-better af6892c, crates/larp-gpu/src/copyslab.rs.
// Original larp-frontier by CuddlyBlanket, GPL-3.0-or-later.
#include "larp/gpu/copyslab.h"

#include <chrono>
#include <memory>
#include <utility>

#include "check.h"
#include "larp/gpu/host_retire.h"
#include "larp/gpu/shadow_copy.h"

using namespace larp;
namespace cs = larp::gpu::copyslab::detail;

TEST(gpu_copyslab_exact_size_classes) {
  CHECK(!cs::eligible(0));
  CHECK(!cs::eligible(4096));
  CHECK(!cs::eligible(cs::kStep + 1));
  CHECK(!cs::eligible(1 << 20));
  CHECK(!cs::eligible(~u64{0}));
  CHECK(cs::pieces(64 << 10) == 64);
  CHECK(cs::pieces(960 << 10) == 4);
  for (u64 size = cs::kStep; size < (1 << 20); size += cs::kStep) {
    CHECK(cs::eligible(size));
    CHECK(cs::pieces(size) * size <= cs::kTarget);
    CHECK((cs::pieces(size) + 1) * size > cs::kTarget);
  }
}

TEST(gpu_copyslab_byte_bound) {
  CHECK(cs::bound("") == 256ull << 20);
  CHECK(cs::bound(" 48\t") == 48ull << 20);
  CHECK(cs::bound("48x") == 256ull << 20);
  CHECK(cs::bound("-1") == 256ull << 20);
  CHECK(cs::bound("0") == 16ull << 20);
  CHECK(cs::bound("8192") == 4096ull << 20);
}

TEST(gpu_copyslab_trim_full_idle_heaps_and_keep_active_stock) {
  using namespace std::chrono_literals;
  CHECK(!cs::surplus(8, 8, 16, 8, 60s - 1ms, false));
  CHECK(!cs::surplus(8, 7, 16, 8, 60s, true));
  CHECK(cs::surplus(8, 8, 21, 8, 60s, false));
  CHECK(!cs::surplus(8, 8, 13, 8, 60s, false));
  CHECK(cs::surplus(3, 3, 9, 8, 60s, false));
  CHECK(!cs::surplus(8, 8, 8, 8, 60s, false));
  CHECK(cs::surplus(8, 8, 8, 8, 60s, true));
}

TEST(gpu_copyslab_com_and_submission_retirement_gate_replacement) {
  using cs::Phase;
  using cs::Signal;
  using Tag = gpu::shadow::com::ComHold<Signal>;
  gpu::host::Retirement queue;
  auto place = std::make_shared<cs::Placement>();
  auto owner = std::make_shared<Signal>(place, Phase::Held, Phase::Parked);
  auto copy = owner;
  void* tag = nullptr;
  const bool held_tag = Tag::hold(Signal(place, Phase::Releasing, Phase::Destroyed), [&](void* data) {
    tag = data;
    (void)Tag::add_ref(tag);
    return true;
  });
  REQUIRE(held_tag);
  const auto alone = [](ID3D12Resource*) { return u32{1}; };
  const auto shared = [](ID3D12Resource*) { return u32{2}; };
  owner.reset();
  const auto held = cs::may_release(place, queue, nullptr, alone);
  CHECK(!held);
  copy.reset();
  const auto referenced = cs::may_release(place, queue, nullptr, shared);
  CHECK(!referenced);

  auto guard = queue.enter_submit_guard();
  const auto submitting = cs::may_release(place, queue, nullptr, alone);
  CHECK(!submitting);
  const u64 stamp = std::move(guard).advance_started();
  const auto pending = cs::may_release(place, queue, nullptr, alone);
  CHECK(!pending);
  queue.finished.store(stamp);
  queue.bury(stamp);
  // A descriptor acquired a reference while the submission ran. Recheck and retire again.
  const auto reacquired = cs::may_release(place, queue, nullptr, shared);
  CHECK(!reacquired);
  CHECK(place->phase.load() == Phase::Parked);
  const auto ready = cs::may_release(place, queue, nullptr, alone);
  CHECK(ready);

  // A count of one alone never proves that the resource was destroyed.
  const auto before_destroy = cs::may_replace(place, queue);
  CHECK(!before_destroy);
  const u64 late = queue.enter_submit_guard().advance_started();
  const auto remaining = Tag::release(tag);
  CHECK(remaining == 0);
  const auto before_retirement = cs::may_replace(place, queue);
  CHECK(!before_retirement);
  queue.finished.store(late);
  queue.bury(late);
  const auto retired = cs::may_replace(place, queue);
  CHECK(retired);
}
