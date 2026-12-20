// platform_linux.cpp's own cases: the limits and races of its write watch and of its file replacement. Built on
// Linux only (cmake/LinuxTests.cmake). The write watch tests run twice there: with the kernel's watch where the
// kernel has it, and with LARP_WRITE_WATCH=mprotect, the signal way (ctest larp_unit_write_watch_mprotect).
#if !defined(__linux__)
#error "platform_linux_test.cpp tests the Linux implementation (cmake/LinuxTests.cmake builds it on Linux only)"
#endif

#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "check.h"
#include "larp/core/platform.h"

using namespace larp;

namespace {

std::string read_all(const Path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A failed REQUIRE returns from the test at once: what it holds is let go by these.
struct Reservation {
  void* at;
  ~Reservation() { vm::release(at); }
};
struct Folder {
  Path dir;
  explicit Folder(const char* name) : dir(check::temp_dir() / name) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
  }
  ~Folder() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
  Folder(const Folder&) = delete;
  Folder& operator=(const Folder&) = delete;
};
// Writes into `pages` pages at `base` until it goes out of scope, which stops and joins it.
class Writer {
 public:
  Writer(volatile u8* base, usize pages, usize page_size)
      : thread_([this, base, pages, page_size] {
          for (u32 i = 0; !stop_.load(std::memory_order_relaxed); ++i)
            base[(i * 7 % pages) * page_size + i % 64] = static_cast<u8>(i);
        }) {}
  ~Writer() {
    stop_.store(true);
    thread_.join();
  }
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

 private:
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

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
  const Reservation held{*r};
  u8* const base = static_cast<u8*>(*r);
  // A hole in the reservation behind its back: the kernel refuses to protect the range across it.
  const int unmapped = munmap(base + 2 * ps, ps);
  REQUIRE(unmapped == 0);
  const auto committed = vm::commit(base, 4 * ps, vm::Prot::RW);
  const auto protected_ = vm::protect(base, 4 * ps, vm::Prot::R);
  CHECK(!committed.has_value());
  CHECK(!protected_.has_value());
}

// A write that races a reset is either in that reset's answer or marked for the next one; no page is left
// writable without being marked (a later write would then go unseen).
TEST(vm_write_watch_keeps_every_write_under_concurrent_resets) {
  const usize ps = vm::page_size();
  constexpr usize kPages = 16;
  auto r = vm::reserve(kPages * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  const auto committed = vm::commit(*r, kPages * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  volatile u8* const base = static_cast<u8*>(*r);
  std::vector<void*> pages(kPages);
  for (int round = 0; round < 20; ++round) {
    bool reset = true;
    {
      const Writer writer(base, kPages, ps);
      for (int resets = 0; resets < 200 && reset; ++resets)
        reset = vm::written(*r, kPages * ps, pages, true).has_value();
    }
    // The writer is joined: from here on a failure may end the test.
    REQUIRE(reset);
    const auto last_reset = vm::written(*r, kPages * ps, pages, true);
    REQUIRE(last_reset.has_value());
    // Every page now unwritten: one write each must be seen.
    for (usize p = 0; p < kPages; ++p) base[p * ps] = 1;
    const auto n = vm::written(*r, kPages * ps, pages, false);
    REQUIRE(n.has_value());
    CHECK(*n == kPages);
  }
}

// A list too small for the written pages: `more` is set, and the calls after it bring the rest, each page once.
TEST(vm_write_watch_a_short_list_loses_no_page) {
  const usize ps = vm::page_size();
  constexpr usize kPages = 9;
  auto r = vm::reserve(kPages * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  const auto committed = vm::commit(*r, kPages * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  volatile u8* const base = static_cast<u8*>(*r);
  for (const usize p : {0, 1, 3, 4, 5, 7, 8}) base[p * ps] = 1;
  std::vector<int> seen(kPages, 0);
  bool more = true;
  for (int calls = 0; more && calls < 20; ++calls) {
    void* two[2] = {};
    const auto n = vm::written(*r, kPages * ps, two, true, &more);
    REQUIRE(n.has_value());
    REQUIRE(*n <= 2);
    if (*n == 2) CHECK(more);
    for (usize i = 0; i < *n; ++i) {
      const usize page = (reinterpret_cast<uptr>(two[i]) - reinterpret_cast<uptr>(*r)) / ps;
      REQUIRE(page < kPages);
      ++seen[page];
    }
  }
  CHECK(!more);
  CHECK(seen == std::vector<int>({1, 1, 0, 1, 1, 1, 0, 1, 1}));
}

// Asking without a reset keeps the marks, and an answer holds pages of the range asked for alone.
TEST(vm_write_watch_asking_keeps_marks_and_stays_in_its_range) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(6 * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  const auto committed = vm::commit(*r, 6 * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  u8* const base = static_cast<u8*>(*r);
  for (usize p = 0; p < 6; ++p) static_cast<volatile u8*>(base)[p * ps] = 1;
  std::vector<void*> pages(6);
  for (int twice = 0; twice < 2; ++twice) {
    const auto all = vm::written(base, 6 * ps, pages, false);
    REQUIRE(all.has_value());
    CHECK(*all == 6);
  }
  // Two pages in the middle, reset: the others keep their marks.
  const auto middle = vm::written(base + 2 * ps, 2 * ps, pages, true);
  REQUIRE(middle.has_value());
  REQUIRE(*middle == 2);
  CHECK(pages[0] == base + 2 * ps && pages[1] == base + 3 * ps);
  const auto rest = vm::written(base, 6 * ps, pages, false);
  REQUIRE(rest.has_value());
  REQUIRE(*rest == 4);
  CHECK(pages[0] == base && pages[1] == base + ps && pages[2] == base + 4 * ps && pages[3] == base + 5 * ps);
}

TEST(vm_write_watch_memory_without_a_watch_is_an_error) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(ps);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  void* page = nullptr;
  const auto n = vm::written(*r, ps, std::span(&page, 1), false);
  CHECK(!n.has_value());
}

// A protection change keeps what was written and what was not; the old protection is the page's own, not the one the
// watch gave it.
TEST(vm_write_watch_protection_changes_keep_the_marks) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(2 * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  u8* const base = static_cast<u8*>(*r);
  const auto committed = vm::commit(base, 2 * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  static_cast<volatile u8*>(base)[0] = 1;
  vm::Prot first = vm::Prot::None, second = vm::Prot::None;
  const auto read_only = vm::protect(base, 2 * ps, vm::Prot::R, &first);
  const auto writable = vm::protect(base + ps, ps, vm::Prot::RW, &second);
  REQUIRE(read_only.has_value() && writable.has_value());
  CHECK(first == vm::Prot::RW);
  CHECK(second == vm::Prot::R);
  std::vector<void*> pages(2);
  const auto before = vm::written(base, 2 * ps, pages, false);
  REQUIRE(before.has_value());
  REQUIRE(*before == 1);
  CHECK(pages[0] == base);
  static_cast<volatile u8*>(base)[ps] = 1;
  const auto after = vm::written(base, 2 * ps, pages, false);
  REQUIRE(after.has_value());
  CHECK(*after == 2);
}

// Pages given back and committed again are zero, unwritten and still watched.
TEST(vm_write_watch_survives_a_decommit) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(2 * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  u8* const base = static_cast<u8*>(*r);
  const auto committed = vm::commit(base, 2 * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  for (usize p = 0; p < 2; ++p) static_cast<volatile u8*>(base)[p * ps] = 7;
  vm::decommit(base, 2 * ps);
  const auto again = vm::commit(base, 2 * ps, vm::Prot::RW);
  REQUIRE(again.has_value());
  std::vector<void*> pages(2);
  const auto clean = vm::written(base, 2 * ps, pages, false);
  REQUIRE(clean.has_value());
  CHECK(*clean == 0);
  CHECK(base[0] == 0 && base[ps] == 0);
  static_cast<volatile u8*>(base)[ps] = 1;
  const auto one = vm::written(base, 2 * ps, pages, false);
  REQUIRE(one.has_value());
  REQUIRE(*one == 1);
  CHECK(pages[0] == base + ps);
}

// Watched reservations come and go while a thread writes into another one: its faults find their slot all the time.
TEST(vm_write_watch_other_reservations_come_and_go_under_a_writer) {
  const usize ps = vm::page_size();
  constexpr usize kPages = 8;
  auto r = vm::reserve(kPages * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  const auto committed = vm::commit(*r, kPages * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  std::vector<void*> pages(kPages);
  bool fine = true;
  {
    const Writer writer(static_cast<u8*>(*r), kPages, ps);
    for (int i = 0; i < 400 && fine; ++i) {
      auto other = vm::reserve(ps, nullptr, vm::kWriteWatch);
      fine = other.has_value() && vm::written(*r, kPages * ps, pages, true).has_value();
      if (other) vm::release(*other);
    }
  }
  CHECK(fine);
}

// Only a reservation's own start lets it go: another address, none, or one let go already does nothing.
TEST(vm_release_of_what_is_no_reservation_does_nothing) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(2 * ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  u8* const base = static_cast<u8*>(*r);
  const auto committed = vm::commit(base, 2 * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  base[ps] = 5;
  vm::release(nullptr);
  vm::release(base + ps);
  CHECK(base[ps] == 5);
  auto gone = vm::reserve(ps);
  REQUIRE(gone.has_value());
  vm::release(*gone);
  vm::release(*gone);
  CHECK(base[ps] == 5);
}

TEST(file_atomic_write_keeps_the_replaced_files_mode) {
  const Folder folder("larp-unit-atomic-mode");
  const Path p = folder.dir / "private.bin";
  {
    std::ofstream(p) << "old";
  }
  const int restricted = chmod(p.c_str(), 0600);
  REQUIRE(restricted == 0);
  const u8 bytes[] = {'n', 'e', 'w'};
  const auto replaced = write_file_atomic(p, bytes);
  REQUIRE(replaced.has_value());
  struct stat st{};
  const int asked = stat(p.c_str(), &st);
  REQUIRE(asked == 0);
  CHECK((st.st_mode & 07777) == 0600);
  CHECK(read_all(p) == "new");
}

TEST(file_atomic_write_never_writes_through_a_planted_link) {
  const Folder folder("larp-unit-atomic-link");
  const Path target = folder.dir / "target.bin";
  const Path victim = folder.dir / "victim.bin";
  {
    std::ofstream(victim) << "original";
  }
  // Links at the temp names this thread may pick (the old scheme's, and the first of every numbered one).
  const std::string stem = target.string() + ".tmp" + std::to_string(getpid()) + "-" + std::to_string(gettid());
  bool planted = symlink(victim.c_str(), stem.c_str()) == 0;
  for (int n = 0; n < 4096 && planted; ++n)
    planted = symlink(victim.c_str(), (stem + "-" + std::to_string(n)).c_str()) == 0;
  REQUIRE(planted);
  const u8 bytes[] = {'n', 'e', 'w'};
  const auto result = write_file_atomic(target, bytes);
  // Either it found a free name or it gave up; it never wrote into the victim.
  CHECK(read_all(victim) == "original");
  if (result) CHECK(read_all(target) == "new");
}

// The file cannot be replaced: an error, and no temporary file stays behind.
TEST(file_atomic_write_that_fails_leaves_nothing_behind) {
  const Folder folder("larp-unit-atomic-fails");
  const Path target = folder.dir / "target";
  std::error_code ec;
  std::filesystem::create_directories(target / "a folder is no file to replace", ec);
  REQUIRE(!ec);
  const u8 bytes[] = {'n', 'e', 'w'};
  const auto written = write_file_atomic(target, bytes);
  const auto nowhere = write_file_atomic(folder.dir / "missing" / "file", bytes);
  CHECK(!written.has_value());
  CHECK(!nowhere.has_value());
  usize entries = 0;
  for (std::filesystem::directory_iterator it(folder.dir, ec), end; !ec && it != end; it.increment(ec)) ++entries;
  CHECK(entries == 1);  // the folder itself
}

// patch_code: the range can be written while `write` runs, then has the protection it had, or the one asked for.
TEST(vm_patch_code_writes_and_gives_the_protection_back) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(2 * ps);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  u8* const base = static_cast<u8*>(*r);
  const auto committed = vm::commit(base, 2 * ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  const auto executable = vm::protect(base, 2 * ps, vm::Prot::RX);
  REQUIRE(executable.has_value());
  const u8 answer[] = {0xB8, 42, 0, 0, 0, 0xC3};  // mov eax, 42; ret
  // Across the page boundary: both pages are opened and closed again.
  u8* const at = base + ps - 3;
  const auto patched = vm::patch_code(at, sizeof answer, [&] { std::copy(std::begin(answer), std::end(answer), at); });
  REQUIRE(patched.has_value());
  const int got = reinterpret_cast<int (*)()>(at)();
  CHECK(got == 42);
  vm::Prot first = vm::Prot::None, second = vm::Prot::None;
  const auto asked_first = vm::protect(base, ps, vm::Prot::RX, &first);
  const auto asked_second = vm::protect(base + ps, ps, vm::Prot::RX, &second);
  REQUIRE(asked_first.has_value() && asked_second.has_value());
  CHECK(first == vm::Prot::RX);
  CHECK(second == vm::Prot::RX);
  const auto closed = vm::patch_code(base, 1, [&] { base[0] = 0xC3; }, vm::Prot::R);
  REQUIRE(closed.has_value());
  vm::Prot after = vm::Prot::None;
  const auto asked = vm::protect(base, ps, vm::Prot::R, &after);
  REQUIRE(asked.has_value());
  CHECK(after == vm::Prot::R);
}

TEST(vm_patch_code_of_nothing_or_nowhere_never_writes) {
  int calls = 0;
  const auto nothing = vm::patch_code(nullptr, 0, [&] { ++calls; });
  CHECK(nothing.has_value());
  const usize ps = vm::page_size();
  auto r = vm::reserve(ps);
  REQUIRE(r.has_value());
  vm::release(*r);
  const auto nowhere = vm::patch_code(*r, 4, [&] { ++calls; });
  CHECK(!nowhere.has_value());
  CHECK(calls == 0);
}

// The watch takes only the writes that are its own: one to a page its owner made read-only still ends the process.
TEST(vm_write_watch_a_forbidden_write_is_still_a_fault) {
  const usize ps = vm::page_size();
  auto r = vm::reserve(ps, nullptr, vm::kWriteWatch);
  REQUIRE(r.has_value());
  const Reservation held{*r};
  const auto committed = vm::commit(*r, ps, vm::Prot::RW);
  REQUIRE(committed.has_value());
  static_cast<volatile u8*>(*r)[0] = 1;
  const auto read_only = vm::protect(*r, ps, vm::Prot::R);
  REQUIRE(read_only.has_value());
  const pid_t child = fork();
  if (child == 0) {
    const rlimit no_core{0, 0};
    setrlimit(RLIMIT_CORE, &no_core);
    alarm(10);  // a fault taken for the watch's own would come again for ever
    static_cast<volatile u8*>(*r)[0] = 2;
    _exit(0);
  }
  REQUIRE(child > 0);
  int status = 0;
  const pid_t ended = waitpid(child, &status, 0);
  REQUIRE(ended == child);
  CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
}

TEST(file_mapping_moves_and_lets_the_old_one_go) {
  const Folder folder("larp-unit-mapping");
  const Path one = folder.dir / "one", two = folder.dir / "two";
  { std::ofstream(one) << "first"; }
  { std::ofstream(two) << "second"; }
  auto a = MappedFile::open_read(one);
  auto b = MappedFile::open_read(two);
  REQUIRE(a.has_value() && b.has_value());
  *a = std::move(*b);
  const std::string moved(reinterpret_cast<const char*>(a->bytes().data()), a->bytes().size());
  CHECK(moved == "second");
  CHECK(b->bytes().empty());
  MappedFile& same = *a;
  *a = std::move(same);
  CHECK(a->bytes().size() == 6);
}
