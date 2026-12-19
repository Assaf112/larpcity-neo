// Depth-plane descriptor leases adapted from larp-more-better v0.6.3 (af6892c),
// crates/larp-gpu/src/host.rs and descriptor/host.rs. Based on CuddlyBlanket's
// larp-frontier (GPL-3.0-or-later).
#pragma once

#include <bitset>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "larp/core/base.h"

struct ID3D12DescriptorHeap;

namespace larp::gpu::host {

inline constexpr u32 kPlaneViews = 256;

struct PlaneHeap {
  std::shared_ptr<ID3D12DescriptorHeap> heap;
  usize cpu = 0;
  u64 gpu = 0;
  u32 step = 0;
};

class PlaneRing {
 public:
  explicit PlaneRing(PlaneHeap heap) : views(std::move(heap)) {}
  const PlaneHeap views;

 private:
  friend class PlaneLease;
  std::mutex mu_;
  std::bitset<kPlaneViews> held_;
  u32 next_ = 0;
};

// One whole pass, including all slices and mips. The recording and then the
// submission retirement queue own the lease, so a held slot is never reusable.
class PlaneLease {
 public:
  PlaneLease() = default;
  PlaneLease(const PlaneLease&) = delete;
  PlaneLease& operator=(const PlaneLease&) = delete;
  ~PlaneLease() {
    if (!ring_) return;
    std::lock_guard lock(ring_->mu_);
    for (const u16 slot : slots_) ring_->held_.reset(slot);
  }

  [[nodiscard]] bool take(const std::shared_ptr<PlaneRing>& ring, u32 count) {
    if (ring_ || !ring || !ring->views.heap || !ring->views.step || !count || count > kPlaneViews) return false;
    std::lock_guard lock(ring->mu_);
    if (kPlaneViews - ring->held_.count() < count) return false;
    slots_.reserve(count);
    for (u32 k = 0; slots_.size() < count; ++k) {
      const u32 at = (ring->next_ + k) % kPlaneViews;
      if (!ring->held_.test(at)) slots_.push_back(static_cast<u16>(at));
    }
    for (const u16 slot : slots_) ring->held_.set(slot);
    ring->next_ = (slots_.back() + 1u) % kPlaneViews;
    ring_ = ring;
    return true;
  }

  PlaneHeap overflow;
  [[nodiscard]] const PlaneHeap& views() const noexcept { return ring_ ? ring_->views : overflow; }
  [[nodiscard]] u32 slot(u32 index) const noexcept { return ring_ ? slots_[index] : index; }

 private:
  std::shared_ptr<PlaneRing> ring_;
  std::vector<u16> slots_;
};

}  // namespace larp::gpu::host
