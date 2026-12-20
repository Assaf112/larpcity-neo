// callhook and after on both platforms: the byte builders, a `call rel32` redirected to a thunk, an entry hook,
// call_after, and after_stub, run against code written into a vm page. The routines are LARP_TITLE_ABI (the
// thunks call them as Win64 code).
#include "larp/loader/callhook.h"

#include <atomic>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <vector>

#include "check.h"
#include "larp/core/base.h"
#include "larp/core/platform.h"
#include "larp/loader/after.h"

using namespace larp;

namespace {

using Fn1 = u64 LARP_TITLE_ABI (*)(u64);
using Fn2 = u64 LARP_TITLE_ABI (*)(u64, u64);

// A writable, executable page of code, never released (the thunks point into it).
u8* exec_page() {
  const Result<void*> p = vm::reserve(vm::granularity());
  if (!p) return nullptr;
  if (!vm::commit(*p, vm::page_size(), vm::Prot::RWX)) {
    vm::release(*p);
    return nullptr;
  }
  return static_cast<u8*>(*p);
}

void put(u8* at, std::initializer_list<u8> bytes) { std::memcpy(at, bytes.begin(), bytes.size()); }

void put64(u8* at, u64 v) { std::memcpy(at, &v, 8); }

// `sub rsp, 28h; call <page + callee_at>; add rsp, 28h; ret` at `at`.
void put_caller(u8* page, usize at, usize callee_at) {
  put(page + at, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0, 0, 0, 0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  const i32 rel = static_cast<i32>(static_cast<i64>(callee_at) - static_cast<i64>(at + 9));
  std::memcpy(page + at + 5, &rel, 4);
}

// A caller that keeps rsi and rdi (0x11 and 0x22) across the call and returns rsi + rdi + the callee's rax:
// push rsi; push rdi; sub rsp, 28h; mov esi, 11h; mov edi, 22h; call callee; add rsp, 28h;
// lea rax, [rax+rsi]; add rax, rdi; pop rdi; pop rsi; ret. The call is at +16.
void put_keeper(u8* page, usize at, usize callee_at) {
  put(page + at,
      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0xBE, 0x11, 0,    0,    0,    0xBF, 0x22, 0,    0,    0,    0xE8, 0,
       0,    0,    0,    0x48, 0x83, 0xC4, 0x28, 0x48, 0x8D, 0x04, 0x30, 0x48, 0x01, 0xF8, 0x5F, 0x5E, 0xC3});
  const i32 rel = static_cast<i32>(static_cast<i64>(callee_at) - static_cast<i64>(at + 21));
  std::memcpy(page + at + 17, &rel, 4);
}

// ---- call_after ----

int g_step = 0;
int g_callee_step = 0;
int g_after_step = 0;
uptr g_after_first = 0;
uptr g_after_cookie = 0;

u64 LARP_TITLE_ABI after_callee(u64 x, u64 y) {
  g_callee_step = ++g_step;
  return x * 2 + y;
}

void LARP_TITLE_ABI after_hook(uptr first, uptr cookie) {
  g_after_step = ++g_step;
  g_after_first = first;
  g_after_cookie = cookie;
}

// ---- callhook ----

int g_before_calls = 0;
u64 g_before_rcx = 0;
u64 g_before_rdx = 0;

// With GCC it uses rsi and rdi (the clobbers make the compiler save them: the title's registers must survive).
void LARP_TITLE_ABI before_routine(callhook::Regs* regs) {
  ++g_before_calls;
  g_before_rcx = regs->rcx;
  g_before_rdx = regs->rdx;
#if defined(__GNUC__)
  asm volatile("" ::: "rsi", "rdi", "memory");
#endif
}

u64 g_real_return = 0;
u64 g_after_rax = 0;

// Takes the return of the function being called for the stub made from `stub_routine`.
uptr g_stub = 0;
void LARP_TITLE_ABI take_return(callhook::Regs* regs) {
  g_real_return = regs->ret;
  regs->ret = g_stub;
}

// Distinct effects keep these targets distinct under /OPT:ICF and identical code folding: the stub-cache test
// asks for two different routines.
void LARP_TITLE_ABI after_routine_a(u64 value, u64* result) {
  g_after_rax = value;
  *result = g_real_return;
}
void LARP_TITLE_ABI after_routine_b(u64 value, u64* result) { *result = value + 1; }

}  // namespace

TEST(call_after_runs_after_the_callee_returns) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_caller(page, 0, 0x20);
  // The callee: `mov rax, after_callee; jmp rax`.
  put(page + 0x20, {0x48, 0xB8});
  put64(page + 0x22, reinterpret_cast<u64>(&after_callee));
  put(page + 0x2A, {0xFF, 0xE0});
  const Fn2 caller = reinterpret_cast<Fn2>(page);

  g_step = 0;
  CHECK(caller(20, 2) == 42);
  CHECK(g_callee_step == 1);
  CHECK(g_after_step == 0);

  u8 old[5];
  std::memcpy(old, page + 4, 5);
  const auto hooked =
      after::call_after(reinterpret_cast<uptr>(page + 4), std::span<const u8, 5>(old), &after_hook, 0x1234);
  REQUIRE(hooked.has_value());

  g_step = 0;
  g_callee_step = g_after_step = 0;
  g_after_first = g_after_cookie = 0;
  // The callee gets its arguments, runs first; then ours, with the call's rcx and the cookie; the caller gets the
  // callee's rax.
  CHECK(caller(20, 2) == 42);
  CHECK(g_callee_step == 1);
  CHECK(g_after_step == 2);
  CHECK(g_after_first == 20);
  CHECK(g_after_cookie == 0x1234);

  // And again: the site stays good.
  g_step = 0;
  CHECK(caller(7, 1) == 15);
  CHECK(g_callee_step == 1);
  CHECK(g_after_step == 2);
  CHECK(g_after_first == 7);
}

TEST(call_after_refuses_other_bytes_and_keeps_the_site) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_caller(page, 0, 0x20);
  put(page + 0x20, {0x48, 0x8D, 0x41, 0x01, 0xC3});  // lea rax, [rcx+1]; ret
  u8 wrong[5];
  std::memcpy(wrong, page + 4, 5);
  wrong[1] ^= 1;
  u8 was[14];
  std::memcpy(was, page, sizeof was);
  CHECK(!after::call_after(reinterpret_cast<uptr>(page + 4), std::span<const u8, 5>(wrong), &after_hook, 1));
  CHECK(std::memcmp(was, page, sizeof was) == 0);
}

namespace {

using FnDouble = double LARP_TITLE_ABI (*)(double, double);
double LARP_TITLE_ABI mixed(double a, double b) { return a * 100 + b; }
void LARP_TITLE_ABI clobbers_xmm(uptr, uptr) {
  volatile double x = 1.5;  // the hook's own floating point
  x = x * 3;
}

// Every call of ours that returned: how many, and the sum of their first arguments.
std::atomic<u64> g_returned{0};
std::atomic<u64> g_first_sum{0};
void LARP_TITLE_ABI count_return(uptr first, uptr) {
  g_returned.fetch_add(1);
  g_first_sum.fetch_add(first);
}

// A title function that calls another hooked one: the returns nest.
Fn1 g_inner = nullptr;
std::vector<uptr> g_order;
u64 LARP_TITLE_ABI outer_callee(u64 x) { return g_inner(x + 1) + 100; }
void LARP_TITLE_ABI note_order(uptr, uptr cookie) { g_order.push_back(cookie); }

// `mov rax, target; jmp rax` at `at`.
template <class F>
void put_jump(u8* at, F* target) {
  put(at, {0x48, 0xB8});
  put64(at + 2, reinterpret_cast<u64>(target));
  put(at + 10, {0xFF, 0xE0});
}

detour::Res<> after_call_at(u8* site, void LARP_TITLE_ABI (*after)(uptr, uptr), uptr cookie) {
  u8 old[5];
  std::memcpy(old, site, 5);
  return after::call_after(reinterpret_cast<uptr>(site), std::span<const u8, 5>(old), after, cookie);
}

}  // namespace

TEST(call_after_keeps_floating_point_arguments_and_result) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_caller(page, 0, 0x20);
  put_jump(page + 0x20, &mixed);
  const auto hooked = after_call_at(page + 4, &clobbers_xmm, 0);
  REQUIRE(hooked.has_value());
  CHECK(reinterpret_cast<FnDouble>(page)(2.5, 0.25) == 250.25);
}

TEST(call_after_returns_nest) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_caller(page, 0, 0x20);
  put_jump(page + 0x20, &outer_callee);
  put_caller(page, 0x40, 0x60);
  put(page + 0x60, {0x48, 0x8D, 0x41, 0x05, 0xC3});  // lea rax, [rcx+5]; ret
  const auto outer = after_call_at(page + 4, &note_order, 1);
  const auto inner = after_call_at(page + 0x44, &note_order, 2);
  REQUIRE(outer.has_value() && inner.has_value());
  g_inner = reinterpret_cast<Fn1>(page + 0x40);
  g_order.clear();
  CHECK(reinterpret_cast<Fn1>(page)(10) == 10 + 1 + 5 + 100);
  CHECK(g_order == (std::vector<uptr>{2, 1}));  // the inner one returned first
}

// More sites than one page of stubs holds, then all of them called by several threads at once.
TEST(call_after_many_sites_on_many_threads) {
  constexpr usize kSites = 200, kSlot = 16, kThreads = 4, kRounds = 50;
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  REQUIRE(vm::page_size() >= (kSites + 1) * kSlot);
  put(page + kSites * kSlot, {0x48, 0x8D, 0x41, 0x01, 0xC3});  // lea rax, [rcx+1]; ret
  usize hooked = 0;
  for (usize i = 0; i < kSites; ++i) {
    put_caller(page, i * kSlot, kSites * kSlot);
    hooked += after_call_at(page + i * kSlot + 4, &count_return, i).has_value();
  }
  REQUIRE(hooked == kSites);
  g_returned = g_first_sum = 0;
  std::atomic<u64> wrong{0};
  std::vector<std::thread> threads;
  for (usize t = 0; t < kThreads; ++t)
    threads.emplace_back([&] {
      for (usize round = 0; round < kRounds; ++round)
        for (usize i = 0; i < kSites; ++i)
          if (reinterpret_cast<Fn1>(page + i * kSlot)(i) != i + 1) wrong.fetch_add(1);
    });
  for (std::thread& t : threads) t.join();
  CHECK(wrong == 0);
  CHECK(g_returned == kSites * kThreads * kRounds);
  CHECK(g_first_sum == kThreads * kRounds * (kSites * (kSites - 1) / 2));
}

// Not a call at all, though the bytes given are the ones there.
TEST(call_after_refuses_what_is_no_call) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put(page, {0x48, 0x8D, 0x41, 0x01, 0xC3});  // lea rax, [rcx+1]; ret
  u8 was[5];
  std::memcpy(was, page, sizeof was);
  const auto hooked = after_call_at(page, &count_return, 0);
  CHECK(!hooked.has_value());
  CHECK(std::memcmp(was, page, sizeof was) == 0);
  CHECK(reinterpret_cast<Fn1>(page)(1) == 2);
}

// A hook leaves the code's page as protected as it was.
TEST(callhook_puts_the_protection_back) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_caller(page, 0, 0x20);
  put(page + 0x20, {0x48, 0x8D, 0x41, 0x01, 0xC3});
  const auto sealed = vm::protect(page, vm::page_size(), vm::Prot::RX);
  REQUIRE(sealed.has_value());
  const auto redirected =
      callhook::redirect_call(reinterpret_cast<uptr>(page + 4), reinterpret_cast<uptr>(page + 0x20), &before_routine);
  CHECK(redirected.has_value());
  CHECK(reinterpret_cast<Fn1>(page)(41) == 42);
  vm::Prot old = vm::Prot::None;
  const auto again = vm::protect(page, vm::page_size(), vm::Prot::RX, &old);
  CHECK(again.has_value() && old == vm::Prot::RX);
}

TEST(callhook_is_call_to) {
  const u8 call[5] = {0xE8, 0x10, 0x00, 0x00, 0x00};
  CHECK(callhook::is_call_to(call, 0x1000, 0x1015));
  CHECK(!callhook::is_call_to(call, 0x1000, 0x1016));
  const u8 back[5] = {0xE8, 0xFB, 0xFF, 0xFF, 0xFF};  // call to itself
  CHECK(callhook::is_call_to(back, 0x2000, 0x2000));
  const u8 jump[5] = {0xE9, 0x10, 0x00, 0x00, 0x00};
  CHECK(!callhook::is_call_to(jump, 0x1000, 0x1015));
  CHECK(!callhook::is_call_to(std::span<const u8>(call, 4), 0x1000, 0x1015));
}

TEST(callhook_thunk_bytes) {
  const u8 replaced[3] = {0x90, 0x90, 0x90};
  const std::vector<u8> thunk = callhook::detail::before_thunk(0x1122334455667788ull, replaced, 0x0102030405060708ull);
  // 12 pushes, sub, 6 saves, lea, mov rax, call, 6 loads, add, 12 pops, the replaced bytes, jmp [rip], the address.
  REQUIRE(thunk.size() == 12 + 7 + 36 + 8 + 10 + 2 + 36 + 7 + 12 + 3 + 6 + 8);
  CHECK(thunk[0] == 0x9C);
  CHECK(thunk[12] == 0x48 && thunk[13] == 0x81 && thunk[14] == 0xEC && thunk[15] == 0x88);
  // movdqu [rsp+0x20], xmm0 ... movdqu [rsp+0x70], xmm5
  const u8 save0[6] = {0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20};
  const u8 save5[6] = {0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x70};
  CHECK(std::memcmp(thunk.data() + 19, save0, 6) == 0);
  CHECK(std::memcmp(thunk.data() + 19 + 30, save5, 6) == 0);
  u64 before = 0;
  std::memcpy(&before, thunk.data() + 19 + 36 + 8 + 2, 8);
  CHECK(before == 0x1122334455667788ull);
  const usize tail = thunk.size() - (3 + 6 + 8);
  CHECK(thunk[tail - 1] == 0x9D);
  CHECK(std::memcmp(thunk.data() + tail, replaced, 3) == 0);
  CHECK(thunk[tail + 3] == 0xFF && thunk[tail + 4] == 0x25);
  u64 resume = 0;
  std::memcpy(&resume, thunk.data() + tail + 9, 8);
  CHECK(resume == 0x0102030405060708ull);

  const std::vector<u8> stub = callhook::detail::after_code(0xAABBCCDDEEFF0011ull);
  REQUIRE(stub.size() == 9 + 6 + 8 + 10 + 2 + 6 + 6);
  CHECK(stub[0] == 0x48 && stub[4] == 0x50);
  u64 after = 0;
  std::memcpy(&after, stub.data() + 9 + 6 + 8 + 2, 8);
  CHECK(after == 0xAABBCCDDEEFF0011ull);
  CHECK(stub.back() == 0xC3);
}

TEST(callhook_redirects_a_call_and_hooks_an_entry) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_caller(page, 0, 0x20);
  put(page + 0x20, {0x48, 0x8D, 0x41, 0x01, 0xC3});        // lea rax, [rcx+1]; ret
  put(page + 0x40, {0x48, 0x8D, 0x41, 0x02, 0x90, 0xC3});  // lea rax, [rcx+2]; nop; ret
  const uptr site = reinterpret_cast<uptr>(page + 4);
  const uptr callee = reinterpret_cast<uptr>(page + 0x20);
  const Fn1 caller = reinterpret_cast<Fn1>(page);
  CHECK(caller(41) == 42);

  // Not a call to that target: refused, nothing changed.
  u8 was[5];
  std::memcpy(was, page + 4, 5);
  CHECK(!callhook::redirect_call(site, callee + 1, &before_routine));
  CHECK(std::memcmp(was, page + 4, 5) == 0);

  g_before_calls = 0;
  g_before_rcx = 0;
  const auto redirected = callhook::redirect_call(site, callee, &before_routine);
  REQUIRE(redirected.has_value());
  CHECK(page[4] == 0xE8);
  CHECK(caller(41) == 42);
  CHECK(g_before_calls == 1);
  CHECK(g_before_rcx == 41);
  // The site no longer calls the callee itself.
  CHECK(!callhook::redirect_call(site, callee, &before_routine));

  // Entry hook.
  const uptr entry = reinterpret_cast<uptr>(page + 0x40);
  const Fn1 hooked = reinterpret_cast<Fn1>(page + 0x40);
  const u8 prologue[5] = {0x48, 0x8D, 0x41, 0x02, 0x90};
  const u8 other[5] = {0x48, 0x8D, 0x41, 0x03, 0x90};
  CHECK(!callhook::hook_entry(entry, std::span<const u8>(prologue, 4), &before_routine));
  CHECK(!callhook::hook_entry(entry, other, &before_routine));
  CHECK(page[0x40] == 0x48);
  const auto entered = callhook::hook_entry(entry, prologue, &before_routine);
  REQUIRE(entered.has_value());
  CHECK(page[0x40] == 0xE9);
  g_before_calls = 0;
  CHECK(hooked(10) == 12);
  CHECK(g_before_calls == 1);
  CHECK(g_before_rcx == 10);
}

// A prologue longer than the jump: all of it runs from the thunk, and its rest at the entry is nops.
TEST(callhook_hooks_an_entry_with_a_longer_prologue) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  const u8 prologue[8] = {0x48, 0x8D, 0x41, 0x02, 0x48, 0x8D, 0x40, 0x03};  // lea rax, [rcx+2]; lea rax, [rax+3]
  std::memcpy(page, prologue, sizeof prologue);
  put(page + 8, {0xC3});
  const auto entered = callhook::hook_entry(reinterpret_cast<uptr>(page), prologue, &before_routine);
  REQUIRE(entered.has_value());
  CHECK(page[0] == 0xE9 && page[5] == 0x90 && page[6] == 0x90 && page[7] == 0x90 && page[8] == 0xC3);
  g_before_calls = 0;
  CHECK(reinterpret_cast<Fn1>(page)(10) == 15);
  CHECK(g_before_calls == 1);
}

TEST(callhook_before_routine_sees_the_registers_and_the_title_keeps_rsi_and_rdi) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_keeper(page, 0, 0x60);
  put(page + 0x60, {0x48, 0x8D, 0x41, 0x01, 0xC3});  // lea rax, [rcx+1]; ret
  const uptr site = reinterpret_cast<uptr>(page + 16);
  const Fn2 caller = reinterpret_cast<Fn2>(page);
  CHECK(caller(100, 7) == 100 + 1 + 0x11 + 0x22);

  g_before_calls = 0;
  g_before_rcx = g_before_rdx = 0;
  const auto redirected = callhook::redirect_call(site, reinterpret_cast<uptr>(page + 0x60), &before_routine);
  REQUIRE(redirected.has_value());
  // rcx and rdx as the call had them; rsi and rdi (and the callee's result) as without the hook.
  CHECK(caller(100, 7) == 100 + 1 + 0x11 + 0x22);
  CHECK(g_before_calls == 1);
  CHECK(g_before_rcx == 100);
  CHECK(g_before_rdx == 7);
}

TEST(callhook_a_taken_return_reaches_the_after_routine) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put_caller(page, 0, 0x20);
  put(page + 0x20, {0x48, 0x8D, 0x41, 0x05, 0xC3});  // lea rax, [rcx+5]; ret
  const Result<uptr> stub = callhook::after_stub(&after_routine_a);
  REQUIRE(stub.has_value());
  g_stub = *stub;
  const auto redirected =
      callhook::redirect_call(reinterpret_cast<uptr>(page + 4), reinterpret_cast<uptr>(page + 0x20), &take_return);
  REQUIRE(redirected.has_value());
  g_real_return = g_after_rax = 0;
  const Fn1 caller = reinterpret_cast<Fn1>(page);
  // The function returns to the stub, which calls the routine with rax and puts the real return address back.
  CHECK(caller(30) == 35);
  CHECK(g_after_rax == 35);
  CHECK(g_real_return == reinterpret_cast<u64>(page + 9));
}

TEST(callhook_patch_bytes_checks_first) {
  u8* const page = exec_page();
  REQUIRE(page != nullptr);
  put(page, {0x31, 0xC0, 0xC3});  // xor eax, eax; ret
  const u8 expected[2] = {0x31, 0xC0};
  const u8 wrong[2] = {0x33, 0xC0};
  const u8 fresh[2] = {0x90, 0x90};
  CHECK(!callhook::patch_bytes(reinterpret_cast<uptr>(page), wrong, fresh));
  CHECK(page[0] == 0x31 && page[1] == 0xC0);
  CHECK(callhook::patch_bytes(reinterpret_cast<uptr>(page), expected, fresh).has_value());
  CHECK(page[0] == 0x90 && page[1] == 0x90 && page[2] == 0xC3);
}

TEST(callhook_after_stub_is_made_once) {
  const auto a = callhook::after_stub(&after_routine_a);
  const auto again = callhook::after_stub(&after_routine_a);
  const auto b = callhook::after_stub(&after_routine_b);
  REQUIRE(a.has_value() && again.has_value() && b.has_value());
  CHECK(*a == *again);
  CHECK(*a != *b);
  const std::vector<u8> code = callhook::detail::after_code(reinterpret_cast<uptr>(&after_routine_a));
  CHECK(std::memcmp(reinterpret_cast<const void*>(*a), code.data(), code.size()) == 0);
}
