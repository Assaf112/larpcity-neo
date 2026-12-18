#include "larp/gpu/descriptor_record.h"

#include "larp/gpu/resource.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>

namespace larp::gpu::descriptor {

Shaped shape_of(bool unordered, const std::array<u32, 14>& resource, const std::array<u32, 16>& title) noexcept {
  const std::array<u32, 16> desc = normalize_placed_desc(unordered, title);
  Shaped s{};
  s.shape.unordered = unordered;
  s.shape.resource = resource::placed_desc_key(resource);
  std::copy_n(desc.begin(), 10, s.shape.rest.begin());
  std::copy_n(desc.begin() + 12, 4, s.shape.rest.begin() + 10);
  s.address = u64{desc[10]} | u64{desc[11]} << 32;
  return s;
}

namespace detail {

void* zeroed_pages(usize bytes) noexcept {
  void* p = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (p == nullptr) std::abort();  // 32 MiB of address space: nothing to go on without it
  return p;
}

void free_pages(void* p) noexcept {
  if (p != nullptr) VirtualFree(p, 0, MEM_RELEASE);
}

}  // namespace detail

ShapeTable<kShapes>& shapes() noexcept {
  static ShapeTable<kShapes> table;  // its index: zero pages, touched as used
  return table;
}

}  // namespace larp::gpu::descriptor
