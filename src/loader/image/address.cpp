#include "larp/loader/image.h"

#include <format>

namespace larp::loader {

std::string SlotError::text() const {
  switch (kind) {
    case Kind::OutsideImage: return std::format("{:#x} is outside the image", rva);
    case Kind::Misaligned: return std::format("the pointer slot at {:#x} is not 8-byte aligned", rva);
    case Kind::NotData: return std::format("the pointer slot at {:#x} is not in a data section", rva);
    case Kind::NotCode: return std::format("{:#x} is not in a code section", rva);
    case Kind::Unwritable:
      return std::format("the page of the slot at {:#x} could not be made writable: os error {}", rva, os);
  }
  return {};
}

std::optional<bool> LoadedImage::in_code(u32 rva, u32 len) const noexcept {
  constexpr u32 kScnMemExecute = 0x2000'0000;
  const u64 end = u64{rva} + len;
  if (end > 0xFFFF'FFFFULL) return std::nullopt;
  for (const pe::Section& section : info_.sections) {
    const u32 size = section.virtual_size == 0 ? section.file_size : section.virtual_size;
    const u64 section_end = u64{section.rva} + size;
    if (rva >= section.rva && section_end <= 0xFFFF'FFFFULL && end <= section_end)
      return (section.characteristics & kScnMemExecute) != 0;
  }
  return std::nullopt;
}

std::expected<volatile u64*, SlotError> LoadedImage::pointer_slot(u32 rva) const noexcept {
  using Kind = SlotError::Kind;
  if (u64{rva} + 8 > info_.size_of_image) return std::unexpected(SlotError{Kind::OutsideImage, rva});
  if (rva % 8 != 0) return std::unexpected(SlotError{Kind::Misaligned, rva});
  if (in_code(rva, 8) != std::optional<bool>(false)) return std::unexpected(SlotError{Kind::NotData, rva});
  return reinterpret_cast<volatile u64*>(base() + rva);
}

std::expected<uptr, SlotError> LoadedImage::code_address(u32 rva) const noexcept {
  using Kind = SlotError::Kind;
  if (rva >= info_.size_of_image) return std::unexpected(SlotError{Kind::OutsideImage, rva});
  if (in_code(rva, 1) != std::optional<bool>(true)) return std::unexpected(SlotError{Kind::NotCode, rva});
  return base() + rva;
}

std::expected<uptr, SlotError> LoadedImage::read_pointer(u32 rva) const noexcept {
  const auto slot = pointer_slot(rva);
  if (!slot) return std::unexpected(slot.error());
  return static_cast<uptr>(**slot);
}

}  // namespace larp::loader
