// relocate.h on images made here, on every platform. The move of a system DLL's data is in tls_relocate_test.cpp.
#include <cstring>
#include <expected>
#include <span>
#include <utility>
#include <vector>

#include "check.h"
#include "larp/core/platform.h"
#include "larp/loader/relocate.h"

using namespace larp;

namespace {
// What a linker writes for a PE32+ optional header: 16 data directories, 240
// bytes in all.
constexpr usize kRvaCount = 108, kDirectories = 112, kDirectoriesRead = 6;
constexpr u16 kOptionalSize = kDirectories + 8 * 16;
constexpr usize kPe = 0x80;

template <class T>
void put(std::vector<u8>& b, usize at, T v) {
  std::memcpy(b.data() + at, &v, sizeof v);
}

// The header fields every fixture shares: MZ, PE32+ magic, one section, a
// full optional header (16 directories, all empty), and SizeOfImage (the
// mapped length the walk bounds itself by). Returns the optional header
// offset; the section table starts kOptionalSize bytes after it.
usize headers(std::vector<u8>& b, u32 size_of_image) {
  b[0] = 'M';
  b[1] = 'Z';
  put<u32>(b, 0x3C, static_cast<u32>(kPe));
  std::memcpy(b.data() + kPe, "PE\0\0", 4);
  put<u16>(b, kPe + 4, 0x8664);  // machine
  put<u16>(b, kPe + 6, 1);       // sections
  put<u16>(b, kPe + 20, kOptionalSize);
  const usize optional = kPe + 24;
  put<u16>(b, optional, 0x20B);
  put<u32>(b, optional + 56, size_of_image);
  put<u32>(b, optional + kRvaCount, 16);
  return optional;
}

// search with nothing moved: only the layout is read.
bool layout_ok(const std::vector<u8>& b) {
  const auto found = relocate::search(reinterpret_cast<uptr>(b.data()), {});
  return found.has_value();
}
bool layout_refused(const std::vector<u8>& b) {
  const auto found = relocate::search(reinterpret_cast<uptr>(b.data()), {});
  return !found.has_value() && found.error().code == relocate::MoveErrc::Headers;
}

// relocate::move_data; on Linux, which has no tls::near_block yet, the block is from vm::reserve_near.
std::expected<std::vector<uptr>, relocate::MoveError> move_here(uptr base, std::span<const relocate::Moved> moved) {
#if defined(_WIN32)
  return relocate::move_data(base, moved);
#else
  constexpr relocate::detail::MoveCalls calls{
      [](uptr near_to, usize, usize len) noexcept -> Result<u8*> {
        const auto at = vm::reserve_near(near_to, len);
        if (!at) return std::unexpected(at.error());
        if (const auto r = vm::commit(*at, len, vm::Prot::RW); !r) {
          vm::release(*at);
          return std::unexpected(r.error());
        }
        return static_cast<u8*>(*at);
      },
      [](void* at, usize len, vm::FunctionRef<void()> write) noexcept { return vm::patch_code(at, len, write); },
      &vm::release};
  return relocate::detail::move_data(base, moved, calls);
#endif
}
}  // namespace

// larp-loader relocate.rs test at 06c7b857: a relocation block whose size
// runs past the directory is not walked. The block names page 0x2000, so the
// entry an unbounded walk reads at the directory's end is a pointer slot in
// the moved range, whose value points into the range: a false Pointer error.
TEST(relocate_search_stops_at_the_relocation_directory_end) {
  std::vector<u8> bytes(0x3000, 0);
  const usize optional = headers(bytes, 0x3000);
  const usize d = optional + kDirectories + 8 * 5;
  put<u32>(bytes, d, 0x1000);       // relocation directory
  put<u32>(bytes, d + 4, 8);        // its size
  put<u32>(bytes, 0x1000, 0x2000);  // block page
  put<u32>(bytes, 0x1004, 4096);    // block size: past the directory
  put<u16>(bytes, 0x1008, 0xA000);  // a DIR64 entry behind the directory
  const uptr base = reinterpret_cast<uptr>(bytes.data());
  const u64 pointer = base + 0x2000;
  std::memcpy(bytes.data() + 0x2000, &pointer, 8);
  const relocate::Moved moved{0x2000, 0x100, 0x100, 0};
  const auto found = relocate::search(base, std::span(&moved, 1));
  CHECK(found.has_value());
}

// move_data on an image of our own: the code is re-aimed, every code section
// has its protection back, and a code section of no bytes is no error.
TEST(relocate_move_data_gives_code_its_protection_back) {
  constexpr u32 kImage = 0x5000, kCode = 0x1000, kEmpty = 0x2000, kData = 0x3000, kFunctions = 0x4000;
  std::vector<u8> bytes(kImage, 0);
  const usize optional = headers(bytes, kImage);
  put<u16>(bytes, kPe + 6, 3);
  const auto section = [&](usize i, u32 rva, u32 size, u32 flags) {
    const usize at = optional + kOptionalSize + 40 * i;
    put<u32>(bytes, at + 8, size);
    put<u32>(bytes, at + 12, rva);
    put<u32>(bytes, at + 36, flags);
  };
  section(0, kEmpty, 0, 0x60000020u);
  section(1, kCode, 0x1000, 0x60000020u);
  section(2, kData, 0x1000, 0xC0000040u);
  // mov eax, [rip + the data]; ret
  bytes[kCode] = 0x8B;
  bytes[kCode + 1] = 0x05;
  put<u32>(bytes, kCode + 2, kData - (kCode + 6));
  bytes[kCode + 6] = 0xC3;
  // Its entry in the function table (directory 3).
  put<u32>(bytes, optional + kDirectories + 8 * 3, kFunctions);
  put<u32>(bytes, optional + kDirectories + 8 * 3 + 4, 12);
  put<u32>(bytes, kFunctions, kCode);
  put<u32>(bytes, kFunctions + 4, kCode + 7);
  put<u32>(bytes, kData, 0x12345678u);

  const auto image = vm::reserve(kImage);
  REQUIRE(image.has_value());
  // A failed REQUIRE returns early; the image is released then too.
  struct Release {
    void* at;
    ~Release() { vm::release(at); }
  } const release{*image};
  u8* const at = static_cast<u8*>(*image);
  const auto committed = vm::commit(at, kImage, vm::Prot::RW);
  REQUIRE(committed.has_value());
  std::memcpy(at, bytes.data(), bytes.size());
  const auto executable = vm::protect(at + kCode, 0x1000, vm::Prot::RX);
  REQUIRE(executable.has_value());

  const relocate::Moved moved{kData, 64, 256, 1};
  const auto homes = move_here(reinterpret_cast<uptr>(at), std::span(&moved, 1));
  vm::Prot code = vm::Prot::None;
  const auto asked = vm::protect(at + kCode, 0x1000, vm::Prot::RX, &code);
  REQUIRE(homes.has_value());
  REQUIRE(asked.has_value());
  CHECK(code == vm::Prot::RX);
  i32 disp;
  std::memcpy(&disp, at + kCode + 2, 4);
  // Run only if it is aimed at the new home: a wrong one is to fail here, not to fault.
  REQUIRE(reinterpret_cast<uptr>(at) + kCode + 6 + static_cast<i64>(disp) == (*homes)[0]);
  const u32 read = reinterpret_cast<u32 (*)()>(at + kCode)();
  CHECK(read == 0x12345678u);
}

namespace {
// An image of code that reads one u32 of its data section, as move_data wants it: sections .text and .data, and the
// function's entry in the exception table.
struct Reader {
  static constexpr u32 kImage = 0x4000, kCode = 0x1000, kData = 0x2000, kFunctions = 0x3000;
  std::vector<u8> bytes = std::vector<u8>(kImage, 0);
  Reader() {
    const usize optional = headers(bytes, kImage);
    put<u16>(bytes, kPe + 6, 2);
    const u32 sections[2][2] = {{kCode, 0x60000020u}, {kData, 0xC0000040u}};
    for (usize i = 0; i < 2; ++i) {
      const usize at = optional + kOptionalSize + 40 * i;
      put<u32>(bytes, at + 8, 0x1000);
      put<u32>(bytes, at + 12, sections[i][0]);
      put<u32>(bytes, at + 36, sections[i][1]);
    }
    bytes[kCode] = 0x8B;  // mov eax, [rip + the data]; ret
    bytes[kCode + 1] = 0x05;
    put<u32>(bytes, kCode + 2, kData - (kCode + 6));
    bytes[kCode + 6] = 0xC3;
    put<u32>(bytes, optional + kDirectories + 8 * 3, kFunctions);
    put<u32>(bytes, optional + kDirectories + 8 * 3 + 4, 12);
    put<u32>(bytes, kFunctions, kCode);
    put<u32>(bytes, kFunctions + 4, kCode + 7);
    for (u32 i = 0; i < 0x200; ++i) bytes[kData + i] = static_cast<u8>(i * 7 + 1);
  }
  [[nodiscard]] uptr base() const { return reinterpret_cast<uptr>(bytes.data()); }
};
}  // namespace

// "On an error nothing was changed": a wrong count, an outside instruction that is none, an outside field of another
// value.
TEST(relocate_move_data_changes_nothing_on_an_error) {
  const Reader image;
  const std::vector<u8> before = image.bytes;
  const u32 no_instruction[] = {Reader::kCode + 6};
  const std::pair<u32, i32> other_value[] = {{Reader::kCode + 2, 1}};
  const struct {
    relocate::Moved moved;
    relocate::MoveErrc code;
  } cases[] = {
      {{Reader::kData, 64, 256, 2}, relocate::MoveErrc::Sites},
      {{Reader::kData, 64, 256, 1, no_instruction}, relocate::MoveErrc::Extra},
      {{Reader::kData, 64, 256, 1, {}, other_value}, relocate::MoveErrc::Extra},
  };
  for (const auto& c : cases) {
    const auto homes = move_here(image.base(), std::span(&c.moved, 1));
    REQUIRE(!homes.has_value());
    CHECK(homes.error().code == c.code);
    CHECK(image.bytes == before);
  }
}

namespace {
// Two code sections, each with an instruction that reads the data, and move_data's calls on stand-ins: a block where
// the test says, and sections that refuse to be written. The image is plain memory; nothing of it is run.
struct TwoSections {
  static constexpr u32 kImage = 0x5000, kFirst = 0x1000, kSecond = 0x2000, kData = 0x3000, kFunctions = 0x4000;
  std::vector<u8> bytes = std::vector<u8>(kImage, 0);
  TwoSections() {
    const usize optional = headers(bytes, kImage);
    put<u16>(bytes, kPe + 6, 3);
    const u32 sections[3][2] = {{kFirst, 0x60000020u}, {kSecond, 0x60000020u}, {kData, 0xC0000040u}};
    for (usize i = 0; i < 3; ++i) {
      const usize at = optional + kOptionalSize + 40 * i;
      put<u32>(bytes, at + 8, 0x1000);
      put<u32>(bytes, at + 12, sections[i][0]);
      put<u32>(bytes, at + 36, sections[i][1]);
    }
    put<u32>(bytes, optional + kDirectories + 8 * 3, kFunctions);
    put<u32>(bytes, optional + kDirectories + 8 * 3 + 4, 24);
    u32 entry = kFunctions;
    for (const u32 code : {kFirst, kSecond}) {
      bytes[code] = 0x8B;  // mov eax, [rip + the data]; ret
      bytes[code + 1] = 0x05;
      put<u32>(bytes, code + 2, kData - (code + 6));
      bytes[code + 6] = 0xC3;
      put<u32>(bytes, entry, code);
      put<u32>(bytes, entry + 4, code + 7);
      entry += 12;
    }
    for (u32 i = 0; i < 0x100; ++i) bytes[kData + i] = static_cast<u8>(i * 7 + 1);
  }
  [[nodiscard]] uptr base() const { return reinterpret_cast<uptr>(bytes.data()); }
  [[nodiscard]] i32 field(u32 code) const {
    i32 v;
    std::memcpy(&v, bytes.data() + code + 2, 4);
    return v;
  }
};

uptr g_block = 0;                // where near_block's stand-in says the block is
std::vector<void*> g_released;
std::vector<uptr> g_patched;     // the sections asked for, in order
std::vector<usize> g_refused;    // which of these calls fail, counted from 0

constexpr relocate::detail::MoveCalls kStandIns{
    [](uptr, usize, usize) noexcept -> Result<u8*> { return reinterpret_cast<u8*>(g_block); },
    [](void* at, usize, vm::FunctionRef<void()> write) noexcept -> Result<void> {
      const usize call = g_patched.size();
      g_patched.push_back(reinterpret_cast<uptr>(at));
      for (const usize refused : g_refused)
        if (refused == call) return err(Errc::Platform);
      write();
      return {};
    },
    [](void* at) noexcept { g_released.push_back(at); }};

std::expected<std::vector<uptr>, relocate::MoveError> move_with(const TwoSections& image, uptr block,
                                                                std::vector<usize> refused) {
  g_block = block;
  g_released.clear();
  g_patched.clear();
  g_refused = std::move(refused);
  const relocate::Moved moved{TwoSections::kData, 64, 256, 2};
  return relocate::detail::move_data(image.base(), std::span(&moved, 1), kStandIns);
}
}  // namespace

// A block the code cannot reach is given back, and no code was written.
TEST(relocate_move_data_gives_a_block_out_of_reach_back) {
  const TwoSections image;
  const std::vector<u8> before = image.bytes;
  const uptr far_block = (image.base() & ~uptr{0xFFFF}) + (uptr{1} << 32);
  const auto homes = move_with(image, far_block, {});
  REQUIRE(!homes.has_value());
  CHECK(homes.error().code == relocate::MoveErrc::Reach);
  CHECK(g_released == std::vector<void*>{reinterpret_cast<void*>(far_block)});
  CHECK(g_patched.empty());
  CHECK(image.bytes == before);
}

// A code section that cannot be written: those before it are aimed back first, then the block is given back.
TEST(relocate_move_data_undoes_the_sections_before_a_refused_one) {
  // The block is in the image's own spare bytes, so it is in reach wherever the image is.
  constexpr u32 kSpare = TwoSections::kData + 0x400;
  for (const usize refused : {usize{0}, usize{1}}) {
    TwoSections image;
    const std::vector<u8> before = image.bytes;
    const uptr block = image.base() + kSpare;
    const auto homes = move_with(image, block, {refused});
    REQUIRE(!homes.has_value());
    CHECK(homes.error().code == relocate::MoveErrc::Protect);
    CHECK(homes.error().at == (refused == 0 ? TwoSections::kFirst : TwoSections::kSecond));
    CHECK(g_released == std::vector<void*>{reinterpret_cast<void*>(block)});
    std::vector<uptr> asked{image.base() + TwoSections::kFirst};
    if (refused == 1) asked.insert(asked.end(), {image.base() + TwoSections::kSecond, asked[0]});
    CHECK(g_patched == asked);
    CHECK(std::memcmp(image.bytes.data(), before.data(), TwoSections::kData) == 0);
  }
}

// If a section cannot be aimed back either, its code still points at the block: that has to stay.
TEST(relocate_move_data_keeps_the_block_while_code_points_at_it) {
  constexpr u32 kSpare = TwoSections::kData + 0x400;
  const TwoSections image;
  const i32 second = image.field(TwoSections::kSecond);
  const uptr block = image.base() + kSpare;
  const auto homes = move_with(image, block, {1, 2});
  REQUIRE(!homes.has_value());
  CHECK(homes.error().code == relocate::MoveErrc::Protect);
  CHECK(homes.error().at == TwoSections::kSecond);
  CHECK(g_released.empty());
  CHECK(image.base() + TwoSections::kFirst + 6 + static_cast<i64>(image.field(TwoSections::kFirst)) == block);
  CHECK(image.field(TwoSections::kSecond) == second);
}

// What succeeds keeps its block, and both sections are aimed at it.
TEST(relocate_move_data_keeps_the_block_it_moved_to) {
  constexpr u32 kSpare = TwoSections::kData + 0x400;
  const TwoSections image;
  const uptr block = image.base() + kSpare;
  const auto homes = move_with(image, block, {});
  REQUIRE(homes.has_value());
  REQUIRE(homes->size() == 1);
  CHECK((*homes)[0] == block);
  CHECK(g_released.empty());
  for (const u32 code : {TwoSections::kFirst, TwoSections::kSecond})
    CHECK(image.base() + code + 6 + static_cast<i64>(image.field(code)) == block);
}

TEST(relocate_move_data_of_nothing_is_nothing) {
  const Reader image;
  const std::vector<u8> before = image.bytes;
  const auto homes = move_here(image.base(), {});
  REQUIRE(homes.has_value());
  CHECK(homes->empty());
  CHECK(image.bytes == before);
}

// Two ranges in one block: each keeps its bytes and its address modulo 64, with zeroes up to its room, and they do not
// overlap.
TEST(relocate_move_data_gives_each_range_its_place) {
  constexpr u32 kSecond = Reader::kData + 0x113;
  const Reader source;
  const auto image = vm::reserve(Reader::kImage);
  REQUIRE(image.has_value());
  struct Release {
    void* at;
    ~Release() { vm::release(at); }
  } const release{*image};
  u8* const at = static_cast<u8*>(*image);
  const auto committed = vm::commit(at, Reader::kImage, vm::Prot::RW);
  REQUIRE(committed.has_value());
  std::memcpy(at, source.bytes.data(), source.bytes.size());
  const relocate::Moved moved[] = {{Reader::kData, 40, 100, 1}, {kSecond, 30, 200, 0}};
  const auto homes = move_here(reinterpret_cast<uptr>(at), moved);
  REQUIRE(homes.has_value());
  REQUIRE(homes->size() == 2);
  for (usize i = 0; i < 2; ++i) {
    const u8* const home = reinterpret_cast<const u8*>((*homes)[i]);
    CHECK((reinterpret_cast<uptr>(home) & 63) == (moved[i].rva & 63));
    CHECK(std::memcmp(home, source.bytes.data() + moved[i].rva, moved[i].len) == 0);
    bool zeroes = true;
    for (u32 k = moved[i].len; k < moved[i].room; ++k) zeroes = zeroes && home[k] == 0;
    CHECK(zeroes);
  }
  CHECK((*homes)[0] + moved[0].room <= (*homes)[1] || (*homes)[1] + moved[1].room <= (*homes)[0]);
}

// larp-loader relocate.rs tests (upstream #4383): every header, section,
// exception-table and relocation read is bounded by SizeOfImage, and the
// optional header must hold and count directories 3 and 5.
TEST(relocate_full_optional_header_with_empty_directories_is_a_layout) {
  std::vector<u8> bytes(0x2000, 0);
  headers(bytes, 0x2000);
  CHECK(layout_ok(bytes));
}

TEST(relocate_optional_header_holding_the_read_directories_is_enough) {
  std::vector<u8> bytes(0x2000, 0);
  const usize optional = headers(bytes, 0x2000);
  put<u16>(bytes, kPe + 20, static_cast<u16>(kDirectories + 8 * kDirectoriesRead));
  put<u32>(bytes, optional + kRvaCount, 6);
  CHECK(layout_ok(bytes));
}

TEST(relocate_truncated_optional_header_refuses_the_layout) {
  // An optional header too short to hold directory 5 puts the relocation
  // directory read in the section table. 112 is no directories at all; 152
  // stops one entry short.
  for (const u16 size : {u16{0}, u16{112}, u16{152}, static_cast<u16>(kDirectories + 8 * kDirectoriesRead - 1)}) {
    std::vector<u8> bytes(0x2000, 0);
    const usize optional = headers(bytes, 0x2000);
    put<u16>(bytes, kPe + 20, size);
    // Section-table bytes that would read as a relocation directory pointing
    // at a DIR64 entry, were they trusted.
    const usize d = optional + kDirectories + 8 * 5;
    put<u32>(bytes, d, 0x1000);
    put<u32>(bytes, d + 4, 10);
    put<u32>(bytes, 0x1000, 0x1000);
    put<u32>(bytes, 0x1004, 10);
    put<u16>(bytes, 0x1008, 0xA000);
    CHECK(layout_refused(bytes));
  }
}

TEST(relocate_too_few_data_directories_refuses_the_layout) {
  // The header has room for all 16, but says it holds fewer than 6:
  // directory 5 is not there to read.
  for (const u32 count : {0u, 3u, 5u}) {
    std::vector<u8> bytes(0x2000, 0);
    const usize optional = headers(bytes, 0x2000);
    put<u32>(bytes, optional + kRvaCount, count);
    CHECK(layout_refused(bytes));
  }
}

TEST(relocate_exception_directory_past_the_image_refuses_the_layout) {
  // The exception directory claims a size that runs far past the image:
  // unbounded, the walk would try to collect gigabytes of function entries.
  std::vector<u8> bytes(0x2000, 0);
  const usize optional = headers(bytes, 0x2000);
  const usize d = optional + kDirectories + 8 * 3;
  put<u32>(bytes, d, 0x1000);
  put<u32>(bytes, d + 4, 0xFFFF'FFF0u);
  CHECK(layout_refused(bytes));
}

TEST(relocate_relocation_directory_past_the_image_refuses_the_layout) {
  std::vector<u8> bytes(0x2000, 0);
  const usize optional = headers(bytes, 0x2000);
  const usize d = optional + kDirectories + 8 * 5;
  put<u32>(bytes, d, 0x1000);
  put<u32>(bytes, d + 4, 0x4000);
  CHECK(layout_refused(bytes));
}

TEST(relocate_executable_section_past_the_image_refuses_the_layout) {
  // Wrapping and merely overlong extents alike: both would become inverted or
  // out-of-image ranges to slice code from.
  const std::pair<u32, u32> cases[] = {{0xFFFF'F000u, 0x2000u}, {0x1000, 0x5000}};
  for (const auto& [va, size] : cases) {
    std::vector<u8> bytes(0x2000, 0);
    const usize optional = headers(bytes, 0x2000);
    const usize first = optional + kOptionalSize;
    put<u32>(bytes, first + 8, size);              // VirtualSize
    put<u32>(bytes, first + 12, va);               // VirtualAddress
    put<u32>(bytes, first + 36, 0x2000'0000u);     // executable
    CHECK(layout_refused(bytes));
  }
}

TEST(relocate_wild_e_lfanew_refuses_the_layout_without_reading_it) {
  // e_lfanew is title-controlled and read before the mapped length is known:
  // a wild offset must fail closed inside the first-page bound.
  std::vector<u8> bytes(0x2000, 0);
  headers(bytes, 0x2000);
  put<u32>(bytes, 0x3C, 0x7FFF'0000u);
  CHECK(layout_refused(bytes));
}

TEST(relocate_dir64_slot_straddling_the_image_end_refuses_the_layout) {
  // One DIR64 entry whose 8-byte slot crosses SizeOfImage: the layout refuses
  // rather than dropping the entry, so no pointer is silently left
  // unrelocated.
  std::vector<u8> bytes(0x2000, 0);
  const usize optional = headers(bytes, 0x2000);
  const usize d = optional + kDirectories + 8 * 5;
  put<u32>(bytes, d, 0x1000);
  put<u32>(bytes, d + 4, 10);
  put<u32>(bytes, 0x1000, 0x1000);  // page RVA
  put<u32>(bytes, 0x1004, 10);      // block size
  put<u16>(bytes, 0x1008, (10u << 12) | 0xFFC);
  CHECK(layout_refused(bytes));
}

TEST(relocate_odd_sized_relocation_block_refuses_the_layout) {
  std::vector<u8> bytes(0x2000, 0);
  const usize optional = headers(bytes, 0x2000);
  const usize d = optional + kDirectories + 8 * 5;
  put<u32>(bytes, d, 0x1000);
  put<u32>(bytes, d + 4, 9);
  put<u32>(bytes, 0x1000, 0x1000);
  put<u32>(bytes, 0x1004, 9);
  put<u16>(bytes, 0x1008, 0xAFFC);
  CHECK(layout_refused(bytes));
}

TEST(relocate_exception_entries_past_the_image_are_dropped_valid_ones_kept) {
  std::vector<u8> bytes(0x2000, 0);
  const usize optional = headers(bytes, 0x2000);
  const usize d = optional + kDirectories + 8 * 3;
  put<u32>(bytes, d, 0x1000);
  put<u32>(bytes, d + 4, 24);
  // Entry 0: inside the image. Entry 1 (begins 0x1100): end past SizeOfImage.
  put<u32>(bytes, 0x1000, 0x1000);
  put<u32>(bytes, 0x1004, 0x1010);
  put<u32>(bytes, 0x100C, 0x1100);
  put<u32>(bytes, 0x1010, 0x3000);
  const u32 starts[] = {0x1000, 0x1100};
  const auto ends = relocate::function_ends(reinterpret_cast<uptr>(bytes.data()), starts);
  REQUIRE(ends.size() == 2);
  REQUIRE(ends[0].has_value());
  CHECK(*ends[0] == 0x1010);
  CHECK(!ends[1].has_value());
}

TEST(relocate_leaf_function_within_256_bytes_of_the_image_end_stops_there) {
  std::vector<u8> bytes(0x2100, 0);
  headers(bytes, 0x2000);
  std::memset(bytes.data() + 0x1F80, 0x90, 0x80);
  bytes[0x2000] = 0xC3;
  const u32 starts[] = {0x1F80};
  const auto ends = relocate::function_ends(reinterpret_cast<uptr>(bytes.data()), starts);
  REQUIRE(ends.size() == 1);
  CHECK(!ends[0].has_value());
}
