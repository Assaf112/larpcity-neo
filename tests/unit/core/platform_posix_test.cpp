// platform_posix.cpp's own cases: the limits and races of its write watch and of its file replacement. Built on
// Linux only (cmake/LinuxTests.cmake). The write watch tests run twice there: with the kernel's watch where the
// kernel has it, and with LARP_WRITE_WATCH=mprotect, the signal way (ctest larp_unit_write_watch_mprotect).
#if !defined(__linux__)
#error "platform_posix_test.cpp tests the Linux implementation (cmake/LinuxTests.cmake builds it on Linux only)"
#endif

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "larp/core/platform.h"

using namespace larp;

namespace {

std::string read_all(const Path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

TEST(vm_write_watch_more_reservations_than_slots_fail_without_hanging) {
  const usize ps = vm::page_size();
  std::vector<void*> held;
  bool refused = false;
  for (int i = 0; i < 80 && !refused; ++i) {
    auto r = vm::reserve(ps, nullptr, vm::kWriteWatch);
    if (r) {
      held.push_back(*r);
    } else {
      refused = true;
      CHECK(r.error().code == Errc::OutOfMemory);
    }
  }
  CHECK(refused);
  CHECK(held.size() <= 64);
  for (void* p : held) vm::release(p);
  // The slots are free again.
  auto again = vm::reserve(ps, nullptr, vm::kWriteWatch);
  REQUIRE(again.has_value());
  vm::release(*again);
}

TEST(vm_write_watch_commit_reports_a_refused_protection) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(4 * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  u8* const base = static_cast<u8*>(*r);
  // A hole in the reservation behind its back: the kernel refuses to protect the range across it.
  REQUIRE(munmap(base + 2 * ps, ps) == 0);
  CHECK(!vm::commit(base, 4 * ps, vm::Prot::RW).has_value());
  CHECK(!vm::protect(base, 4 * ps, vm::Prot::R).has_value());
  vm::release(base);
}

// A write that races a reset is either in that reset's answer or marked for the next one; no page is left
// writable without being marked (a later write would then go unseen).
TEST(vm_write_watch_keeps_every_write_under_concurrent_resets) {
  const usize ps = vm::page_size();
  constexpr usize kPages = 16;
  auto r = vm::reserve(kPages * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  REQUIRE(vm::commit(*r, kPages * ps, vm::Prot::RW).has_value());
  volatile u8* const base = static_cast<u8*>(*r);
  std::vector<void*> pages(kPages);
  for (int round = 0; round < 20; ++round) {
    std::atomic<bool> stop{false};
    std::thread writer([&] {
      for (u32 i = 0; !stop.load(std::memory_order_relaxed); ++i)
        base[(i * 7 % kPages) * ps + i % 64] = static_cast<u8>(i);
    });
    for (int resets = 0; resets < 200; ++resets) REQUIRE(vm::written(*r, kPages * ps, pages, true).has_value());
    stop.store(true);
    writer.join();
    REQUIRE(vm::written(*r, kPages * ps, pages, true).has_value());
    // Every page now unwritten: one write each must be seen.
    for (usize p = 0; p < kPages; ++p) base[p * ps] = 1;
    auto n = vm::written(*r, kPages * ps, pages, false);
    REQUIRE(n.has_value());
    CHECK(*n == kPages);
  }
  vm::release(*r);
}

TEST(file_atomic_write_keeps_the_replaced_files_mode) {
  const Path dir = check::temp_dir() / "larp-unit-atomic-mode";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  const Path p = dir / "private.bin";
  {
    std::ofstream(p) << "old";
  }
  REQUIRE(chmod(p.c_str(), 0600) == 0);
  const u8 bytes[] = {'n', 'e', 'w'};
  REQUIRE(write_file_atomic(p, bytes).has_value());
  struct stat st{};
  REQUIRE(stat(p.c_str(), &st) == 0);
  CHECK((st.st_mode & 07777) == 0600);
  CHECK(read_all(p) == "new");
  std::filesystem::remove_all(dir, ec);
}

TEST(file_atomic_write_never_writes_through_a_planted_link) {
  const Path dir = check::temp_dir() / "larp-unit-atomic-link";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  const Path target = dir / "target.bin";
  const Path victim = dir / "victim.bin";
  {
    std::ofstream(victim) << "original";
  }
  // Links at the temp names this thread may pick (the old scheme's, and the first of every numbered one).
  const std::string stem = target.string() + ".tmp" + std::to_string(getpid()) + "-" + std::to_string(gettid());
  REQUIRE(symlink(victim.c_str(), stem.c_str()) == 0);
  for (int n = 0; n < 4096; ++n) REQUIRE(symlink(victim.c_str(), (stem + "-" + std::to_string(n)).c_str()) == 0);
  const u8 bytes[] = {'n', 'e', 'w'};
  const auto result = write_file_atomic(target, bytes);
  // Either it found a free name or it gave up; it never wrote into the victim.
  CHECK(read_all(victim) == "original");
  if (result) CHECK(read_all(target) == "new");
  std::filesystem::remove_all(dir, ec);
}
