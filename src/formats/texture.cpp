// Console GPU texture layouts. Ported from larp-formats texture.rs (as
// released, commit 06c7b857); the
// algorithm follows AMD's address library (addrlib, MIT), whose notice is
// kept in larp/formats/texture.h.
//
// Integer arithmetic mirrors the Rust release build: plain +, -, * and
// shifts on unsigned types (wrapping), checked where the Rust uses
// checked_*. Where the Rust could panic (an index out of bounds), the
// comment says so and an Error with site kSiteInternal comes back instead.
#include "larp/formats/texture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <utility>

namespace larp::tex {

namespace {

constexpr std::unexpected<Error> fail(TexError e) noexcept {
  switch (e) {
    case TexError::Invalid:
      return err(Errc::Malformed, 0, static_cast<u16>(e));
    case TexError::Unsupported:
      return err(Errc::Unsupported, 0, static_cast<u16>(e));
    case TexError::TooSmall:
      break;
  }
  return err(Errc::OutOfRange, 0, static_cast<u16>(TexError::TooSmall));
}

constexpr std::unexpected<Error> fail_internal() noexcept { return err(Errc::OutOfRange, 0, kSiteInternal); }

// Rust's u32::div_ceil and next_multiple_of; `b` is never 0 here (element
// blocks are 1 or 4, alignments and block dimensions are powers of two).
constexpr u32 div_ceil(u32 a, u32 b) noexcept { return a / b + (a % b != 0 ? 1u : 0u); }
constexpr u32 next_multiple_of(u32 v, u32 m) noexcept {
  const u32 r = v % m;
  return r == 0 ? v : v + (m - r);
}
constexpr u64 next_multiple_of64(u64 v, u64 m) noexcept {
  const u64 r = v % m;
  return r == 0 ? v : v + (m - r);
}

// Elements along one side of mip `mip`, as data and copies see it: texels
// halve rounding down (to at least 1), then round up to whole elements.
// `mip` is below 16 (kMaxMips).
constexpr u32 dim(u32 texels, u32 mip, u32 block) noexcept {
  return div_ceil(std::max(texels >> (mip & 31), u32{1}), block);
}

// Elements along one side of mip `mip` for placement (padding, tail,
// offsets): addrlib halves mip 0's elements rounding up, which can be one
// more than dim() for odd sizes.
constexpr u32 padded_dim(u32 texels, u32 mip, u32 block) noexcept {
  return div_ceil(div_ceil(std::max(texels, u32{1}), block), u32{1} << (mip & 31));
}

// Micro tile (256 bytes) patterns by log2 of the element size: for each
// address bit, the element coordinate bit it takes (`x0`, `y1`, `z0`...),
// `--` for the bits inside an element. Thin `S`, thin `D`, thick `S`
// (also the `D` 3D modes). From addrlib's `GFX10_SW_256_S_RBPLUS`,
// `GFX10_SW_256_D_RBPLUS` and `GFX10_SW_4K_S3_RBPLUS` patterns; the larger
// blocks add bits Y, X (thin) or Y, X, Z (thick) in turn.
constexpr char kMicro[3][5][17] = {
    {
        "x0x1x2x3y0y1y2y3",
        "--x0x1x2y0y1y2x3",
        "----x0x1y0y1y2x2",
        "------x0y0y1x1x2",
        "--------y0y1x0x1",
    },
    {
        "x0x1x2y1y0y2x3y3",
        "--x0x1x2y0y1y2x3",
        "----x0x1y0y1x2y2",
        "------x0y0x1x2y1",
        "--------x0y0x1y1",
    },
    {
        "x0x1z0y0z1y1x2z2",
        "--x0z0y0z1y1x1z2",
        "----x0y0z0y1x1z1",
        "------x0z0y0x1z1",
        "--------z0y0x0z1",
    },
};

struct AxisPattern {
  std::array<std::array<u8, 8>, 3> bits{};
  std::array<u8, 3> len{};
};

// Parses `kMicro[kind][element_log2]` + macro-tile high bits `8..block_log2-1` at compile time
// and proves that element byte bits + X/Y/Z coordinate bits form an exact bijection onto [0, block_log2).
consteval AxisPattern build_pattern(usize kind, u32 element_log2, u32 block_log2) {
  if (kind >= 3 || element_log2 >= 5 || (block_log2 != 8 && block_log2 != 12 && block_log2 != 16))
    throw "invalid swizzle pattern parameters";
  AxisPattern p{};
  std::array<u16, 3> assigned_idx_mask{};
  const char* micro = kMicro[kind][element_log2];
  for (u32 bit = 0; bit < 8; ++bit) {
    const char axis_name = micro[2 * bit];
    const char idx_char = micro[2 * bit + 1];
    if (bit < element_log2) {
      if (axis_name != '-' || idx_char != '-') throw "intra-element bit must be '--'";
      continue;
    }
    if (axis_name != 'x' && axis_name != 'y' && axis_name != 'z') throw "missing coordinate bit in micro pattern";
    if (idx_char < '0' || idx_char > '7') throw "invalid coordinate bit index";
    const usize axis = static_cast<usize>(axis_name - 'x');
    const u8 index = static_cast<u8>(idx_char - '0');
    if ((assigned_idx_mask[axis] & (u16{1} << index)) != 0) throw "duplicate axis coordinate bit index";
    assigned_idx_mask[axis] |= static_cast<u16>(u16{1} << index);
    p.bits[axis][index] = static_cast<u8>(bit);
    if (index + 1 > p.len[axis]) p.len[axis] = static_cast<u8>(index + 1);
  }
  for (usize axis = 0; axis < 3; ++axis) {
    if (assigned_idx_mask[axis] != (u16{1} << p.len[axis]) - 1)
      throw "non-contiguous coordinate bit indices in micro pattern";
  }
  constexpr usize kOrder[3] = {1, 0, 2};
  const usize order_len = kind == 2 ? 3 : 2;
  usize k = 0;
  for (u32 bit = 8; bit < block_log2; ++bit, ++k) {
    const usize axis = kOrder[k % order_len];
    if (p.len[axis] >= 8) throw "axis exceeds 8 coordinate bits";
    p.bits[axis][p.len[axis]++] = static_cast<u8>(bit);
  }

  // Formal RDNA2 address-bit bijection check:
  // {0..element_log2-1}, X bits, Y bits, Z bits must be pairwise disjoint and partition {0..block_log2-1}.
  const u32 elem_mask = (u32{1} << element_log2) - 1;
  u32 used_mask = elem_mask;
  for (usize axis = 0; axis < 3; ++axis) {
    for (u8 i = 0; i < p.len[axis]; ++i) {
      const u32 bit_mask = u32{1} << p.bits[axis][i];
      if ((used_mask & bit_mask) != 0) throw "RDNA2 address-bit collision (not injective)";
      used_mask |= bit_mask;
    }
  }
  if (used_mask != (u32{1} << block_log2) - 1) throw "RDNA2 address bits incomplete (not surjective)";
  return p;
}

template <usize Cap>
consteval std::array<u16, Cap> spread_axis(const std::array<u8, 8>& bits, u8 bit_count) {
  const usize count = usize{1} << bit_count;
  if (count > Cap) throw "axis spread exceeds fixed table capacity";
  std::array<u16, Cap> out{};
  for (u8 i = 0; i < bit_count; ++i) {
    const u32 bit_val = u32{1} << bits[i];
    if (bit_val > 0xFFFFu) throw "block byte offset overflows u16";
    const usize step = usize{1} << i;
    for (usize c = 0; c < step; ++c) out[step + c] = static_cast<u16>(out[c] | static_cast<u16>(bit_val));
  }
  return out;
}

constexpr u32 kMaxMips = 16;

// The largest width, height and depth (or array size) accepted, in texels.
// GFX10's image descriptors hold at most 16384 texels per side, so no
// texture the GPU can use is refused. The bound also keeps every size
// computed below within u64 (and its u32 steps), which unchecked values
// from a title would otherwise overflow.
constexpr u32 kMaxExtent = u32{1} << 14;

// 256-byte micro tile dimensions by log2 element size, 2D and 3D.
constexpr u32 kBlock256_2d[5][2] = {{16, 16}, {16, 8}, {8, 8}, {8, 4}, {4, 4}};
constexpr u32 kBlock256_3d[5][3] = {{8, 4, 8}, {4, 4, 8}, {4, 4, 4}, {4, 2, 4}, {2, 2, 4}};
constexpr u32 kBlock1k_3d[5][3] = {{16, 8, 8}, {8, 8, 8}, {8, 8, 4}, {8, 4, 4}, {4, 4, 4}};

constexpr bool in_range(u32 v, u32 lo, u32 hi) noexcept { return v >= lo && v <= hi; }

constexpr std::optional<usize> checked_mul(usize a, usize b) noexcept {
  if (a != 0 && b > std::numeric_limits<usize>::max() / a) return std::nullopt;
  return a * b;
}
constexpr std::optional<usize> checked_add(usize a, usize b) noexcept {
  if (b > std::numeric_limits<usize>::max() - a) return std::nullopt;
  return a + b;
}

struct Run {
  usize tiled;
  usize linear;
  usize len;
};

}  // namespace

namespace detail {

// Coalesced multi-row strip geometry inside a macro-tile.
enum class StripKind : u8 {
  // 4 consecutive rows x 16 bytes form one contiguous 64-byte cache line
  // (all 5 thin Standard `_S` element sizes, plus 2B and 4B Display `_D`).
  Rows4x16,
  // 2 consecutive rows x 32 bytes form one contiguous 64-byte cache line
  // (16B Display `_D`).
  Rows2x32,
  // 2 consecutive rows x 16 bytes form one contiguous 32-byte chunk (8B
  // Display `_D`).
  Rows2x16,
  // One row at a time in `run_bytes` chunks.
  SingleRow,
};

// Compile-time per-axis byte offsets and macro-tile copy plan for one
// (kind, element_log2, block_log2) combination. Zero heap allocations.
struct SwizzleTable {
  std::array<u16, 256> x_off{};
  std::array<u16, 256> y_off{};
  std::array<u16, 32> z_off{};
  // Direct byte offset inside a macro-tile of each contiguous X run: x_off[c * run_elems].
  std::array<u16, 256> col_bytes{};
  std::array<u16, 3> axis_len{};
  u16 col_count = 0;
  u8 run_bytes = 0;
  u8 run_elems = 0;
  u8 run_elems_log2 = 0;
  // Number of consecutive column strips (1, 2, or 4) whose tiled strip blocks
  // lie contiguously in memory (e.g. 4 x 64B = 256B micro-tile on BC1/BC7 `_S`).
  u8 super_group = 1;
  StripKind strip = StripKind::SingleRow;
};

}  // namespace detail

namespace {

using detail::StripKind;
using detail::SwizzleTable;

consteval SwizzleTable build_table(usize kind, u32 element_log2, u32 block_log2) {
  SwizzleTable t{};
  const AxisPattern pat = build_pattern(kind, element_log2, block_log2);
  const usize bw = usize{1} << pat.len[0];
  const usize bh = usize{1} << pat.len[1];
  const usize bz = usize{1} << pat.len[2];
  const usize elem_bytes = usize{1} << element_log2;
  if (bw * bh * bz * elem_bytes != (usize{1} << block_log2)) throw "macro-tile element count mismatch";

  t.x_off = spread_axis<256>(pat.bits[0], pat.len[0]);
  t.y_off = spread_axis<256>(pat.bits[1], pat.len[1]);
  t.z_off = spread_axis<32>(pat.bits[2], pat.len[2]);
  t.axis_len = {static_cast<u16>(bw), static_cast<u16>(bh), static_cast<u16>(bz)};

  usize run_elems = 1;
  while (run_elems * 2 <= bw && usize{t.x_off[run_elems]} == run_elems * elem_bytes) run_elems *= 2;
  usize run_bytes = run_elems * elem_bytes;
  bool runs_valid = (run_bytes == 4 || run_bytes == 8 || run_bytes == 16 || run_bytes == 32) && bw % run_elems == 0;
  if (runs_valid) {
    for (usize c = 0; c < bw / run_elems && runs_valid; ++c) {
      const u32 base = t.x_off[c * run_elems];
      if (base % run_bytes != 0) runs_valid = false;
      for (usize k = 0; k < run_elems && runs_valid; ++k) {
        if (t.x_off[c * run_elems + k] != base + static_cast<u32>(k * elem_bytes)) runs_valid = false;
      }
    }
    for (usize y = 0; y < bh; ++y) runs_valid = runs_valid && (t.y_off[y] % run_bytes == 0);
    for (usize z = 0; z < bz; ++z) runs_valid = runs_valid && (t.z_off[z] % run_bytes == 0);
  }
  if (!runs_valid) throw "every RDNA2 addressable swizzle table must have aligned 4..32B runs";

  const usize cols = bw / run_elems;
  if (cols > t.col_bytes.size()) throw "col_bytes overflow";
  for (usize c = 0; c < cols; ++c) t.col_bytes[c] = t.x_off[c * run_elems];
  t.col_count = static_cast<u16>(cols);

  const auto matches_strip = [&](usize rows, usize strip_bytes) {
    if (!(run_bytes * rows == strip_bytes && bh >= rows && bh % rows == 0)) return false;
    for (usize c = 0; c < cols; ++c) {
      if (t.col_bytes[c] % strip_bytes != 0) return false;
    }
    for (usize y = 0; y < bh; y += rows) {
      const u32 base = t.y_off[y];
      if (base % strip_bytes != 0) return false;
      for (usize k = 1; k < rows; ++k) {
        if (t.y_off[y + k] != base + static_cast<u32>(k * run_bytes)) return false;
      }
    }
    return true;
  };

  usize strip_bytes = 0;
  if (run_bytes == 16 && matches_strip(4, 64)) {
    t.strip = StripKind::Rows4x16;
    strip_bytes = 64;
  } else if (run_bytes == 32 && matches_strip(2, 64)) {
    t.strip = StripKind::Rows2x32;
    strip_bytes = 64;
  } else if (run_bytes == 16 && matches_strip(2, 32)) {
    t.strip = StripKind::Rows2x16;
    strip_bytes = 32;
  } else {
    t.strip = StripKind::SingleRow;
  }

  if (strip_bytes != 0) {
    const auto matches_super = [&](usize group) {
      if (cols < group || cols % group != 0) return false;
      for (usize g = 0; g < cols; g += group) {
        const u32 base = t.col_bytes[g];
        for (usize k = 1; k < group; ++k) {
          if (t.col_bytes[g + k] != base + static_cast<u32>(k * strip_bytes)) return false;
        }
      }
      return true;
    };
    if (matches_super(4)) {
      t.super_group = 4;
    } else if (matches_super(2)) {
      t.super_group = 2;
    }
  }

  if (!std::has_single_bit(run_elems)) throw "run_elems must be a power of two";
  t.run_bytes = static_cast<u8>(run_bytes);
  t.run_elems = static_cast<u8>(run_elems);
  t.run_elems_log2 = static_cast<u8>(std::countr_zero(run_elems));
  return t;
}

consteval auto build_all_swizzle_tables() {
  std::array<std::array<std::array<SwizzleTable, 3>, 5>, 3> all{};
  for (usize k = 0; k < 3; ++k) {
    for (u32 e = 0; e < 5; ++e) {
      for (u32 b = 0; b < 3; ++b) all[k][e][b] = build_table(k, e, 8 + 4 * b);
    }
  }
  return all;
}

// All 45 tables (3 kinds x 5 element sizes x {256B, 4KiB, 64KiB}) synthesized and verified at compile time.
constexpr auto kSwizzleTables = build_all_swizzle_tables();

consteval bool verify_strip_run_specialization_domain() {
  for (usize k = 0; k < 3; ++k) {
    for (usize e = 0; e < 5; ++e) {
      for (usize b = 0; b < 3; ++b) {
        const SwizzleTable& t = kSwizzleTables[k][e][b];
        switch (t.strip) {
          case StripKind::Rows4x16:
            if (t.run_bytes != 16) return false;
            break;
          case StripKind::Rows2x32:
            if (t.run_bytes != 32) return false;
            break;
          case StripKind::Rows2x16:
            if (t.run_bytes != 16) return false;
            break;
          case StripKind::SingleRow:
            if (t.run_bytes != 4 && t.run_bytes != 8 && t.run_bytes != 16 && t.run_bytes != 32) return false;
            break;
        }
      }
    }
  }
  return true;
}
static_assert(verify_strip_run_specialization_domain());

constexpr const SwizzleTable* swizzle_table(usize kind, u32 element_log2, u32 block_log2) noexcept {
  return &kSwizzleTables[kind][element_log2][(block_log2 - 8) / 4];
}

// One contiguous copy. The Rust indexes slices here and panics when a
// range leaves its buffer; this returns false instead and copies nothing.
bool copy_run(bool detile, std::span<const u8> src, std::span<u8> dst, usize tiled, usize linear, usize len) noexcept {
  const usize from = detile ? tiled : linear;
  const usize to = detile ? linear : tiled;
  if (from > src.size() || len > src.size() - from) return false;
  if (to > dst.size() || len > dst.size() - to) return false;
  if (len != 0) std::memmove(dst.data() + to, src.data() + from, len);
  return true;
}

bool copy_runs(bool detile, std::span<const u8> src, std::span<u8> dst, std::span<const Run> runs, usize tiled_row,
               usize linear_row) noexcept {
  for (const Run& r : runs) {
    // usize sums wrap as in the Rust release build; copy_run checks them.
    if (!copy_run(detile, src, dst, tiled_row + r.tiled, linear_row + r.linear, r.len)) return false;
  }
  return true;
}

// A row of equal runs of N bytes is contiguous in linear memory, and each
// run is one aligned N-byte chunk of tiled memory: fixed-size copies. The
// same bytes move as with copy_runs (the Rust's as_chunks path).
template <usize N>
bool copy_chunks(bool detile, std::span<const u8> src, std::span<u8> dst, std::span<const Run> runs, usize tiled_row,
                 usize linear_row) noexcept {
  const std::span<const u8> lin_bound = detile ? std::span<const u8>(dst) : src;
  const usize tiled_len = detile ? src.size() : dst.size();
  if (linear_row > lin_bound.size() || runs.size() > (lin_bound.size() - linear_row) / N) return false;
  const u8* s = src.data();
  u8* d = dst.data();
  usize linear = linear_row;
  for (const Run& r : runs) {
    const usize tiled = tiled_row + r.tiled;
    if (tiled > tiled_len || N > tiled_len - tiled) return false;  // the Rust panics here
    u8 chunk[N];
    std::memcpy(chunk, s + (detile ? tiled : linear), N);
    std::memcpy(d + (detile ? linear : tiled), chunk, N);
    linear += N;
  }
  return true;
}

}  // namespace

Result<Layout> Layout::make(const Desc& desc) {
  const Desc d = desc;
  const std::optional<u32> block_log2 = d.swizzle.block_log2();
  if (!block_log2) return fail(TexError::Invalid);
  const u32 sw = d.swizzle.value;
  const bool valid = in_range(d.width, 1, kMaxExtent) && in_range(d.height, 1, kMaxExtent) &&
                     in_range(d.depth, 1, kMaxExtent) && in_range(d.mips, 1, kMaxMips) &&
                     std::has_single_bit(d.element_bytes) && d.element_bytes <= 16 && (d.block == 1 || d.block == 4) &&
                     std::has_single_bit(d.samples) && d.samples <= 8 &&
                     (d.samples == 1 || (d.dimension == Dimension::Tex2d && d.mips == 1)) &&
                     (d.dimension != Dimension::Tex1d || d.height == 1) &&
                     (d.dimension != Dimension::Tex3d || sw == 0 || sw == 5 || sw == 9 || sw == 17 || sw == 21 ||
                      in_range(sw, 24, 27));
  if (!valid) return fail(TexError::Invalid);
  if (*block_log2 == 0) return Layout::make_linear(d);
  return Layout::make_tiled(d, *block_log2);
}

// `HwlComputeSurfaceInfoLinear`: rows aligned to 256 bytes, mips packed
// smallest first, a 3D texture's depth slices each hold the chain.
Layout Layout::make_linear(const Desc& d) {
  const u64 bpe = d.element_bytes;
  const u32 align = 256 / d.element_bytes;
  const bool three_d = d.dimension == Dimension::Tex3d;
  Layout l;
  l.mips.reserve(d.mips);
  u64 at = 0;
  for (u32 i = d.mips; i-- > 0;) {
    const u32 h = padded_dim(d.height, i, d.block);
    const u32 pitch = next_multiple_of(padded_dim(d.width, i, d.block), align);
    l.mips.push_back(Mip{
        .width = dim(d.width, i, d.block),
        .height = dim(d.height, i, d.block),
        .depth = three_d ? dim(d.depth, i, 1) : 1,
        .pitch = pitch,
        .rows = h,
        .depth_pitch = three_d ? d.depth : 1,
        .offset = at,
        .tail = std::nullopt,
    });
    at += u64{pitch} * u64{h} * bpe;
  }
  std::reverse(l.mips.begin(), l.mips.end());
  l.desc = d;
  l.block = {align, 1, 1};
  l.block_log2_ = {static_cast<u8>(std::countr_zero(align)), 0, 0};
  l.thick = false;
  l.slices = d.depth;
  l.slice_size = at;
  l.size = at * u64{d.depth};
  l.alignment = 256;
  l.first_tail_mip = d.mips;
  return l;
}

Result<Layout> Layout::make_tiled(const Desc& d, u32 block_log2) {
  const u32 element_log2 = static_cast<u32>(std::countr_zero(d.element_bytes));  // 0..4
  const u64 bpe = d.element_bytes;
  const u64 block_bytes = u64{1} << block_log2;
  const bool three_d = d.dimension == Dimension::Tex3d;
  const bool is_thick = three_d && (d.swizzle.standard() || d.swizzle.display());
  std::array<u32, 3> blk;
  if (is_thick) {
    // ComputeThickBlockDimension. Thick modes have 4 KiB or 64 KiB blocks,
    // so block_log2 - 10 does not wrap.
    const u32 amp = (block_log2 - 10) / 3;
    const u32 rest = (block_log2 - 10) % 3;
    const u32* b = kBlock1k_3d[element_log2];
    blk = {b[0] << amp, b[1] << (amp + rest / 2), b[2] << (amp + (rest != 0 ? 1u : 0u))};
  } else {
    // ComputeThinBlockDimension. At least 2 elements: 256 bytes, 16-byte
    // elements, 8 samples.
    const u32 samples_log2 = static_cast<u32>(std::countr_zero(d.samples));
    const u32 elements_log2 = block_log2 - element_log2 - samples_log2;
    const bool wide = (samples_log2 & 1) == 0 || (block_log2 & 1) != 0;
    const u32 w = (elements_log2 + (wide ? 1u : 0u)) / 2;
    blk = {u32{1} << w, u32{1} << (elements_log2 - w), 1};
  }
  u32 n_slices = next_multiple_of(d.depth, blk[2]);
  // Mip depths placed by a thick layout (thin ones store depth as slices).
  const auto mip_depth = [&](u32 i) { return is_thick ? padded_dim(d.depth, i, 1) : u32{1}; };
  const auto depth_of = [&](u32 i) { return three_d ? dim(d.depth, i, 1) : u32{1}; };
  const auto width = [&](u32 i) { return dim(d.width, i, d.block); };
  const auto height = [&](u32 i) { return dim(d.height, i, d.block); };
  const bool can_address = !d.swizzle.xor_() && d.samples == 1;
  const SwizzleTable* table = nullptr;
  if (can_address) {
    const usize kind = is_thick ? 2 : (d.swizzle.display() ? 1 : 0);
    table = swizzle_table(kind, element_log2, block_log2);
    // row() and column() index the table with a coordinate inside the
    // block, which the Rust bounds-checks (a panic). The micro patterns and
    // the block dimensions agree for every mode, so this never fails; it is
    // what makes those lookups safe.
    for (usize axis = 0; axis < 3; ++axis) {
      if (table->axis_len[axis] != blk[axis]) return fail_internal();
    }
  }

  Layout l;
  std::vector<Mip>& out = l.mips;
  out.reserve(d.mips);
  u32 tail_first = d.mips;
  u64 chain = 0;
  if (d.mips == 1) {
    const u32 pitch = next_multiple_of(width(0), blk[0]);
    const u32 rows = next_multiple_of(height(0), blk[1]);
    out.push_back(Mip{
        .width = width(0),
        .height = height(0),
        .depth = depth_of(0),
        .pitch = pitch,
        .rows = rows,
        .depth_pitch = three_d ? n_slices : 1,
        .offset = 0,
        .tail = std::nullopt,
    });
    chain = u64{pitch} * u64{rows} * (is_thick ? u64{n_slices} : u64{1}) * bpe * u64{d.samples};
  } else {
    // GetMipTailDim: the largest mip the tail takes.
    std::array<u32, 3> tail_max = blk;
    if (is_thick) {
      switch (block_log2 % 3) {
        case 0:
          tail_max[1] >>= 1;
          break;
        case 1:
          tail_max[0] >>= 1;
          break;
        default:
          tail_max[2] >>= 1;
          break;
      }
    } else {
      tail_max[0] >>= 1;
    }
    // GetMaxNumMipsInTail; 256-byte blocks have no tail
    // (`ComputeSurfaceInfoMicroTiled`).
    const u32 effective = is_thick ? block_log2 - (block_log2 - 8) / 3 : block_log2;
    u32 max_in_tail;
    if (effective == 8)
      max_in_tail = 0;
    else if (effective >= 9 && effective <= 11)
      max_in_tail = 1 + (u32{1} << (effective - 9));
    else
      max_in_tail = effective - 4;
    // dsMipmapHtileFix: 8- and 16-bit depth enter the tail as 32-bit.
    std::array<u32, 3> fixed = tail_max;
    if (d.swizzle.z_order() && element_log2 <= 1) {
      const u32* b = kBlock256_2d[element_log2];
      fixed[0] /= b[0] / kBlock256_2d[2][0];
      fixed[1] /= b[1] / kBlock256_2d[2][1];
    }
    std::array<u64, kMaxMips> sizes{};
    for (u32 i = 0; i < d.mips; ++i) {
      const u32 w = padded_dim(d.width, i, d.block);
      const u32 h = padded_dim(d.height, i, d.block);
      if (w <= fixed[0] && h <= fixed[1] && (!is_thick || mip_depth(i) <= fixed[2]) && d.mips - i <= max_in_tail) {
        tail_first = i;
        chain += is_thick ? block_bytes : block_bytes / u64{blk[2]};
        break;
      }
      const u32 pitch = next_multiple_of(w, blk[0]);
      const u32 rows = next_multiple_of(h, blk[1]);
      const u32 depth = next_multiple_of(mip_depth(i), blk[2]);
      const u64 one = u64{pitch} * u64{rows} * bpe;
      const u64 mip_bytes = one * u64{depth};
      const u64 size = is_thick ? mip_bytes : one;
      chain += size;
      sizes[i] = size;
      out.push_back(Mip{
          .width = width(i),
          .height = height(i),
          .depth = depth_of(i),
          .pitch = pitch,
          .rows = rows,
          .depth_pitch = three_d ? depth : 1,
          .offset = 0,
          .tail = std::nullopt,
      });
    }
    // Standard mips from the smallest up, after the tail block. `mips` and
    // `sizes` hold tail_first entries each here.
    u64 at = tail_first < d.mips ? block_bytes : 0;
    for (usize i = tail_first; i-- > 0;) {
      out[i].offset = at;
      at += sizes[i];
    }
    const u32 micro[2] = {is_thick ? kBlock256_3d[element_log2][0] : kBlock256_2d[element_log2][0],
                          is_thick ? kBlock256_3d[element_log2][1] : kBlock256_2d[element_log2][1]};
    u32 pitch = tail_max[0];
    u32 rows = tail_max[1];
    for (u32 i = tail_first; i < d.mips; ++i) {
      // A tail starts at a mip with mips - i <= max_in_tail, so this does
      // not wrap, and m is at most 11.
      const u32 m = max_in_tail - 1 - (i - tail_first);
      const u32 offset_in_tail = m > 6 ? u32{16} << m : m << 8;
      // Address bits 8.. of the offset, odd ones x, even ones y.
      const auto bits = [&](u32 from) {
        u32 sum = 0;
        for (u32 b = 0; b < 6; ++b) sum += ((offset_in_tail >> (from + 2 * b)) & 1) << b;
        return sum;
      };
      u32 x = bits(9);
      u32 y = bits(8);
      if ((block_log2 & 1) != 0) {
        std::swap(x, y);
        if ((element_log2 & 1) != 0) {
          y = (y << 1) | (x & 1);
          x >>= 1;
        }
      }
      const u32 tx = x * micro[0];
      const u32 ty = y * micro[1];
      const u32 tz = 0;
      u32 tail_offset = offset_in_tail;
      if (is_thick) {
        if (table != nullptr) {
          // The Rust indexes the table here (a panic past its end).
          if (tx >= table->axis_len[0] || ty >= table->axis_len[1] || tz >= table->axis_len[2]) return fail_internal();
          tail_offset = u32{table->x_off[tx]} | u32{table->y_off[ty]} | u32{table->z_off[tz]};
        } else {
          tail_offset = 0;
          for (u32 b = 0; b < 6; ++b) {
            tail_offset += (((y >> b) & 1) << (8 + 3 * b)) | (((x >> b) & 1) << (9 + 3 * b));
          }
        }
      }
      out.push_back(Mip{
          .width = width(i),
          .height = height(i),
          .depth = depth_of(i),
          .pitch = pitch,
          .rows = rows,
          .depth_pitch = is_thick ? next_multiple_of(mip_depth(i), kBlock256_3d[element_log2][2]) : 1,
          .offset = 0,
          .tail = Tail{.offset = tail_offset, .x = tx, .y = ty, .z = tz},
      });
      pitch = std::max(pitch >> 1, micro[0]);
      rows = std::max(rows >> 1, micro[1]);
    }
  }
  // Thick 3D layouts pack each mip's own slabs contiguously, so `chain`
  // already covers the entire 3D chain (one logical slice).
  n_slices = is_thick ? 1 : n_slices / blk[2];
  l.table_ = table;
  l.block_log2_ = {static_cast<u8>(std::countr_zero(blk[0])), static_cast<u8>(std::countr_zero(blk[1])),
                   static_cast<u8>(std::countr_zero(blk[2]))};
  l.desc = d;
  l.block = blk;
  l.thick = is_thick;
  l.slices = n_slices;
  l.slice_size = chain;
  l.size = chain * u64{n_slices};
  l.alignment = block_bytes;
  l.first_tail_mip = tail_first;
  return l;
}

// The slice and the depth inside it for `z` (an array slice or a 3D depth
// slice).
Layout::Split Layout::split(u32 z) const noexcept {
  if (thick) {
    const u32 bz = block_log2_[2];
    return {z >> bz, z & ((u32{1} << bz) - 1)};
  }
  return {z, 0};
}

Result<u64> Layout::offset(u32 mip, u32 x, u32 y, u32 z) const noexcept {
  if (mip >= mips.size()) return fail(TexError::Invalid);
  const Mip& m = mips[mip];
  const u32 depth = desc.dimension == Dimension::Tex3d ? m.depth : slices;
  const bool inside = x < m.width && y < m.height && z < depth;
  if (!inside || !addressable()) return fail(inside ? TexError::Unsupported : TexError::Invalid);
  const Split s = split(z);
  u64 base;
  if (thick) {
    const u64 slab = u64{m.pitch} * u64{m.rows} * u64{block[2]} * u64{desc.element_bytes};
    base = m.offset + u64{s.slice} * slab;
  } else {
    base = u64{s.slice} * slice_size + m.offset;
  }
  if (desc.swizzle == Swizzle::kLinear) {
    const u64 r = u64{y} * u64{m.pitch} + u64{x};
    return base + r * u64{desc.element_bytes};
  }
  return base + row(m, y, s.z) + column(m, x);
}

// The part of an address that depends on the row (and depth in a thick
// block). Only for addressable tiled layouts: the table's axes then have
// block[axis] entries (checked in make_tiled()), and `z` is below block[2]
// (a tail's z is 0).
u64 Layout::row(const Mip& m, u32 y, u32 z) const noexcept {
  const u32 bw_l2 = block_log2_[0];
  const u32 bh_l2 = block_log2_[1];
  const u32 shift = static_cast<u32>(std::countr_zero(alignment));
  // In the tail the pattern of the shifted position gives the mip's
  // offset inside the tail block.
  const u32 ty = y + (m.tail ? m.tail->y : 0);
  const u32 tz = z + (m.tail ? m.tail->z : 0);
  const u64 blocks = u64{ty >> bh_l2} * u64{m.pitch >> bw_l2};
  return (blocks << shift) + u64{u32{table_->y_off[ty & ((u32{1} << bh_l2) - 1)]} | u32{table_->z_off[tz]}};
}

// The part of an address that depends on the column.
u64 Layout::column(const Mip& m, u32 x) const noexcept {
  const u32 bw_l2 = block_log2_[0];
  const u32 tx = x + (m.tail ? m.tail->x : 0);
  return (u64{tx >> bw_l2} << std::countr_zero(alignment)) + u64{table_->x_off[tx & ((u32{1} << bw_l2) - 1)]};
}

u32 Layout::subresource_depth(u32 mip) const noexcept { return mip < mips.size() ? mips[mip].depth : 0; }

u64 Layout::bytes_from(u32 first) const noexcept {
  const bool whole = first == 0 || slices != 1 || thick || desc.dimension == Dimension::Tex3d || desc.samples != 1 ||
                     first >= desc.mips;
  // mips.size() equals desc.mips; the second test keeps the loop in bounds
  // whatever a caller did to the public fields.
  if (whole || first >= mips.size()) return size;
  u64 most = 0;
  for (usize i = first; i < mips.size(); ++i) {
    const Mip& m = mips[i];
    const u64 end = m.tail ? alignment : m.offset + u64{m.pitch} * u64{m.rows} * u64{desc.element_bytes};
    most = std::max(most, end);
  }
  return std::min(most, size);
}

Result<void> Layout::detile(std::span<const u8> tiled, u32 mip, u32 slice, std::span<u8> linear, usize row_pitch,
                            usize depth_pitch) const {
  return walk(true, tiled, linear, mip, slice, row_pitch, depth_pitch);
}

Result<void> Layout::tile(std::span<u8> tiled, u32 mip, u32 slice, std::span<const u8> linear, usize row_pitch,
                          usize depth_pitch) const {
  return walk(false, linear, tiled, mip, slice, row_pitch, depth_pitch);
}

namespace {

constexpr bool in_buffer(usize at, usize len, usize size) noexcept { return at <= size && len <= size - at; }

// De-interleaves / interleaves one coalesced strip batch of `kRows` rows x `RunBytes` per column
// inside a macro-tile, specialized at compile time on `<ToLinear, Strip, RunBytes>`.
template <bool ToLinear, StripKind Strip, usize RunBytes>
usize copy_macro_strips(const u8* src_base, u8* dst_base, const SwizzleTable& table, usize block_start, usize lin_base,
                        usize row_pitch, usize z_off, usize full_cols, usize tile_h) noexcept {
  if constexpr (Strip == StripKind::SingleRow) {
    return 0;
  } else {
    constexpr usize kStripBytes = (Strip == StripKind::Rows2x16) ? 32 : 64;
    constexpr usize kRows = kStripBytes / RunBytes;
    if ((z_off & (kStripBytes - 1)) != 0) return 0;
    const usize end = tile_h & ~(kRows - 1);
    const u16* y_off = table.y_off.data();
    const u16* col_bytes = table.col_bytes.data();
    const u8 group = table.super_group;

    for (usize ly = 0; ly < end; ly += kRows) {
      const usize tile_yz = block_start + (usize{y_off[ly]} | z_off);
      const usize row0 = lin_base + ly * row_pitch;
      usize i = 0;

      if constexpr (Strip == StripKind::Rows4x16 && RunBytes == 16) {
        if constexpr (ToLinear) {
          const u8* t_line = src_base + tile_yz;
          u8* d0 = dst_base + row0;
          u8* d1 = d0 + row_pitch;
          u8* d2 = d1 + row_pitch;
          u8* d3 = d2 + row_pitch;
          if (group == 4) {
            // 256B contiguous micro-tile super-strip -> 4 full 64B linear cache lines (BC1/BC7 `_S`).
            for (; i + 4 <= full_cols; i += 4) {
              const u8* s = t_line + col_bytes[i];
              const usize dx = i * 16;
              std::memcpy(d0 + dx, s, 16);
              std::memcpy(d1 + dx, s + 16, 16);
              std::memcpy(d2 + dx, s + 32, 16);
              std::memcpy(d3 + dx, s + 48, 16);
              std::memcpy(d0 + dx + 16, s + 64, 16);
              std::memcpy(d1 + dx + 16, s + 80, 16);
              std::memcpy(d2 + dx + 16, s + 96, 16);
              std::memcpy(d3 + dx + 16, s + 112, 16);
              std::memcpy(d0 + dx + 32, s + 128, 16);
              std::memcpy(d1 + dx + 32, s + 144, 16);
              std::memcpy(d2 + dx + 32, s + 160, 16);
              std::memcpy(d3 + dx + 32, s + 176, 16);
              std::memcpy(d0 + dx + 48, s + 192, 16);
              std::memcpy(d1 + dx + 48, s + 208, 16);
              std::memcpy(d2 + dx + 48, s + 224, 16);
              std::memcpy(d3 + dx + 48, s + 240, 16);
            }
          } else if (group == 2) {
            for (; i + 2 <= full_cols; i += 2) {
              const u8* s = t_line + col_bytes[i];
              const usize dx = i * 16;
              std::memcpy(d0 + dx, s, 16);
              std::memcpy(d1 + dx, s + 16, 16);
              std::memcpy(d2 + dx, s + 32, 16);
              std::memcpy(d3 + dx, s + 48, 16);
              std::memcpy(d0 + dx + 16, s + 64, 16);
              std::memcpy(d1 + dx + 16, s + 80, 16);
              std::memcpy(d2 + dx + 16, s + 96, 16);
              std::memcpy(d3 + dx + 16, s + 112, 16);
            }
          }
          for (; i < full_cols; ++i) {
            const u8* s = t_line + col_bytes[i];
            const usize dx = i * 16;
            std::memcpy(d0 + dx, s, 16);
            std::memcpy(d1 + dx, s + 16, 16);
            std::memcpy(d2 + dx, s + 32, 16);
            std::memcpy(d3 + dx, s + 48, 16);
          }
        } else {
          u8* t_line = dst_base + tile_yz;
          const u8* s0 = src_base + row0;
          const u8* s1 = s0 + row_pitch;
          const u8* s2 = s1 + row_pitch;
          const u8* s3 = s2 + row_pitch;
          if (group == 4) {
            for (; i + 4 <= full_cols; i += 4) {
              u8* d = t_line + col_bytes[i];
              const usize sx = i * 16;
              std::memcpy(d, s0 + sx, 16);
              std::memcpy(d + 16, s1 + sx, 16);
              std::memcpy(d + 32, s2 + sx, 16);
              std::memcpy(d + 48, s3 + sx, 16);
              std::memcpy(d + 64, s0 + sx + 16, 16);
              std::memcpy(d + 80, s1 + sx + 16, 16);
              std::memcpy(d + 96, s2 + sx + 16, 16);
              std::memcpy(d + 112, s3 + sx + 16, 16);
              std::memcpy(d + 128, s0 + sx + 32, 16);
              std::memcpy(d + 144, s1 + sx + 32, 16);
              std::memcpy(d + 160, s2 + sx + 32, 16);
              std::memcpy(d + 176, s3 + sx + 32, 16);
              std::memcpy(d + 192, s0 + sx + 48, 16);
              std::memcpy(d + 208, s1 + sx + 48, 16);
              std::memcpy(d + 224, s2 + sx + 48, 16);
              std::memcpy(d + 240, s3 + sx + 48, 16);
            }
          }
          for (; i < full_cols; ++i) {
            u8* d = t_line + col_bytes[i];
            const usize sx = i * 16;
            std::memcpy(d, s0 + sx, 16);
            std::memcpy(d + 16, s1 + sx, 16);
            std::memcpy(d + 32, s2 + sx, 16);
            std::memcpy(d + 48, s3 + sx, 16);
          }
        }
      } else if constexpr (Strip == StripKind::Rows2x32 && RunBytes == 32) {
        if constexpr (ToLinear) {
          const u8* t_line = src_base + tile_yz;
          u8* d0 = dst_base + row0;
          u8* d1 = d0 + row_pitch;
          if (group >= 2) {
            // 128B contiguous -> 2 full 64B linear cache lines (BC7 `_D`).
            for (; i + 2 <= full_cols; i += 2) {
              const u8* s = t_line + col_bytes[i];
              const usize dx = i * 32;
              std::memcpy(d0 + dx, s, 32);
              std::memcpy(d1 + dx, s + 32, 32);
              std::memcpy(d0 + dx + 32, s + 64, 32);
              std::memcpy(d1 + dx + 32, s + 96, 32);
            }
          }
          for (; i < full_cols; ++i) {
            const u8* s = t_line + col_bytes[i];
            const usize dx = i * 32;
            std::memcpy(d0 + dx, s, 32);
            std::memcpy(d1 + dx, s + 32, 32);
          }
        } else {
          u8* t_line = dst_base + tile_yz;
          const u8* s0 = src_base + row0;
          const u8* s1 = s0 + row_pitch;
          for (; i < full_cols; ++i) {
            u8* d = t_line + col_bytes[i];
            const usize sx = i * 32;
            std::memcpy(d, s0 + sx, 32);
            std::memcpy(d + 32, s1 + sx, 32);
          }
        }
      } else if constexpr (Strip == StripKind::Rows2x16 && RunBytes == 16) {
        if constexpr (ToLinear) {
          const u8* t_line = src_base + tile_yz;
          u8* d0 = dst_base + row0;
          u8* d1 = d0 + row_pitch;
          if (group == 4) {
            // 128B contiguous -> 2 full 64B linear cache lines (BC1 `_D`).
            for (; i + 4 <= full_cols; i += 4) {
              const u8* s = t_line + col_bytes[i];
              const usize dx = i * 16;
              std::memcpy(d0 + dx, s, 16);
              std::memcpy(d1 + dx, s + 16, 16);
              std::memcpy(d0 + dx + 16, s + 32, 16);
              std::memcpy(d1 + dx + 16, s + 48, 16);
              std::memcpy(d0 + dx + 32, s + 64, 16);
              std::memcpy(d1 + dx + 32, s + 80, 16);
              std::memcpy(d0 + dx + 48, s + 96, 16);
              std::memcpy(d1 + dx + 48, s + 112, 16);
            }
          }
          for (; i < full_cols; ++i) {
            const u8* s = t_line + col_bytes[i];
            const usize dx = i * 16;
            std::memcpy(d0 + dx, s, 16);
            std::memcpy(d1 + dx, s + 16, 16);
          }
        } else {
          u8* t_line = dst_base + tile_yz;
          const u8* s0 = src_base + row0;
          const u8* s1 = s0 + row_pitch;
          for (; i < full_cols; ++i) {
            u8* d = t_line + col_bytes[i];
            const usize sx = i * 16;
            std::memcpy(d, s0 + sx, 16);
            std::memcpy(d + 16, s1 + sx, 16);
          }
        }
      }
    }
    return end;
  }
}

template <bool ToLinear, StripKind Strip, usize RunBytes>
bool walk_macro_grid(std::span<const u8> src, std::span<u8> dst, const SwizzleTable& table, const Mip& m,
                     u32 first_slice, u32 depth, bool thick, u64 slice_size, u64 slab, u32 bz_log2, u32 block_log2,
                     usize bw, usize bh, usize blocks_per_row, usize elem_bytes, usize row_pitch,
                     usize depth_pitch) noexcept {
  const usize block_bytes = usize{1} << block_log2;
  const usize tiled_len = ToLinear ? src.size() : dst.size();
  const usize linear_len = ToLinear ? dst.size() : src.size();
  const usize tile_rows = (usize{m.height} + bh - 1) / bh;
  const usize tile_cols = (usize{m.width} + bw - 1) / bw;
  if (bw > table.axis_len[0] || bh > table.axis_len[1]) return false;

  const u8* src_ptr = src.data();
  u8* dst_ptr = dst.data();

  for (u32 z = 0; z < depth; ++z) {
    const u32 global_z = first_slice + z;
    const u32 slice_idx = thick ? (global_z >> bz_log2) : global_z;
    const u32 local_z = thick ? (global_z & ((u32{1} << bz_log2) - 1)) : 0;
    if (local_z >= table.axis_len[2]) return false;
    const usize base =
        static_cast<usize>(thick ? m.offset + u64{slice_idx} * slab : u64{slice_idx} * slice_size + m.offset);
    const usize z_off = table.z_off[local_z];
    const usize linear_z = usize{z} * depth_pitch;

    for (usize by = 0; by < tile_rows; ++by) {
      const usize y0 = by * bh;
      const usize tile_h = std::min(usize{m.height} - y0, bh);
      const usize tile_row_base = base + ((by * blocks_per_row) << block_log2);
      const usize lin_row_base = linear_z + y0 * row_pitch;

      for (usize bx = 0; bx < tile_cols; ++bx) {
        const usize x0 = bx * bw;
        const usize tile_w = std::min(usize{m.width} - x0, bw);
        const usize block_start = tile_row_base + (bx << block_log2);
        const usize lin_base = lin_row_base + x0 * elem_bytes;

        // Per-block safety check (O(1) once per macro-tile, zero checks inside row/column loops).
        if (!in_buffer(block_start, block_bytes, tiled_len)) return false;
        const usize last_row_off = (tile_h - 1) * row_pitch;
        const usize tile_row_bytes = tile_w * elem_bytes;
        if (lin_base > linear_len || last_row_off > linear_len - lin_base ||
            tile_row_bytes > linear_len - lin_base - last_row_off)
          return false;

        const usize full_cols = tile_w >> table.run_elems_log2;
        const usize rem_start = full_cols << table.run_elems_log2;
        if (full_cols > table.col_count) return false;

        usize ly = 0;
        if (full_cols > 0) {
          ly = copy_macro_strips<ToLinear, Strip, RunBytes>(src_ptr, dst_ptr, table, block_start, lin_base, row_pitch,
                                                            z_off, full_cols, tile_h);
          // Remaining rows (bottom edge of unaligned height, or SingleRow patterns).
          const u16* col_bytes = table.col_bytes.data();
          for (; ly < tile_h; ++ly) {
            const usize tile_yz = block_start + (usize{table.y_off[ly]} | z_off);
            const usize lin_row = lin_base + ly * row_pitch;
            if constexpr (ToLinear) {
              const u8* t_line = src_ptr + tile_yz;
              u8* d_row = dst_ptr + lin_row;
              for (usize i = 0; i < full_cols; ++i) {
                std::memcpy(d_row + i * RunBytes, t_line + col_bytes[i], RunBytes);
              }
            } else {
              u8* t_line = dst_ptr + tile_yz;
              const u8* s_row = src_ptr + lin_row;
              for (usize i = 0; i < full_cols; ++i) {
                std::memcpy(t_line + col_bytes[i], s_row + i * RunBytes, RunBytes);
              }
            }
          }
        }

        // Trailing partial-run elements on the rightmost column of an unaligned width.
        if (rem_start < tile_w) {
          for (usize y = 0; y < tile_h; ++y) {
            const usize yz = usize{table.y_off[y]} | z_off;
            const usize lin_row = lin_base + y * row_pitch;
            for (usize x = rem_start; x < tile_w; ++x) {
              const usize off = block_start + (usize{table.x_off[x]} | yz);
              if (!copy_run(ToLinear, src, dst, off, lin_row + x * elem_bytes, elem_bytes)) return false;
            }
          }
        }
      }
    }
  }
  return true;
}

template <bool ToLinear>
bool dispatch_macro_grid(std::span<const u8> src, std::span<u8> dst, const SwizzleTable& table, const Mip& m,
                         u32 first_slice, u32 depth, bool thick, u64 slice_size, u64 slab, u32 bz_log2, u32 block_log2,
                         usize bw, usize bh, usize blocks_per_row, usize elem_bytes, usize row_pitch,
                         usize depth_pitch) noexcept {
  const auto call = [&]<StripKind S, usize R>() {
    return walk_macro_grid<ToLinear, S, R>(src, dst, table, m, first_slice, depth, thick, slice_size, slab, bz_log2,
                                           block_log2, bw, bh, blocks_per_row, elem_bytes, row_pitch, depth_pitch);
  };
  switch (table.strip) {
    case StripKind::Rows4x16:
      return call.template operator()<StripKind::Rows4x16, 16>();
    case StripKind::Rows2x32:
      return call.template operator()<StripKind::Rows2x32, 32>();
    case StripKind::Rows2x16:
      return call.template operator()<StripKind::Rows2x16, 16>();
    case StripKind::SingleRow:
      switch (table.run_bytes) {
        case 32:
          return call.template operator()<StripKind::SingleRow, 32>();
        case 16:
          return call.template operator()<StripKind::SingleRow, 16>();
        case 8:
          return call.template operator()<StripKind::SingleRow, 8>();
        case 4:
          return call.template operator()<StripKind::SingleRow, 4>();
        default:
          return false;
      }
  }
  return false;
}

}  // namespace

// Copies in one direction between the two layouts: linear rows as they
// are, a mip tail by its contiguous runs, the other mips one macro-tile at
// a time.
Result<void> Layout::walk(bool to_linear, std::span<const u8> src, std::span<u8> dst, u32 mip, u32 slice,
                          usize row_pitch, usize depth_pitch) const {
  if (mip >= mips.size()) return fail(TexError::Invalid);
  const Mip& m = mips[mip];
  const u32 depth = m.depth;
  u32 first = slice;
  if (desc.dimension == Dimension::Tex3d) {
    if (slice != 0) return fail(TexError::Invalid);
    first = 0;
  }
  if (first >= slices) return fail(TexError::Invalid);
  if (!addressable()) return fail(TexError::Unsupported);
  const usize n = desc.element_bytes;
  const usize bytes = usize{m.width} * n;
  // A mip's depth and height are at least 1 (dim() gives no 0), so the
  // subtractions do not wrap.
  const std::optional<usize> row_offset = checked_mul(usize{m.height} - 1, row_pitch);
  if (!row_offset) return fail(TexError::TooSmall);
  const std::optional<usize> slice_len = checked_add(*row_offset, bytes);
  if (!slice_len) return fail(TexError::TooSmall);
  if (row_pitch < bytes || (depth > 1 && depth_pitch < *slice_len)) return fail(TexError::TooSmall);
  const std::optional<usize> depth_offset = checked_mul(usize{depth} - 1, depth_pitch);
  if (!depth_offset) return fail(TexError::TooSmall);
  const std::optional<usize> need = checked_add(*depth_offset, *slice_len);
  if (!need) return fail(TexError::TooSmall);
  const usize tiled_len = to_linear ? src.size() : dst.size();
  const usize linear_len = to_linear ? dst.size() : src.size();
  if (u64{tiled_len} < bytes_from(mip) || linear_len < *need) return fail(TexError::TooSmall);
  // The Rust panics (slice index out of range) where a copy would leave a
  // buffer; what was copied before stays copied.
  if (desc.swizzle == Swizzle::kLinear) {
    for (u32 z = 0; z < depth; ++z) {
      const Split s = split(first + z);
      const u64 base = u64{s.slice} * slice_size + m.offset;
      for (u32 y = 0; y < m.height; ++y) {
        const usize linear_row = usize{z} * depth_pitch + usize{y} * row_pitch;
        const usize tiled_row = static_cast<usize>(base + u64{y} * u64{m.pitch} * u64{n});
        if (!copy_run(to_linear, src, dst, tiled_row, linear_row, bytes)) return fail_internal();
      }
    }
    return {};
  }

  if (table_ == nullptr) return fail(TexError::Unsupported);
  const SwizzleTable& table = *table_;
  const u32 block_log2 = static_cast<u32>(std::countr_zero(alignment));
  const u64 slab = u64{m.pitch} * u64{m.rows} * u64{block[2]} * u64{n};
  const auto base_of = [&](u32 s) {
    return static_cast<usize>(thick ? m.offset + u64{s} * slab : u64{s} * slice_size + m.offset);
  };

  if (m.tail) {
    // Mip tails always lie inside a single block of `block_bytes`. The
    // column runs are the same on every row and slice (column bits never
    // overlap the row and depth bits they are or'ed with), so they are
    // found once and equal aligned runs are copied as fixed-size chunks.
    const usize tx = m.tail->x;
    const usize ty = m.tail->y;
    const usize tz = m.tail->z;
    const usize w = m.width;
    if (tx + w > table.axis_len[0] || ty + usize{m.height} > table.axis_len[1]) return fail_internal();
    thread_local std::vector<Run> runs;
    runs.clear();
    for (usize x = 0; x < w;) {
      const usize o = table.x_off[tx + x];
      usize k = 1;
      while (x + k < w && usize{table.x_off[tx + x + k]} == o + k * n) ++k;
      runs.push_back(Run{o, x * n, k * n});
      x += k;
    }
    // A mip can end partway through the last run. Check the other runs
    // once so each row can copy them as fixed-size chunks.
    const std::span<const Run> all(runs);
    const usize body_len = runs.empty() ? 0 : runs.size() - 1;
    const std::span<const Run> body = all.first(body_len);
    const std::span<const Run> last = all.subspan(body_len);
    usize chunk_size = 0;  // 0: runs differ
    if (!body.empty()) {
      const usize len0 = body[0].len;  // never 0: runs hold whole elements
      const bool same =
          std::all_of(body.begin(), body.end(), [&](const Run& r) { return r.len == len0 && r.tiled % len0 == 0; });
      if (same) chunk_size = len0;
    }
    for (u32 z = 0; z < depth; ++z) {
      const Split s = split(first + z);
      const usize base = base_of(s.slice);
      if (tz + usize{s.z} >= table.axis_len[2]) return fail_internal();
      const usize z_off = table.z_off[tz + s.z];
      const usize linear_z = usize{z} * depth_pitch;
      for (usize y = 0; y < m.height; ++y) {
        const usize tiled_row = base + (usize{table.y_off[ty + y]} | z_off);
        const usize linear_row = linear_z + y * row_pitch;
        bool ok;
        if (chunk_size == 8 && tiled_row % 8 == 0) {
          ok = copy_chunks<8>(to_linear, src, dst, body, tiled_row, linear_row);
        } else if (chunk_size == 16 && tiled_row % 16 == 0) {
          ok = copy_chunks<16>(to_linear, src, dst, body, tiled_row, linear_row);
        } else if (chunk_size == 32 && tiled_row % 32 == 0) {
          ok = copy_chunks<32>(to_linear, src, dst, body, tiled_row, linear_row);
        } else if (chunk_size == 64 && tiled_row % 64 == 0) {
          ok = copy_chunks<64>(to_linear, src, dst, body, tiled_row, linear_row);
        } else if (chunk_size == 128 && tiled_row % 128 == 0) {
          ok = copy_chunks<128>(to_linear, src, dst, body, tiled_row, linear_row);
        } else {
          ok = copy_runs(to_linear, src, dst, body, tiled_row, linear_row);
        }
        ok = ok && copy_runs(to_linear, src, dst, last, tiled_row, linear_row);
        if (!ok) return fail_internal();
      }
    }
    return {};
  }

  // Hoist `<ToLinear, StripKind, RunBytes>` specialization outside the macro-tile grid loop.
  const usize bw = block[0];
  const usize bh = block[1];
  const usize blocks_per_row = m.pitch >> block_log2_[0];
  const bool ok =
      to_linear ? dispatch_macro_grid<true>(src, dst, table, m, first, depth, thick, slice_size, slab, block_log2_[2],
                                            block_log2, bw, bh, blocks_per_row, n, row_pitch, depth_pitch)
                : dispatch_macro_grid<false>(src, dst, table, m, first, depth, thick, slice_size, slab, block_log2_[2],
                                             block_log2, bw, bh, blocks_per_row, n, row_pitch, depth_pitch);
  if (!ok) return fail_internal();
  return {};
}

std::optional<Format> format(u32 dxgi) noexcept {
  const auto in = [dxgi](u32 lo, u32 hi) { return dxgi >= lo && dxgi <= hi; };
  if (in(1, 4)) return Format{16, 1, false};
  if (in(9, 18)) return Format{8, 1, false};
  if (in(19, 22) || in(44, 47)) return Format{4, 1, true};
  if (in(23, 43) || dxgi == 67 || in(87, 93) || dxgi == 116 || dxgi == 117) return Format{4, 1, false};
  if (in(48, 59) || dxgi == 85 || dxgi == 86 || dxgi == 115) return Format{2, 1, false};
  if (in(118, 120)) return Format{2, 1, true};
  if (in(60, 65)) return Format{1, 1, false};
  if (in(70, 72) || in(79, 81)) return Format{8, 4, false};
  if (in(73, 78) || in(82, 84) || in(94, 99)) return Format{16, 4, false};
  return std::nullopt;
}

Result<Texture> Texture::make(const TextureDesc& desc) {
  const std::optional<Format> f = format(desc.format);
  if (!f) return fail(TexError::Invalid);
  const u32 depth3d = desc.dimension == Dimension::Tex3d ? desc.depth_or_array : 1;
  const u32 largest = std::max(std::max(std::max(desc.width, desc.height), depth3d), u32{1});
  const u32 mips = desc.mips == 0 ? 32 - static_cast<u32>(std::countl_zero(largest)) : desc.mips;
  const auto plane = [&](u32 bytes) {
    return Desc{
        .dimension = desc.dimension,
        .width = desc.width,
        .height = desc.height,
        .depth = desc.depth_or_array,
        .mips = mips,
        .element_bytes = bytes,
        .block = f->block,
        .samples = std::max(desc.samples, u32{1}),
        .swizzle = desc.swizzle,
    };
  };
  Texture t;
  {
    Result<Layout> color = Layout::make(plane(f->bytes));
    if (!color) return std::unexpected(color.error());
    t.planes.push_back(Plane{.offset = 0, .stencil = false, .layout = std::move(*color)});
  }
  if (f->stencil) {
    Result<Layout> stencil = Layout::make(plane(1));
    if (!stencil) return std::unexpected(stencil.error());
    // Alignments are 256 bytes or a block size, never 0.
    const u64 offset = next_multiple_of64(t.planes[0].layout.size, stencil->alignment);
    t.planes.push_back(Plane{.offset = offset, .stencil = true, .layout = std::move(*stencil)});
  }
  const Plane& last = t.planes.back();
  t.size = last.offset + last.layout.size;
  for (const Plane& p : t.planes) t.alignment = std::max(t.alignment, p.layout.alignment);
  return t;
}

}  // namespace larp::tex
