#include <windows.h>

#include <Zydis/Zydis.h>

#include <cstring>
#include <expected>
#include <filesystem>
#include <span>
#include <utility>
#include <vector>

#include "check.h"
#include "larp/core/platform.h"
#include "larp/loader/relocate.h"
#include "larp/loader/tls.h"

using namespace larp;

TEST(tls_patch_rewrites_gs_loads_but_not_rsp) {
  std::vector<u8> code;
  for (u8 reg = 0; reg < 16; ++reg) {
    const u8 load[9] = {0x65, static_cast<u8>(reg >= 8 ? 0x4C : 0x48), 0x8B, static_cast<u8>(((reg & 7) << 3) | 4),
                        0x25, 0x58, 0, 0, 0};
    code.insert(code.end(), load, load + 9);
    code.push_back(0x90);
  }
  // Not a match: REX.B set (0x49), and gs:[0x60].
  const u8 other[] = {0x65, 0x49, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x60, 0, 0, 0};
  code.insert(code.end(), other, other + sizeof other);
  const uptr at = 0x1'4000'1000, thunks = 0x1'4100'0000;
  CHECK(tls::patch(code, at, thunks) == usize{15});  // RSP (4) is left alone
  for (u8 reg = 0; reg < 16; ++reg) {
    const u8* c = code.data() + reg * 10;
    if (reg == 4) {
      CHECK(c[0] == 0x65);
      continue;
    }
    REQUIRE(c[0] == 0xE8);
    i32 rel;
    std::memcpy(&rel, c + 1, 4);
    CHECK(at + reg * 10 + 5 + static_cast<i64>(rel) == thunks + reg * tls::kThunkSize);
    CHECK(c[5] == 0x0F && c[6] == 0x1F && c[7] == 0x40 && c[8] == 0x00);
  }
  CHECK(code[160] == 0x65 && code[169] == 0x65);
}

TEST(tls_thunks_decode_as_load_lea_ret) {
  const auto page = tls::thunk_page(7);
  ZydisDecoder d;
  ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
  for (usize reg = 0; reg < 16; ++reg) {
    const u8* t = page.data() + reg * tls::kThunkSize;
    ZydisDecodedInstruction i;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    REQUIRE(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, t, 32, &i, ops)));
    CHECK(i.mnemonic == ZYDIS_MNEMONIC_MOV && ops[1].mem.segment == ZYDIS_REGISTER_GS && ops[1].mem.disp.value == 0x58);
    const ZydisRegister r = ops[0].reg.value;
    CHECK(ZydisRegisterGetId(r) == static_cast<ZyanI8>(reg));
    usize at = i.length;
    REQUIRE(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, t + at, 32 - at, &i, ops)));
    CHECK(i.mnemonic == ZYDIS_MNEMONIC_LEA && ops[0].reg.value == r && ops[1].mem.base == r &&
          ops[1].mem.disp.value == 56);
    at += i.length;
    REQUIRE(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, t + at, 32 - at, &i, ops)));
    CHECK(i.mnemonic == ZYDIS_MNEMONIC_RET);
  }
}

TEST(tls_near_block_is_in_rel32_reach) {
  const uptr base = reinterpret_cast<uptr>(GetModuleHandleW(L"kernel32.dll"));
  auto b = tls::near_block(base, 0x100000, 0x3000);
  REQUIRE(b.has_value());
  const i64 dist = static_cast<i64>(reinterpret_cast<uptr>(*b)) - static_cast<i64>(base);
  CHECK(dist > -(i64{1} << 31) && dist < (i64{1} << 31));
  CHECK((*b)[0] == 0 && (*b)[0x2FFF] == 0);
  VirtualFree(*b, 0, MEM_RELEASE);
}

TEST(relocate_move_data_reaims_every_reference) {
  // A private copy, so patching its code touches nothing the process uses.
  namespace fs = std::filesystem;
  const fs::path copy = check::work_dir() / "reloc_test_d3d12.dll";
  std::error_code ec;
  fs::copy_file("C:/Windows/System32/d3d12.dll", copy, fs::copy_options::overwrite_existing, ec);
  REQUIRE(!ec);
  HMODULE h = LoadLibraryExW(copy.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
  REQUIRE(h != nullptr);
  const uptr base = reinterpret_cast<uptr>(h);
  // The first 64-byte piece of a data section that code addresses and that
  // no relocated pointer reaches.
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
  const auto* sec = IMAGE_FIRST_SECTION(nt);
  relocate::Moved m{};
  relocate::Found found;
  bool have = false;
  for (unsigned s = 0; s < nt->FileHeader.NumberOfSections && !have; ++s) {
    if ((sec[s].Characteristics & IMAGE_SCN_MEM_WRITE) == 0 || (sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
    for (u32 off = 0; off + 64 <= sec[s].Misc.VirtualSize && !have; off += 64) {
      relocate::Moved probe{sec[s].VirtualAddress + off, 64, 256, 0};
      auto r = relocate::search(base, std::span(&probe, 1));
      if (r || r.error().code != relocate::MoveErrc::Sites || r.error().got == 0) continue;
      probe.sites = r.error().got;
      auto ok = relocate::search(base, std::span(&probe, 1));
      if (!ok) continue;
      m = probe;
      found = *ok;
      have = true;
    }
  }
  REQUIRE(have);
  std::vector<u8> before(m.len);
  std::memcpy(before.data(), reinterpret_cast<const void*>(base + m.rva), m.len);
  std::vector<u64> old_targets;
  for (const auto& s : found.sites) {
    i32 disp;
    std::memcpy(&disp, reinterpret_cast<const void*>(base + s.field), 4);
    old_targets.push_back(static_cast<u64>(static_cast<i64>(base + s.field) + disp));  // + insn tail, same before/after
  }
  auto homes = relocate::move_data(base, std::span(&m, 1));
  REQUIRE(homes.has_value());
  REQUIRE(homes->size() == 1);
  const uptr home = (*homes)[0];
  CHECK((home & 63) == (m.rva & 63));
  CHECK(std::memcmp(reinterpret_cast<const void*>(home), before.data(), m.len) == 0);
  CHECK(*reinterpret_cast<const u8*>(home + m.len) == 0);  // room behind: zeroes
  for (usize k = 0; k < found.sites.size(); ++k) {
    i32 disp;
    std::memcpy(&disp, reinterpret_cast<const void*>(base + found.sites[k].field), 4);
    const u64 now = static_cast<u64>(static_cast<i64>(base + found.sites[k].field) + disp);
    CHECK(now - old_targets[k] == home - (base + m.rva));  // same offset, new home
  }
  FreeLibrary(h);
  fs::remove(copy, ec);
}

// larp-loader tls.rs tests at 06c7b857: a thunk out of rel32 reach is an
// error, and nothing of that site is written.
TEST(tls_patch_bails_without_writing_when_thunk_out_of_reach) {
  std::vector<u8> code(16, 0xCC);
  const u8 load[9] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0};
  std::memcpy(code.data(), load, 9);
  const std::vector<u8> before = code;
  const uptr at = 0x0000'7FF6'8000'0000;
  const auto out_of_reach = tls::patch(code, at, 0x0000'01A0'0000'0000);  // |rel| > 2^31
  REQUIRE(!out_of_reach.has_value());
  CHECK(out_of_reach.error().code == Errc::OutOfRange);
  CHECK(code == before);

  const uptr thunks = 0x0000'7FF6'9000'0000;
  const auto in_reach = tls::patch(code, at, thunks);
  REQUIRE(in_reach.has_value());
  CHECK(*in_reach == 1);
  CHECK(code[0] == 0xE8);
  const i32 rel = static_cast<i32>(static_cast<i64>(thunks) - static_cast<i64>(at + 5));
  CHECK(std::memcmp(code.data() + 1, &rel, 4) == 0);
  const u8 nop4[4] = {0x0F, 0x1F, 0x40, 0x00};
  CHECK(std::memcmp(code.data() + 5, nop4, 4) == 0);
}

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
  const auto homes = relocate::move_data(reinterpret_cast<uptr>(at), std::span(&moved, 1));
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
    const auto homes = relocate::move_data(image.base(), std::span(&c.moved, 1));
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
  const auto homes = relocate::move_data(image.base(), {});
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
  const auto homes = relocate::move_data(reinterpret_cast<uptr>(at), moved);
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
