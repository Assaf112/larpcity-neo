#include "larp/gpu/sampler.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <limits>

#if defined(_WIN32)
#include <d3d12.h>
#endif

namespace larp::gpu::sampler {

#if defined(_WIN32)
static_assert(sizeof(HostDesc) == sizeof(D3D12_SAMPLER_DESC));
static_assert(offsetof(HostDesc, filter) == offsetof(D3D12_SAMPLER_DESC, Filter));
static_assert(offsetof(HostDesc, address_w) == offsetof(D3D12_SAMPLER_DESC, AddressW));
static_assert(offsetof(HostDesc, max_anisotropy) == offsetof(D3D12_SAMPLER_DESC, MaxAnisotropy));
static_assert(offsetof(HostDesc, border_color) == offsetof(D3D12_SAMPLER_DESC, BorderColor));
static_assert(offsetof(HostDesc, max_lod) == offsetof(D3D12_SAMPLER_DESC, MaxLOD));
#endif

namespace {

// D3D12_MIP_LOD_BIAS_MIN and D3D12_MIP_LOD_BIAS_MAX.
constexpr f32 kBiasMin = -16.0f, kBiasMax = 15.99f;
constexpr f32 kLodLimit = std::numeric_limits<f32>::max();

// A console address mode (1 ... 5) as the host's, else clamp.
i32 address_mode(u32 mode) noexcept { return mode >= 1 && mode <= 5 ? static_cast<i32>(mode) : 3; }

// A console comparison function (1 ... 8) as the host's, else never.
i32 comparison_func(u32 func) noexcept { return func >= 1 && func <= 8 ? static_cast<i32>(func) : 1; }

// An LOD bound the host takes: NaN becomes `fallback`, infinities clamp.
f32 finite_lod(f32 value, f32 fallback) noexcept {
  return value != value ? fallback : std::clamp(value, -kLodLimit, kLodLimit);
}

// A border colour component the host takes: NaN becomes 0, the rest clamps to
// [0, 1].
f32 border_component(f32 value) noexcept { return value != value ? 0.0f : std::clamp(value, 0.0f, 1.0f); }

// The fields both forms share.
struct Fields {
  // Point 0, bilinear 1, anisotropic point 2, anisotropic bilinear 3.
  u32 mag, min;
  // None 0, point 1, linear 2.
  u32 mip;
  // Plain 0, minimum 1, maximum 2.
  u32 mode;
  // Host address modes.
  u32 address[3];
  u32 anisotropy;
  // Host comparison function.
  u32 compare;
  f32 min_lod, max_lod, bias;
  f32 border[4];

  [[nodiscard]] HostDesc host(bool aniso_point_mip) const noexcept {
    const auto linear = [](u32 f) { return u32{f == 1 || f == 3}; };
    const bool aniso = mag >= 2 || min >= 2;
    // The console compares when the instruction says so, with the sampler's
    // function; the host needs a comparison sampler for that. A sampler given
    // a real test (less ... greater-or-equal) is one; never, always and none
    // are plain samplers.
    constexpr u32 kLess = 2, kGreaterEqual = 7;
    const bool compares = compare >= kLess && compare <= kGreaterEqual;
    const u32 reduction = mode == 1 ? 2 : mode == 2 ? 3 : u32{compares};
    // Anisotropic with point mips where the host can (D3D12_OPTIONS19's
    // AnisoFilterWithPointMipSupported), else with linear mips, the nearest
    // legal filter.
    const u32 filter = aniso ? 0x54 | u32{mip == 2 || !aniso_point_mip} : linear(min) << 4 | linear(mag) << 2 | u32{mip == 2};
    const f32 lod_min = finite_lod(min_lod, 0.0f);
    HostDesc d{};
    d.filter = static_cast<i32>(reduction << 7 | filter);
    d.address_u = address_mode(address[0]);
    d.address_v = address_mode(address[1]);
    d.address_w = address_mode(address[2]);
    d.mip_lod_bias = bias != bias ? 0.0f : std::clamp(bias, kBiasMin, kBiasMax);
    d.max_anisotropy = aniso ? std::clamp<u32>(anisotropy, 1, 16) : 1;
    // Only a comparison sampler has a function; the others take never.
    d.comparison_func = reduction == 1 ? comparison_func(compare) : 1;
    std::transform(border, border + 4, d.border_color, border_component);
    d.min_lod = lod_min;
    // Without a mip filter the console samples mip 0 only.
    d.max_lod = mip == 0 ? lod_min : std::max(finite_lod(max_lod, lod_min), lod_min);
    return d;
  }
};

}  // namespace

HostDesc console(const std::array<u32, 27>& w, bool aniso_point_mip) noexcept {
  const auto f = [&](usize i) { return std::bit_cast<f32>(w[i]); };
  Fields x{};
  x.mag = w[1];
  x.min = w[2];
  x.mip = w[3];
  x.mode = w[5];
  x.address[0] = w[6];
  x.address[1] = w[7];
  x.address[2] = w[8];
  x.min_lod = f(9);
  x.max_lod = f(10);
  x.bias = f(11);
  x.anisotropy = w[13];
  x.compare = w[16];
  for (usize i = 0; i < 4; ++i) x.border[i] = f(17 + i);
  return x.host(aniso_point_mip);
}

}  // namespace larp::gpu::sampler
