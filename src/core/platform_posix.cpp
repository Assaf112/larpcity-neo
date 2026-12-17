// larp core's operating-system layer on POSIX (Linux): platform_win.cpp's
// counterpart for the pure libraries and their tests (design §10.2 file 6:
// "Unit on both operating systems"). It keeps Windows' rules where callers
// rely on them: reservations on 64 KiB boundaries, a release by base alone,
// and write watch (GetWriteWatch) on a kWriteWatch reservation.
//
// Write watch the way Proton has it, where the kernel can (Linux 6.7+): the reservation is registered with a
// userfaultfd in asynchronous write-protect mode, a write marks its page in the kernel without a signal, and
// PAGEMAP_SCAN lists the written pages and protects them again in one call. Otherwise (or with
// LARP_WRITE_WATCH=mprotect) as Wine has it: a watched page that may be written is kept read-only until its
// first write; the SIGSEGV handler marks it written and gives it its protection back; a reset takes the write
// away again. The fallback costs a signal and an mprotect per page and frame: the title ran at 3-7 fps with it.

#if !defined(__linux__)
#error "platform_posix.cpp is the Linux implementation (CMakeLists.txt builds it on Linux only)"
#endif

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/futex.h>
#include <linux/userfaultfd.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "larp/core/platform.h"

namespace larp {

namespace {

constexpr usize kGranularity = 64 * 1024;

int posix_prot(vm::Prot p) noexcept {
  switch (p) {
    case vm::Prot::None:
      return PROT_NONE;
    case vm::Prot::R:
      return PROT_READ;
    case vm::Prot::RW:
      return PROT_READ | PROT_WRITE;
    case vm::Prot::RX:
      return PROT_READ | PROT_EXEC;
    case vm::Prot::RWX:
      return PROT_READ | PROT_WRITE | PROT_EXEC;
  }
  return PROT_NONE;
}

vm::Prot from_posix(bool r, bool w, bool x) noexcept {
  if (x) return w ? vm::Prot::RWX : vm::Prot::RX;
  if (w) return vm::Prot::RW;
  return r ? vm::Prot::R : vm::Prot::None;
}

bool writable(vm::Prot p) noexcept { return p == vm::Prot::RW || p == vm::Prot::RWX; }

// The protection a watched page has while unwritten: its own without the write.
int without_write(vm::Prot p) noexcept { return posix_prot(p) & ~PROT_WRITE; }

Error last_error() noexcept { return Error{Errc::Platform, errno, 0}; }

// Every reservation's size, for release(base) (munmap needs the length).
struct Reservations {
  std::mutex lock;
  std::map<uptr, usize> sizes;
};
Reservations& reservations() noexcept {
  static Reservations r;
  return r;
}

// The kernel's write watch (userfaultfd, asynchronous write protection, PAGEMAP_SCAN), opened once: -1 when the
// kernel or the system refuses it, or LARP_WRITE_WATCH=mprotect asks for the signal way.
struct KernelWatch {
  int uffd = -1;
  int pagemap = -1;
};
const KernelWatch& kernel_watch() noexcept {
  static const KernelWatch k = [] {
    KernelWatch w;
    if (const char* v = std::getenv("LARP_WRITE_WATCH"); v != nullptr && std::strcmp(v, "mprotect") == 0) return w;
    const int uffd = static_cast<int>(syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY));
    if (uffd < 0) return w;
    uffdio_api api{};
    api.api = UFFD_API;
    api.features = UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED;
    const int pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (ioctl(uffd, UFFDIO_API, &api) != 0 || pagemap < 0) {
      close(uffd);
      if (pagemap >= 0) close(pagemap);
      return w;
    }
    // PAGEMAP_SCAN (Linux 6.7) lists and resets the written pages; a kernel with the asynchronous write protection
    // but without the scan would take reservations it cannot answer for. One scan of a page of our own tells.
    void* const probe = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    bool scans = false;
    if (probe != MAP_FAILED) {
      page_region region{};
      pm_scan_arg arg{};
      arg.size = sizeof arg;
      arg.start = reinterpret_cast<u64>(probe);
      arg.end = arg.start + 4096;
      arg.vec = reinterpret_cast<u64>(&region);
      arg.vec_len = 1;
      arg.category_mask = PAGE_IS_WRITTEN;
      arg.return_mask = PAGE_IS_WRITTEN;
      scans = ioctl(pagemap, PAGEMAP_SCAN, &arg) >= 0;
      munmap(probe, 4096);
    }
    if (!scans) {
      close(uffd);
      close(pagemap);
      return w;
    }
    w.uffd = uffd;
    w.pagemap = pagemap;
    return w;
  }();
  return k;
}

// Registers [at, at+size) with the kernel's write watch and protects it: nothing in it counts as written. False
// when the kernel refuses (the caller falls back to the signal way for this reservation).
bool kernel_watch_range(uptr at, usize size) noexcept {
  const KernelWatch& k = kernel_watch();
  if (k.uffd < 0) return false;
  uffdio_register reg{};
  reg.range.start = at;
  reg.range.len = size;
  reg.mode = UFFDIO_REGISTER_MODE_WP;
  if (ioctl(k.uffd, UFFDIO_REGISTER, &reg) != 0) return false;
  uffdio_writeprotect wp{};
  wp.range.start = at;
  wp.range.len = size;
  wp.mode = UFFDIO_WRITEPROTECT_MODE_WP;
  return ioctl(k.uffd, UFFDIO_WRITEPROTECT, &wp) == 0;
}

// A watched page's state in the signal way. A page is protected without its write while kClean and has its own
// protection while kWritten. The two passages between them, the handler's (kClaiming) and a reset's (kResetting),
// each change the protection while they hold the page; nobody else touches its protection meanwhile, so a write
// cannot slip between the state and the protection.
enum PageState : u8 { kClean = 0, kWritten = 1, kClaiming = 2, kResetting = 3 };

// A kWriteWatch reservation. The SIGSEGV handler reads the table without a lock: a slot is filled before its `base`
// is published; release() unpublishes it and waits until no handler is inside the table before it frees anything.
struct Watch {
  std::atomic<uptr> base{0};
  usize size = 0;
  std::unique_ptr<std::atomic<u8>[]> state;  // PageState
  std::unique_ptr<std::atomic<u8>[]> prot;   // the page's own protection (vm::Prot)
  bool kernel = false;                       // the kernel keeps the written state (kernel_watch): no signal, no table
};
constexpr usize kWatches = 64;
std::array<Watch, kWatches> g_watches;
std::mutex g_watch_lock;                    // fills and empties slots; the handler never takes it
std::atomic<u32> g_in_handler{0};           // handlers between their look-up and their return
std::atomic<usize> g_handler_page_size{0};  // sysconf() is not for a signal handler: read before it is installed
struct sigaction g_old_segv{};
std::once_flag g_segv_once;

Watch* watch_of(uptr at) noexcept {
  for (Watch& w : g_watches) {
    const uptr base = w.base.load(std::memory_order_seq_cst);
    if (base != 0 && at >= base && at < base + w.size) return &w;
  }
  return nullptr;
}

// The signal handler's calls: the system calls themselves, no libc wrapper and no lock.
long raw_mprotect(uptr at, usize len, int prot) noexcept { return syscall(SYS_mprotect, at, len, prot); }
void raw_yield() noexcept { syscall(SYS_sched_yield); }

// The first write to a watched page that may be written: marks it and gives it its protection back. True when the
// faulting write may run again.
bool claim_page(uptr at) noexcept {
  Watch* const w = watch_of(at);
  if (w == nullptr || w->kernel) return false;
  const usize ps = g_handler_page_size.load(std::memory_order_relaxed);
  const uptr base = w->base.load(std::memory_order_relaxed);
  const usize page = (at - base) / ps;
  const auto own = static_cast<vm::Prot>(w->prot[page].load(std::memory_order_relaxed));
  if (!writable(own)) return false;
  std::atomic<u8>& state = w->state[page];
  for (;;) {
    u8 s = state.load(std::memory_order_acquire);
    if (s == kClean || s == kWritten) {
      // kWritten while the write faulted: the protection is behind the state (a protect() racing the write); set it.
      if (!state.compare_exchange_weak(s, kClaiming, std::memory_order_acq_rel)) continue;
      const bool ok = raw_mprotect(base + page * ps, ps, posix_prot(own)) == 0;
      state.store(kWritten, std::memory_order_release);
      return ok;
    }
    raw_yield();  // another thread holds the page for its mprotect: a moment
  }
}

bool claim(uptr at) noexcept {
  g_in_handler.fetch_add(1, std::memory_order_seq_cst);
  const bool ours = claim_page(at);
  g_in_handler.fetch_sub(1, std::memory_order_release);
  return ours;
}

void on_segv(int sig, siginfo_t* info, void* context) {
  if (claim(reinterpret_cast<uptr>(info->si_addr))) return;
  // Not ours: whoever handled it before, else the default (the process ends).
  if (g_old_segv.sa_flags & SA_SIGINFO) {
    if (g_old_segv.sa_sigaction) return g_old_segv.sa_sigaction(sig, info, context);
  } else if (g_old_segv.sa_handler != SIG_DFL && g_old_segv.sa_handler != SIG_IGN) {
    return g_old_segv.sa_handler(sig);
  }
  signal(SIGSEGV, SIG_DFL);
  raise(SIGSEGV);
}

void install_segv() noexcept {
  std::call_once(g_segv_once, [] {
    g_handler_page_size.store(static_cast<usize>(sysconf(_SC_PAGESIZE)), std::memory_order_relaxed);
    struct sigaction sa{};
    sa.sa_sigaction = &on_segv;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &g_old_segv);
  });
}

enum class Watched { No, Done, Failed };

// Records the protection of [at, at+size) in a watched reservation and gives its pages the one they have while
// unwritten. Failed (errno set) when the kernel refuses a protection: the record then holds what was asked, the
// pages before the failing one have it, the rest keep theirs.
Watched watched_protect(void* at, usize size, vm::Prot prot) noexcept {
  const uptr a = reinterpret_cast<uptr>(at);
  Watch* w = watch_of(a);
  if (!w) return Watched::No;
  const usize ps = vm::page_size();
  const uptr base = w->base.load(std::memory_order_relaxed);
  if (w->kernel) {
    // The kernel's write protection lives beside the page's own: one mprotect for the range.
    const uptr first = a / ps * ps;
    const uptr end = std::min<uptr>((a + size + ps - 1) / ps * ps, base + w->size);
    for (usize p = (first - base) / ps; p * ps < end - base; ++p)
      w->prot[p].store(static_cast<u8>(prot), std::memory_order_relaxed);
    return mprotect(reinterpret_cast<void*>(first), end - first, posix_prot(prot)) == 0 ? Watched::Done
                                                                                        : Watched::Failed;
  }
  for (usize p = (a - base) / ps; p < (a - base + size + ps - 1) / ps && p * ps < w->size; ++p) {
    w->prot[p].store(static_cast<u8>(prot), std::memory_order_relaxed);
    const bool done = w->state[p].load(std::memory_order_acquire) == kWritten;
    if (mprotect(reinterpret_cast<void*>(base + p * ps), ps, done ? posix_prot(prot) : without_write(prot)) != 0)
      return Watched::Failed;
  }
  return Watched::Done;
}

// The protection of the mapping that holds `at`, from /proc/self/maps.
vm::Prot mapped_prot(uptr at) noexcept {
  const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return vm::Prot::None;
  std::string text;
  char chunk[4096];
  for (ssize_t n; (n = read(fd, chunk, sizeof chunk)) > 0;) text.append(chunk, static_cast<usize>(n));
  close(fd);
  usize line = 0;
  while (line < text.size()) {
    const usize end = text.find('\n', line);
    unsigned long long lo = 0, hi = 0;
    char perms[5] = {};
    if (std::sscanf(text.c_str() + line, "%llx-%llx %4s", &lo, &hi, perms) == 3 && at >= lo && at < hi)
      return from_posix(perms[0] == 'r', perms[1] == 'w', perms[2] == 'x');
    if (end == std::string::npos) break;
    line = end + 1;
  }
  return vm::Prot::None;
}

void* map_none(void* at, usize size, int extra) noexcept {
  return mmap(at, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | extra, -1, 0);
}

// LARP_HUGEPAGES=1: reservations of 2 MiB and more are placed on a 2 MiB boundary and marked MADV_HUGEPAGE, so
// the kernel backs them with 2 MiB pages where it can (with the usual defrag=madvise it otherwise falls back to
// 4 KiB pages whenever no huge page is free at once): fewer TLB misses for the title's large heaps.
constexpr usize kHuge = usize{2} << 20;
bool hugepages() noexcept {
  static const bool on = [] {
    const char* v = std::getenv("LARP_HUGEPAGES");
    return v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0 && std::strcmp(v, "off") != 0;
  }();
  return on;
}

}  // namespace

namespace vm {

usize page_size() noexcept {
  static const usize ps = static_cast<usize>(sysconf(_SC_PAGESIZE));
  return ps;
}
usize granularity() noexcept { return kGranularity; }

Result<void*> reserve(usize size, void* at, u32 flags) noexcept {
  size = align_up(size, page_size());
  void* p = nullptr;
  if (at) {
    p = map_none(at, size, MAP_FIXED_NOREPLACE);
    if (p == MAP_FAILED) return errno == EEXIST ? err(Errc::OutOfRange, EEXIST) : std::unexpected(last_error());
    if (p != at) {  // a kernel without MAP_FIXED_NOREPLACE takes it as a hint
      munmap(p, size);
      return err(Errc::OutOfRange);
    }
  } else {
    // Over-reserve, then trim to a 64 KiB boundary as Windows places them (2 MiB for huge pages).
    const usize gran = hugepages() && size >= kHuge ? kHuge : kGranularity;
    void* const raw = map_none(nullptr, size + gran, 0);
    if (raw == MAP_FAILED) return std::unexpected(last_error());
    const uptr r = reinterpret_cast<uptr>(raw);
    const uptr aligned = align_up(r, gran);
    if (aligned > r) munmap(raw, aligned - r);
    const uptr tail = aligned + size;
    if (r + size + gran > tail) munmap(reinterpret_cast<void*>(tail), r + size + gran - tail);
    p = reinterpret_cast<void*>(aligned);
  }
  if (hugepages() && size >= kHuge) (void)madvise(p, size, MADV_HUGEPAGE);
  {
    Reservations& rs = reservations();
    const std::lock_guard<std::mutex> guard(rs.lock);
    rs.sizes[reinterpret_cast<uptr>(p)] = size;
  }
  static const bool watch_off = [] {
    const char* v = std::getenv("LARP_WRITE_WATCH");
    return v != nullptr && std::strcmp(v, "off") == 0;
  }();
  if ((flags & kWriteWatch) && !watch_off) {
    install_segv();
    bool placed = false;
    {
      const std::lock_guard<std::mutex> guard(g_watch_lock);
      for (Watch& w : g_watches) {
        if (w.base.load(std::memory_order_relaxed) != 0) continue;
        const usize pages = size / page_size();
        w.size = size;
        w.state = std::make_unique<std::atomic<u8>[]>(pages);
        w.prot = std::make_unique<std::atomic<u8>[]>(pages);
        w.kernel = kernel_watch_range(reinterpret_cast<uptr>(p), size);
        w.base.store(reinterpret_cast<uptr>(p), std::memory_order_seq_cst);
        placed = true;
        break;
      }
    }
    if (placed) return p;
    release(p);                     // after the lock: release() takes it too
    return err(Errc::OutOfMemory);  // more watched reservations than slots
  }
  return p;
}

Result<void*> reserve_near(uptr target, usize size, usize reach) noexcept {
  const usize g = granularity();
  // Outward from the target, the nearest free place first, as platform_win.cpp walks.
  for (uptr step = 0; step <= reach; step += g) {
    for (int side = 0; side < 2; ++side) {
      if (side == 0 && target < step) continue;
      const uptr cand = align_up(side ? target + step : target - step, g);
      if (cand == 0 || (cand > target ? cand - target : target - cand) + size > reach + g) continue;
      if (auto p = reserve(size, reinterpret_cast<void*>(cand))) return *p;
    }
  }
  return err(Errc::NotFound);
}

Result<void> commit(void* at, usize size, Prot prot) noexcept {
  switch (watched_protect(at, size, prot)) {
    case Watched::Done:
      return {};
    case Watched::Failed:
      return std::unexpected(last_error());
    case Watched::No:
      break;
  }
  if (mprotect(at, size, posix_prot(prot)) != 0) return std::unexpected(last_error());
  return {};
}

Result<void> protect(void* at, usize size, Prot prot, Prot* old) noexcept {
  const uptr a = reinterpret_cast<uptr>(at);
  if (Watch* w = watch_of(a)) {
    if (old) {
      const usize page = (a - w->base.load(std::memory_order_relaxed)) / page_size();
      *old = static_cast<Prot>(w->prot[page].load(std::memory_order_relaxed));
    }
    if (watched_protect(at, size, prot) == Watched::Failed) return std::unexpected(last_error());
    return {};
  }
  if (old) *old = mapped_prot(a);
  // As VirtualProtect: every page the range touches.
  const uptr first = a & ~(page_size() - 1);
  const usize len = align_up(a + size, page_size()) - first;
  if (mprotect(reinterpret_cast<void*>(first), len, posix_prot(prot)) != 0) return std::unexpected(last_error());
  return {};
}

Result<void> patch_code(void* at, usize len, FunctionRef<void()> write, std::optional<Prot> after) noexcept {
  if (len == 0) return {};
  Prot before = Prot::RX;
  if (Result<void> r = protect(at, len, Prot::RWX, &before); !r) {
    // SELinux execmem refuses RWX: write under RW, then give the range its protection (protect page-aligns the
    // extent either way).
    if (Result<void> rw = protect(at, len, Prot::RW); !rw) return std::unexpected(r.error());
    write();
    (void)protect(at, len, after.value_or(before));
    __builtin___clear_cache(static_cast<char*>(at), static_cast<char*>(at) + len);
    return {};
  }
  write();
  (void)protect(at, len, after.value_or(before));
  __builtin___clear_cache(static_cast<char*>(at), static_cast<char*>(at) + len);
  return {};
}

void decommit(void* at, usize size) noexcept {
  // Fresh inaccessible pages in place: the memory goes back, the reservation stays.
  map_none(at, size, MAP_FIXED);
  if (Watch* w = watch_of(reinterpret_cast<uptr>(at))) {
    // The fresh mapping is not registered: again, so that its pages are watched when committed.
    if (w->kernel && !kernel_watch_range(reinterpret_cast<uptr>(at), size)) w->kernel = false;
    const usize ps = page_size();
    const uptr base = w->base.load(std::memory_order_relaxed);
    for (usize p = (reinterpret_cast<uptr>(at) - base) / ps; p * ps < reinterpret_cast<uptr>(at) - base + size; ++p) {
      w->prot[p].store(static_cast<u8>(Prot::None), std::memory_order_relaxed);
      w->state[p].store(kClean, std::memory_order_release);
    }
  }
}

void release(void* at) noexcept {
  usize size = 0;
  {
    Reservations& rs = reservations();
    const std::lock_guard<std::mutex> guard(rs.lock);
    const auto it = rs.sizes.find(reinterpret_cast<uptr>(at));
    if (it == rs.sizes.end()) return;
    size = it->second;
    rs.sizes.erase(it);
  }
  {
    const std::lock_guard<std::mutex> guard(g_watch_lock);
    for (Watch& w : g_watches) {
      if (w.base.load(std::memory_order_relaxed) != reinterpret_cast<uptr>(at)) continue;
      w.base.store(0, std::memory_order_seq_cst);
      // A handler that found the slot before it was unpublished may still read it: wait for every handler inside
      // the table (each counted itself before its look-up), then free. Handlers never block, so this ends.
      while (g_in_handler.load(std::memory_order_seq_cst) != 0) sched_yield();
      w.state.reset();
      w.prot.reset();
      w.size = 0;
    }
  }
  munmap(at, size);
}

Result<usize> written(void* base, usize size, std::span<void*> pages_out, bool reset, bool* more) noexcept {
  const uptr b = reinterpret_cast<uptr>(base);
  Watch* w = watch_of(b);
  if (!w) return err(Errc::Platform, EINVAL);
  const usize ps = page_size();
  const uptr wbase = w->base.load(std::memory_order_relaxed);
  usize count = 0;
  if (w->kernel) {
    // The written pages from the kernel, protected again in the same call when `reset`.
    const uptr end = std::min<uptr>(b + size, wbase + w->size);
    uptr from = b / ps * ps;
    std::array<page_region, 256> regions{};
    while (from < end && count < pages_out.size()) {
      pm_scan_arg arg{};
      arg.size = sizeof arg;
      arg.flags = reset ? PM_SCAN_WP_MATCHING : 0;
      arg.start = from;
      arg.end = end;
      arg.vec = reinterpret_cast<u64>(regions.data());
      arg.vec_len = regions.size();
      arg.max_pages = pages_out.size() - count;
      arg.category_mask = PAGE_IS_WRITTEN;
      arg.return_mask = PAGE_IS_WRITTEN;
      const long n = ioctl(kernel_watch().pagemap, PAGEMAP_SCAN, &arg);
      if (n < 0) return err(Errc::Platform, errno);
      for (long i = 0; i < n; ++i)
        for (u64 page = regions[static_cast<usize>(i)].start; page < regions[static_cast<usize>(i)].end; page += ps)
          if (count < pages_out.size()) pages_out[count++] = reinterpret_cast<void*>(page);
      if (arg.walk_end <= from) break;
      from = arg.walk_end;
    }
    if (more) *more = count == pages_out.size();
    return count;
  }
  for (usize p = (b - wbase) / ps; p * ps < b - wbase + size && p * ps < w->size; ++p) {
    std::atomic<u8>& state = w->state[p];
    u8 s = state.load(std::memory_order_acquire);
    while (s == kClaiming) {  // a handler between its mark and its mprotect: count the page once it is through
      sched_yield();
      s = state.load(std::memory_order_acquire);
    }
    if (s != kWritten) continue;
    if (count == pages_out.size()) break;
    pages_out[count++] = reinterpret_cast<void*>(wbase + p * ps);
    // A reset takes the write away while it holds the page: a write before the mprotect is in this answer, one
    // after it faults and waits until the page is kClean, so it is marked for the next.
    if (reset && state.compare_exchange_strong(s, kResetting, std::memory_order_acq_rel)) {
      const auto own = static_cast<Prot>(w->prot[p].load(std::memory_order_relaxed));
      const bool ok = mprotect(reinterpret_cast<void*>(wbase + p * ps), ps, without_write(own)) == 0;
      const int e = errno;
      state.store(ok ? kClean : kWritten, std::memory_order_release);
      if (!ok) return err(Errc::Platform, e);
    }
  }
  if (more) *more = count == pages_out.size();
  return count;
}

}  // namespace vm

namespace thread {

u32 current_id() noexcept { return static_cast<u32>(gettid()); }

void set_name(std::string_view name) noexcept {
  char n[16];  // the kernel keeps 15 bytes and the terminator
  const usize len = name.size() < 15 ? name.size() : 15;
  std::memcpy(n, name.data(), len);
  n[len] = 0;
  pthread_setname_np(pthread_self(), n);
}

void wait_on(const std::atomic<u32>& a, u32 expected, u32 timeout_ms) noexcept {
  timespec ts{};
  timespec* timeout = nullptr;
  if (timeout_ms != 0xFFFF'FFFF) {  // INFINITE
    ts.tv_sec = timeout_ms / 1000;
    ts.tv_nsec = static_cast<long>(timeout_ms % 1000) * 1'000'000;
    timeout = &ts;
  }
  syscall(SYS_futex, const_cast<std::atomic<u32>*>(&a), FUTEX_WAIT_PRIVATE, expected, timeout, nullptr, 0);
}
void wake_one(const std::atomic<u32>& a) noexcept {
  syscall(SYS_futex, const_cast<std::atomic<u32>*>(&a), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}
void wake_all(const std::atomic<u32>& a) noexcept {
  syscall(SYS_futex, const_cast<std::atomic<u32>*>(&a), FUTEX_WAKE_PRIVATE, 0x7FFF'FFFF, nullptr, nullptr, 0);
}

u64 ticks() noexcept {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<u64>(t.tv_sec) * 1'000'000'000u + static_cast<u64>(t.tv_nsec);
}

double ticks_to_ns(u64 t) noexcept { return static_cast<double>(t); }  // ticks are nanoseconds here

u64 now_ns() noexcept { return ticks(); }

bool under_wine() noexcept { return false; }  // a Linux process, not under Wine

}  // namespace thread

// file_ holds the descriptor plus one (null: none); mapping_ is unused here.
MappedFile::MappedFile(MappedFile&& o) noexcept
    : data_(std::exchange(o.data_, nullptr)),
      size_(std::exchange(o.size_, 0)),
      file_(std::exchange(o.file_, nullptr)),
      mapping_(std::exchange(o.mapping_, nullptr)) {}

MappedFile& MappedFile::operator=(MappedFile&& o) noexcept {
  if (this != &o) {
    close();
    data_ = std::exchange(o.data_, nullptr);
    size_ = std::exchange(o.size_, 0);
    file_ = std::exchange(o.file_, nullptr);
    mapping_ = std::exchange(o.mapping_, nullptr);
  }
  return *this;
}

MappedFile::~MappedFile() { close(); }

void MappedFile::close() noexcept {
  if (data_) munmap(const_cast<u8*>(data_), size_);
  if (file_) ::close(static_cast<int>(reinterpret_cast<intptr_t>(file_)) - 1);
  data_ = nullptr;
  mapping_ = file_ = nullptr;
  size_ = 0;
}

Result<MappedFile> MappedFile::open_read(const Path& path) noexcept {
  MappedFile m;
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return std::unexpected(Error{Errc::Io, errno, 0});
  m.file_ = reinterpret_cast<void*>(static_cast<intptr_t>(fd) + 1);
  struct stat st{};
  if (fstat(fd, &st) != 0) return std::unexpected(last_error());
  if (st.st_size == 0) return m;  // empty file: an empty view
  void* const data = mmap(nullptr, static_cast<usize>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
  if (data == MAP_FAILED) return std::unexpected(last_error());
  m.data_ = static_cast<const u8*>(data);
  m.size_ = static_cast<usize>(st.st_size);
  return m;
}

// Written to a temp file beside the target, flushed, renamed over it, and the folder flushed: after a crash the
// target holds either the old bytes or the new ones. The temp file is created exclusively (never through an
// existing file or link); a replaced file keeps its permissions, a new one gets 0644 less the umask.
Result<void> write_file_atomic(const Path& path, std::span<const u8> bytes) noexcept {
  struct stat old{};
  const bool replacing = ::stat(path.c_str(), &old) == 0 && S_ISREG(old.st_mode);
  static std::atomic<u32> serial{0};
  Path tmp;
  int f = -1;
  for (int attempt = 0; attempt < 64 && f < 0; ++attempt) {
    tmp = path;
    tmp += ".tmp" + std::to_string(getpid()) + "-" + std::to_string(gettid()) + "-" +
           std::to_string(serial.fetch_add(1, std::memory_order_relaxed));
    f = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (f < 0 && errno != EEXIST) return std::unexpected(Error{Errc::Io, errno, 0});
  }
  if (f < 0) return std::unexpected(Error{Errc::Io, EEXIST, 0});
  // Closes and removes the temp file; the error is taken before either can change errno.
  const auto fail = [&](Error e) -> Result<void> {
    if (f >= 0) ::close(f);
    unlink(tmp.c_str());
    return std::unexpected(e);
  };
  if (replacing && fchmod(f, old.st_mode & 07777) != 0) return fail(last_error());
  usize at = 0;
  while (at < bytes.size()) {
    const ssize_t wrote = write(f, bytes.data() + at, bytes.size() - at);
    if (wrote < 0 && errno == EINTR) continue;
    if (wrote <= 0) return fail(wrote == 0 ? Error{Errc::Io, EIO, 0} : last_error());
    at += static_cast<usize>(wrote);
  }
  if (fsync(f) != 0) return fail(last_error());
  const int closed = ::close(f);
  f = -1;
  if (closed != 0) return fail(last_error());
  if (rename(tmp.c_str(), path.c_str()) != 0) return fail(last_error());
  // The rename is only durable once the folder that holds the name is flushed.
  Path dir = path.parent_path();
  if (dir.empty()) dir = ".";
  const int d = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (d < 0) return std::unexpected(last_error());
  const bool synced = fsync(d) == 0 || errno == EINVAL;  // EINVAL: a file system without folder flushes
  const Error e = last_error();
  ::close(d);
  if (!synced) return std::unexpected(e);
  return {};
}

}  // namespace larp
