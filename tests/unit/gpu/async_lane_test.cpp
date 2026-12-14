// Unit tests for D3D12 compute-queue barrier eligibility predicates in async_lane.
#include <d3d12.h>

#include "check.h"
#include "larp/gpu/async_lane.h"

namespace al = larp::gpu::async_lane::detail;

TEST(async_lane_compute_legacy_state_eligibility) {
  CHECK(al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_COMMON));
  CHECK(al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
  CHECK(al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
  CHECK(al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_COPY_DEST));
  CHECK(al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_COPY_SOURCE));
  CHECK(al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE));
  // Graphics-only states must remain rejected on a compute queue.
  CHECK(!al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_RENDER_TARGET));
  CHECK(!al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_DEPTH_WRITE));
  CHECK(!al::compute_legacy_state_ok(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
}

TEST(async_lane_compute_enhanced_sync_and_access_eligibility) {
  CHECK(al::compute_sync_ok(D3D12_BARRIER_SYNC_NONE));
  CHECK(al::compute_sync_ok(D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_COPY));
  CHECK(al::compute_sync_ok(D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW));
  CHECK(al::compute_sync_ok(D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE));
  CHECK(!al::compute_sync_ok(D3D12_BARRIER_SYNC_PIXEL_SHADING));
  CHECK(!al::compute_sync_ok(D3D12_BARRIER_SYNC_RENDER_TARGET));

  CHECK(al::compute_access_ok(D3D12_BARRIER_ACCESS_COMMON));
  CHECK(al::compute_access_ok(static_cast<unsigned int>(D3D12_BARRIER_ACCESS_NO_ACCESS)));
  CHECK(al::compute_access_ok(D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_SHADER_RESOURCE));
  CHECK(al::compute_access_ok(D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ));
  CHECK(!al::compute_access_ok(D3D12_BARRIER_ACCESS_RENDER_TARGET));
  CHECK(!al::compute_access_ok(D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE));
}

TEST(async_lane_compute_texture_layout_eligibility) {
  CHECK(al::compute_texture_layout_ok(static_cast<unsigned int>(D3D12_BARRIER_LAYOUT_UNDEFINED)));
  CHECK(al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_COMMON));
  CHECK(al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS));
  CHECK(al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_SHADER_RESOURCE));
  CHECK(al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_COPY_SOURCE));
  CHECK(al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_COPY_DEST));
  CHECK(al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS));
  // Graphics-only layouts must remain rejected.
  CHECK(!al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_RENDER_TARGET));
  CHECK(!al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE));
  CHECK(!al::compute_texture_layout_ok(D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS));
}
