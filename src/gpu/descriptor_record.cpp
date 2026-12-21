// descriptor_record.h's platform-neutral part: a placed view's description normalized, its shape back to a
// description, and the shape's hash. The rest (shape_of, through resource.h's placed_desc_key; the shape table's
// pages) is in descriptor_record_win.cpp.
#include "larp/gpu/descriptor_record.h"

#include <algorithm>

namespace larp::gpu::descriptor {

std::array<u32, 16> normalize_placed_desc(bool unordered, const std::array<u32, 16>& desc) noexcept {
  std::array<u32, 16> out{};
  usize used = 10;  // an unknown dimension keeps all 10 view words
  if (unordered) {
    switch (desc[1]) {
      case 1: used = 9; break;  // Buffer (words 0..9; word 9 is tail padding)
      case 2: used = 3; break;  // Texture1D
      case 3: used = 5; break;  // Texture1DArray
      case 4: used = 4; break;  // Texture2D
      case 5: used = 6; break;  // Texture2DArray
      case 8: used = 5; break;  // Texture3D
      default: break;
    }
  } else {
    switch (desc[1]) {
      case 1: used = 9; break;   // Buffer (word 3 padding, words 4..9 fields, word 9 tail padding)
      case 2: used = 7; break;   // Texture1D
      case 3: used = 9; break;   // Texture1DArray
      case 4: used = 8; break;   // Texture2D
      case 5: used = 10; break;  // Texture2DArray
      case 6: used = 4; break;   // Texture2DMS
      case 7: used = 6; break;   // Texture2DMSArray
      case 8: used = 7; break;   // Texture3D
      case 9: used = 7; break;   // TextureCube
      case 10: used = 9; break;  // TextureCubeArray
      case 11: used = 6; break;  // RaytracingAccelerationStructure
      default: break;
    }
  }
  std::copy_n(desc.begin(), used, out.begin());
  // Alignment padding between Shader4ComponentMapping (offset 8) and the
  // 8-byte-aligned union (offset 16).
  if (!unordered) out[3] = 0;
  out[10] = desc[10];
  out[11] = desc[11];
  // Words 12..16 are console-only trailing fields never read by the host layer.
  return out;
}

std::array<u32, 16> desc_of(const Shape& shape, u64 address) noexcept {
  std::array<u32, 16> d{};
  std::copy_n(shape.rest.begin(), 10, d.begin());
  d[10] = static_cast<u32>(address);
  d[11] = static_cast<u32>(address >> 32);
  std::copy_n(shape.rest.begin() + 10, 4, d.begin() + 12);
  return d;
}

u64 shape_hash(const Shape& shape) noexcept {
  u64 h = shape.unordered ? 1 : 0;
  const auto mix = [&](u32 word) {
    h = (h ^ word) * 0x9E37'79B9'7F4A'7C15ull;
    h ^= h >> 29;
  };
  for (const u32 w : shape.resource) mix(w);
  for (const u32 w : shape.rest) mix(w);
  return h;
}

}  // namespace larp::gpu::descriptor
