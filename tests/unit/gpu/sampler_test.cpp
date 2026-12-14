// Neo's upstream/6531 (larp-gpu sampler.rs's tests): the console's sampler description in the host's bounds,
// and anisotropic filters with point mips where the host can.
#include <array>
#include <bit>
#include <limits>

#include "check.h"
#include "larp/gpu/sampler.h"

using namespace larp;
namespace sp = larp::gpu::sampler;

namespace {

constexpr f32 kNan = std::numeric_limits<f32>::quiet_NaN();
constexpr f32 kInf = std::numeric_limits<f32>::infinity();
constexpr f32 kMax = std::numeric_limits<f32>::max();
constexpr i32 kNever = 1, kLessEqual = 4;
constexpr i32 kClamp = 3, kWrap = 1, kBorder = 4, kMirrorOnce = 5;

u32 bits(f32 v) { return std::bit_cast<u32>(v); }

}  // namespace

TEST(gpu_sampler_console_descriptions_decode) {
  std::array<u32, 27> w{};
  w[1] = 1;  // bilinear magnification
  w[2] = 0;  // point minification
  w[3] = 2;  // linear mips
  w[6] = w[7] = w[8] = 3;
  w[10] = bits(1000.0f);
  const auto d = sp::console(w, true);
  CHECK(d.filter == 0x5);  // min point, mag and mip linear
  CHECK(d.address_w == kClamp && d.max_lod == 1000.0f);
  w[16] = 4;  // a less-or-equal test makes a comparison sampler; never and always do not
  CHECK(sp::console(w, true).filter == 0x85);
  CHECK(sp::console(w, true).comparison_func == kLessEqual);
  w[16] = 1;
  CHECK(sp::console(w, true).filter == 0x5);
  w[16] = 8;
  CHECK(sp::console(w, true).filter == 0x5);
  CHECK(sp::console(w, true).comparison_func == kNever);
}

TEST(gpu_sampler_anisotropy_is_clamped_to_d3d12_limits) {
  std::array<u32, 27> w{};
  w[1] = 2;  // anisotropic magnification
  const u32 cases[][2] = {{0, 1}, {1, 1}, {16, 16}, {17, 16}};
  for (const auto& c : cases) {
    w[13] = c[0];
    CHECK(sp::console(w, true).max_anisotropy == c[1]);
  }
  w[1] = 1;  // non-anisotropic filters always use the D3D12 minimum
  w[13] = 17;
  CHECK(sp::console(w, true).max_anisotropy == 1);
  w[1] = 3;
  w[2] = 3;
  const u32 both[][2] = {{0, 1}, {1, 1}, {16, 16}, {17, 16}};
  for (const auto& c : both) {
    w[13] = c[0];
    CHECK(sp::console(w, true).max_anisotropy == c[1]);
  }
  w[1] = w[2] = 1;
  w[13] = 16;
  CHECK(sp::console(w, true).max_anisotropy == 1);
}

TEST(gpu_sampler_anisotropic_keeps_point_mips_where_the_host_can) {
  std::array<u32, 27> w{};
  w[1] = 3;  // anisotropic bilinear magnification
  w[2] = 3;  // and minification
  w[13] = 8;
  struct Case {
    u32 mip;
    bool supported;
    i32 filter;
  };
  const Case cases[] = {{1, true, 0x54}, {1, false, 0x55}, {2, true, 0x55},
                        {2, false, 0x55}, {0, true, 0x54}, {0, false, 0x55}};
  for (const Case& c : cases) {
    w[3] = c.mip;
    const auto d = sp::console(w, c.supported);
    CHECK(d.filter == c.filter);
    CHECK(d.max_anisotropy == 8);
  }
  w[3] = 1;
  w[16] = 4;  // less or equal: a comparison sampler
  CHECK(sp::console(w, true).filter == 0xd4);
  CHECK(sp::console(w, false).filter == 0xd5);
  w[16] = 0;
  w[5] = 2;  // maximum reduction
  CHECK(sp::console(w, true).filter == 0x1d4);
  CHECK(sp::console(w, false).filter == 0x1d5);
  w[5] = 1;  // minimum reduction
  CHECK(sp::console(w, true).filter == 0x154);
  CHECK(sp::console(w, false).filter == 0x155);
}

TEST(gpu_sampler_mip_none_clamps_to_min_lod_and_inverted_lod_range_clamps) {
  std::array<u32, 27> w{};
  const auto lods = [&](f32 lo, f32 hi) {
    w[9] = bits(lo);
    w[10] = bits(hi);
    const auto d = sp::console(w, true);
    return std::array<f32, 2>{d.min_lod, d.max_lod};
  };
  w[3] = 0;  // mip none
  CHECK((lods(3.0f, 8.0f) == std::array<f32, 2>{3.0f, 3.0f}));
  CHECK((lods(kNan, 8.0f) == std::array<f32, 2>{0.0f, 0.0f}));
  CHECK((lods(kInf, 8.0f) == std::array<f32, 2>{kMax, kMax}));
  w[3] = 2;  // linear mips
  CHECK((lods(4.0f, 1.0f) == std::array<f32, 2>{4.0f, 4.0f}));
  CHECK((lods(kNan, kInf) == std::array<f32, 2>{0.0f, kMax}));
  CHECK((lods(2.5f, kNan) == std::array<f32, 2>{2.5f, 2.5f}));
  CHECK((lods(-kInf, -kInf) == std::array<f32, 2>{-kMax, -kMax}));
}

TEST(gpu_sampler_bias_address_and_comparison_stay_in_host_bounds) {
  std::array<u32, 27> w{};
  w[6] = 0;
  w[7] = 6;
  w[8] = 3;
  w[11] = bits(24.0f);
  w[16] = 99;
  auto d = sp::console(w, true);
  CHECK(d.mip_lod_bias == 15.99f);
  CHECK(d.address_u == kClamp && d.address_v == kClamp && d.address_w == kClamp);
  CHECK(d.comparison_func == kNever);

  w[11] = bits(-24.0f);
  w[5] = 1;   // minimum reduction
  w[16] = 4;  // less-or-equal, ignored unless the reduction is a comparison
  d = sp::console(w, true);
  CHECK(d.mip_lod_bias == -16.0f);
  CHECK(d.comparison_func == kNever);

  w[11] = bits(kNan);
  w[5] = 0;  // plain, a comparison sampler from the test
  w[6] = 1;
  w[7] = 4;
  w[8] = 5;
  w[16] = 4;
  d = sp::console(w, true);
  CHECK(d.mip_lod_bias == 0.0f);
  CHECK(d.address_u == kWrap && d.address_v == kBorder && d.address_w == kMirrorOnce);
  CHECK(d.comparison_func == kLessEqual);
}

TEST(gpu_sampler_comparison_func_rejects_out_of_range_values) {
  std::array<u32, 27> w{};
  for (u32 valid = 2; valid <= 7; ++valid) {
    w[16] = valid;
    const auto d = sp::console(w, true);
    CHECK(d.comparison_func == static_cast<i32>(valid));
    CHECK(((d.filter >> 7) & 3) == 1);
  }
  for (const u32 invalid : {0u, 1u, 8u, 9u, 10u, 0xffffffffu}) {
    w[16] = invalid;
    const auto d = sp::console(w, true);
    CHECK(d.comparison_func == kNever);
    CHECK(((d.filter >> 7) & 3) == 0);
  }
}

TEST(gpu_sampler_border_color_components_sanitize_nan_inf_and_out_of_range) {
  std::array<u32, 27> w{};
  w[6] = w[7] = w[8] = 4;
  const f32 raw[4] = {kNan, -kInf, kInf, 2.5f};
  for (usize i = 0; i < 4; ++i) w[17 + i] = bits(raw[i]);
  auto d = sp::console(w, true);
  CHECK(d.address_u == kBorder && d.address_v == kBorder && d.address_w == kBorder);
  CHECK(d.border_color[0] == 0.0f && d.border_color[1] == 0.0f && d.border_color[2] == 1.0f &&
        d.border_color[3] == 1.0f);
  const f32 fine[4] = {-0.25f, 0.0f, 0.5f, 1.0f};
  for (usize i = 0; i < 4; ++i) w[17 + i] = bits(fine[i]);
  d = sp::console(w, true);
  CHECK(d.border_color[0] == 0.0f && d.border_color[1] == 0.0f && d.border_color[2] == 0.5f &&
        d.border_color[3] == 1.0f);
}
