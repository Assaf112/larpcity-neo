#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include "check.h"
#include "larp/hle/modules/xasync.h"
using namespace larp;
using namespace larp::hle;
namespace {
struct QueueCleanup {
  xasync::Queue*& queue;
  ~QueueCleanup() {
    if (queue != nullptr) xasync::XTaskQueueCloseHandle(queue);
  }
};

void canceled_worker(bool succeeds) {
  xasync::Queue* queue = nullptr;
  QueueCleanup cleanup{queue};
  REQUIRE(xasync::XTaskQueueCreate(3, 3, &queue) == xgameruntime::kOk);
  xasync::AsyncBlock block{};
  block.queue = queue;
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::promise<void> exited;
  struct Exit {
    std::promise<void>* done;
    ~Exit() { done->set_value(); }
  };
  auto marker = std::make_shared<Exit>();
  marker->done = &exited;
  auto done = exited.get_future();
  const char identity = 0;
  REQUIRE(xasync::pending_with(&block, &identity, [gate, marker, succeeds]() -> xasync::AsyncData {
    gate.wait();
    if (succeeds) return std::vector<u8>{1, 2, 3};
    return std::unexpected(xasync::kInvalidArg);
  }) == xgameruntime::kOk);
  marker.reset();
  xasync::XAsyncCancel(&block);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kAbort);
  auto provider = +[](u32, const xasync::ProviderData*) { return xgameruntime::kOk; };
  CHECK(xasync::XAsyncBegin(&block, nullptr, &identity, nullptr, provider) == xgameruntime::kOk);
  release.set_value();
  REQUIRE(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kPending);
  xasync::XAsyncCancel(&block);
}

}  // namespace

struct RunState {
  int old_runs = 0;
  int new_runs = 0;
};

namespace {

xgameruntime::Hresult old_work(xasync::AsyncBlock* block) {
  ++static_cast<RunState*>(block->context)->old_runs;
  return xgameruntime::kOk;
}

xgameruntime::Hresult new_work(xasync::AsyncBlock* block) {
  ++static_cast<RunState*>(block->context)->new_runs;
  return xgameruntime::kOk;
}

}  // namespace

TEST(xasync_canceled_run_task_is_ignored_after_block_reuse) {
  xasync::Queue* queue = nullptr;
  QueueCleanup cleanup{queue};
  REQUIRE(xasync::XTaskQueueCreate(0, 0, &queue) == xgameruntime::kOk);
  RunState running;
  xasync::AsyncBlock block{};
  block.queue = queue;
  block.context = &running;
  REQUIRE(xasync::XAsyncRun(&block, &old_work) == xgameruntime::kOk);
  xasync::XAsyncCancel(&block);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kAbort);
  REQUIRE(xasync::XAsyncRun(&block, &new_work) == xgameruntime::kOk);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kPending);

  // The cancelled call's queue entry runs first and is ignored.
  const bool canceled_dispatched = xasync::XTaskQueueDispatch(queue, 0, 0);
  CHECK(canceled_dispatched);
  CHECK(running.old_runs == 0);
  CHECK(running.new_runs == 0);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kPending);

  const bool replacement_dispatched = xasync::XTaskQueueDispatch(queue, 0, 0);
  CHECK(replacement_dispatched);
  CHECK(running.new_runs == 1);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xgameruntime::kOk);
  const bool queue_empty = !xasync::XTaskQueueDispatch(queue, 0, 0);
  CHECK(queue_empty);
}

struct CancelState {
  std::mutex lock;
  std::condition_variable cv;
  bool entered = false;
  bool complete_returned = false;
  bool cleaned = false;
  bool cleaned_during_cancel = false;
};

struct CancelContext {
  CancelState* state;
};

namespace {

xgameruntime::Hresult cancel_provider(u32 op, const xasync::ProviderData* data) {
  CancelContext* context = static_cast<CancelContext*>(data->context);
  CancelState* state = context->state;
  if (op == xasync::kOpCleanup) {
    {
      const std::lock_guard guard(state->lock);
      state->cleaned = true;
    }
    delete context;
  } else if (op == xasync::kOpCancel) {
    std::unique_lock guard(state->lock);
    state->entered = true;
    state->cv.notify_all();
    state->cv.wait(guard, [&] { return state->complete_returned; });
    state->cleaned_during_cancel = state->cleaned;
  }
  return xgameruntime::kOk;
}

}  // namespace

TEST(xasync_cleanup_waits_for_a_cancel_callback_in_flight) {
  xasync::Queue* queue = nullptr;
  QueueCleanup cleanup{queue};
  REQUIRE(xasync::XTaskQueueCreate(0, 0, &queue) == xgameruntime::kOk);
  CancelState state;
  xasync::AsyncBlock block{};
  block.queue = queue;
  const char identity = 0;
  auto context = std::make_unique<CancelContext>(CancelContext{&state});
  const auto begin_result = xasync::XAsyncBegin(&block, context.get(), &identity, nullptr, &cancel_provider);
  REQUIRE(begin_result == xgameruntime::kOk);
  context.release();
  std::thread canceler([&] { xasync::XAsyncCancel(&block); });
  bool entered = false;
  {
    std::unique_lock guard(state.lock);
    entered = state.cv.wait_for(guard, std::chrono::seconds(5), [&] { return state.entered; });
  }
  xasync::XAsyncComplete(&block, xgameruntime::kOk, 0);
  {
    const std::lock_guard guard(state.lock);
    state.complete_returned = true;
  }
  state.cv.notify_all();
  canceler.join();
  REQUIRE(entered);
  CHECK(!state.cleaned_during_cancel);
  CHECK(state.cleaned);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xgameruntime::kOk);
}

struct HeldBeginState {
  std::mutex lock;
  std::condition_variable cv;
  bool entered = false;
  bool released = false;
  bool cleaned = false;
  bool cleaned_at_begin = false;
};

namespace {

xgameruntime::Hresult held_begin_provider(u32 op, const xasync::ProviderData* data) {
  HeldBeginState* state = static_cast<HeldBeginState*>(data->context);
  if (op == xasync::kOpBegin) {
    const std::lock_guard guard(state->lock);
    state->cleaned_at_begin = state->cleaned;
  } else if (op == xasync::kOpCleanup) {
    const std::lock_guard guard(state->lock);
    state->cleaned = true;
  }
  return xgameruntime::kOk;
}

}  // namespace

TEST(xasync_cancel_after_publication_waits_for_begin_to_return) {
  xasync::Queue* queue = nullptr;
  QueueCleanup cleanup{queue};
  REQUIRE(xasync::XTaskQueueCreate(0, 0, &queue) == xgameruntime::kOk);
  HeldBeginState state;
  xasync::AsyncBlock block{};
  block.queue = queue;
  const char identity = 0;
  xasync::set_begin_published_hook_for_tests([&state](xasync::AsyncBlock*) {
    std::unique_lock guard(state.lock);
    state.entered = true;
    state.cv.notify_all();
    state.cv.wait(guard, [&] { return state.released; });
  });
  std::thread beginner([&] {
    const auto begin_result = xasync::XAsyncBegin(&block, &state, &identity, nullptr, &held_begin_provider);
    CHECK(begin_result == xgameruntime::kOk);
  });
  bool entered = false;
  {
    std::unique_lock guard(state.lock);
    entered = state.cv.wait_for(guard, std::chrono::seconds(5), [&] { return state.entered; });
  }
  CHECK(entered);
  if (entered) {
    xasync::XAsyncCancel(&block);
    {
      const std::lock_guard guard(state.lock);
      CHECK(!state.cleaned);
    }
    CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kPending);
  }
  {
    const std::lock_guard guard(state.lock);
    state.released = true;
  }
  state.cv.notify_all();
  beginner.join();
  xasync::set_begin_published_hook_for_tests(nullptr);
  CHECK(!state.cleaned_at_begin);
  CHECK(state.cleaned);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kAbort);
}

TEST(xasync_canceled_failing_worker_cannot_complete_reused_block) { canceled_worker(false); }
TEST(xasync_canceled_successful_worker_keeps_state_alive) { canceled_worker(true); }

TEST(xasync_pending_worker_returns_result) {
  xasync::Queue* queue = nullptr;
  QueueCleanup cleanup{queue};
  REQUIRE(xasync::XTaskQueueCreate(3, 3, &queue) == xgameruntime::kOk);
  xasync::AsyncBlock block{};
  block.queue = queue;
  const char identity = 0;
  CHECK(xasync::pending_with(&block, &identity, []() -> xasync::AsyncData {
    return std::vector<u8>{4, 5, 6};
  }) == xgameruntime::kOk);
  CHECK(xasync::XAsyncGetStatus(&block, true) == xgameruntime::kOk);
  std::vector<u8> result(3);
  usize used = 0;
  CHECK(xasync::XAsyncGetResult(&block, &identity, result.size(), result.data(), &used) == xgameruntime::kOk);
  CHECK(result == std::vector<u8>({4, 5, 6}));
  CHECK(used == 3);
}
TEST(xasync_cancel_does_not_cancel_call_started_by_completion) {
  xasync::Queue* queue = nullptr;
  QueueCleanup cleanup{queue};
  REQUIRE(xasync::XTaskQueueCreate(3, 3, &queue) == xgameruntime::kOk);
  xasync::AsyncBlock block{};
  block.queue = queue;
  block.callback = +[](xasync::AsyncBlock* b) {
    b->callback = nullptr;
    auto replacement = +[](u32, const xasync::ProviderData*) { return xgameruntime::kOk; };
    CHECK(xasync::XAsyncBegin(b, nullptr, nullptr, nullptr, replacement) == xgameruntime::kOk);
  };
  auto provider = +[](u32 op, const xasync::ProviderData* data) {
    if (op == xasync::kOpCancel) xasync::XAsyncComplete(data->block, xgameruntime::kOk, 0);
    return xgameruntime::kOk;
  };
  CHECK(xasync::XAsyncBegin(&block, nullptr, nullptr, nullptr, provider) == xgameruntime::kOk);
  xasync::XAsyncCancel(&block);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kPending);
  xasync::XAsyncCancel(&block);
}
