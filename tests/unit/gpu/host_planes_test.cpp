// host.rs's plane pass and twin copies (gpu/host_planes.h) on stand-in calls. Each test saves the tables it replaces
// and puts them back.
#include "larp/gpu/host_planes.h"
#include "larp/gpu/aggregate_return.h"

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "larp/gpu/host_retire.h"
#include "larp/gpu/present_hooks.h"

namespace {

namespace ho = larp::gpu::host;
namespace rs = larp::gpu::resource;
using larp::u32;
using larp::u64;
using larp::u8;
using larp::usize;

std::vector<std::string> g_said;
int g_compiles = 0;
bool g_compile_fails = false;

// Saves the planes table and the pass; puts both back.
struct Saved {
  ho::PlanesCalls calls = ho::planes_calls();
  Saved() {
    ho::detail::reset_plane_pass();
    g_said.clear();
    g_compiles = 0;
    g_compile_fails = false;
  }
  ~Saved() {
    ho::detail::reset_plane_pass();
    ho::set_planes_calls(calls);
  }
};

ID3D12Resource* res(usize id) { return reinterpret_cast<ID3D12Resource*>(id); }
class Fake;
usize id(const void* p);

// A resource that is its number: GetDesc answers mips and slices; nothing else is asked.
class Fake final : public ID3D12Resource {
 public:
  Fake(usize id, u32 mips, u32 slices) : id_(id), mips_(mips), slices_(slices) {}
  usize id() const { return id_; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --refs_;
    if (left == 0) delete this;
    return left;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void** out) override {
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Map(UINT, const D3D12_RANGE*, void**) override { return E_NOTIMPL; }
  void STDMETHODCALLTYPE Unmap(UINT, const D3D12_RANGE*) override {}
  LARP_AGGREGATE_FORWARD(D3D12_RESOURCE_DESC)
  D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() LARP_AGGREGATE_OVERRIDE {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = 4;
    d.Height = 4;
    d.DepthOrArraySize = static_cast<UINT16>(slices_);
    d.MipLevels = static_cast<UINT16>(mips_);
    d.Format = DXGI_FORMAT_R8_TYPELESS;
    d.SampleDesc.Count = 1;
    return d;
  }
  D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override { return 0; }
  HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT, const D3D12_BOX*, const void*, UINT, UINT) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE ReadFromSubresource(void*, UINT, UINT, UINT, const D3D12_BOX*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS*) override { return E_NOTIMPL; }

 private:
  ~Fake() = default;
  usize id_;
  u32 mips_, slices_;
  ULONG refs_ = 1;
};

usize id(const void* p) {
  const usize v = reinterpret_cast<usize>(p);
  return v < 0x10000 ? v : static_cast<const Fake*>(static_cast<const ID3D12Resource*>(p))->id();
}

ho::PlanesCalls stand_ins() {
  ho::PlanesCalls c;
  c.host = [] { return true; };
  c.create_descriptor_heap = [](const D3D12_DESCRIPTOR_HEAP_DESC&) -> std::expected<ID3D12DescriptorHeap*, ho::WinError> {
    return reinterpret_cast<ID3D12DescriptorHeap*>(usize{7});
  };
  c.heap_cpu_start = [](ID3D12DescriptorHeap*) { return usize{0x1000}; };
  c.heap_gpu_start = [](ID3D12DescriptorHeap*) { return u64{0x2000}; };
  c.increment_size = [](D3D12_DESCRIPTOR_HEAP_TYPE) { return u32{32}; };
  c.d3d_compile = [](std::string_view, const char*, const char*) {
    ++g_compiles;
    ho::Compiled out;
    if (g_compile_fails) {
      out.error = ho::error_from_hresult(static_cast<larp::i32>(0x80004005));
      out.errors = std::string("bad \xff");
    } else {
      out.code = std::vector<u8>{1, 2, 3};
    }
    return out;
  };
  c.root_signature = [](std::span<const D3D12_ROOT_PARAMETER>) -> std::expected<ID3D12RootSignature*, ho::WinError> {
    return reinterpret_cast<ID3D12RootSignature*>(usize{8});
  };
  c.create_pipeline = [](const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) -> std::expected<ID3D12PipelineState*, ho::WinError> {
    g_said.push_back(std::format("pipeline {}", static_cast<int>(d.DSVFormat)));
    return reinterpret_cast<ID3D12PipelineState*>(usize{9});
  };
  c.release = [](IUnknown*) {};
  c.desc = [](ID3D12Resource* r) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = 16;
    d.Height = 8;
    d.DepthOrArraySize = 1;
    d.MipLevels = 2;
    d.Format = static_cast<DXGI_FORMAT>(id(r) == 1 ? 44 : 53);
    return d;
  };
  c.dsv = [](ID3D12Resource*, const D3D12_DEPTH_STENCIL_VIEW_DESC&) { return usize{0x3000}; };
  c.create_srv = [](ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC& d, usize cpu) {
    g_said.push_back(std::format("srv {} {:#x}", static_cast<int>(d.Format), cpu));
  };
  c.shows_wrote = [](usize, ID3D12Resource*, const char*) {};
  c.set_descriptor_heap = [](ID3D12GraphicsCommandList*, ID3D12DescriptorHeap*) { g_said.push_back("heap"); };
  c.set_root_signature = [](ID3D12GraphicsCommandList*, ID3D12RootSignature*) {};
  c.set_pipeline = [](ID3D12GraphicsCommandList*, ID3D12PipelineState*) {};
  c.set_topology = [](ID3D12GraphicsCommandList*, D3D_PRIMITIVE_TOPOLOGY) {};
  c.set_root_table = [](ID3D12GraphicsCommandList*, u32, u64) {};
  c.set_depth_target = [](ID3D12GraphicsCommandList*, usize) {};
  c.set_viewport = [](ID3D12GraphicsCommandList*, const D3D12_VIEWPORT& v) {
    g_said.push_back(std::format("viewport {} {}", v.Width, v.Height));
  };
  c.set_scissor = [](ID3D12GraphicsCommandList*, const D3D12_RECT&) {};
  c.draw = [](ID3D12GraphicsCommandList*, u32, u32, u32, u32) { g_said.push_back("draw"); };
  c.copy_resource = [](ID3D12GraphicsCommandList*, ID3D12Resource* to, ID3D12Resource* from) {
    g_said.push_back(std::format("copy {} {}", id(to), id(from)));
  };
  c.copy_region = [](ID3D12GraphicsCommandList*, const D3D12_TEXTURE_COPY_LOCATION& to,
                     const D3D12_TEXTURE_COPY_LOCATION& from) {
    const auto at = [](const D3D12_TEXTURE_COPY_LOCATION& l) {
      return l.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ? std::format("{}[{}]", id(l.pResource), l.SubresourceIndex)
                                                                  : std::format("{}@{}", id(l.pResource), l.PlacedFootprint.Offset);
    };
    g_said.push_back(std::format("region {} {}", at(to), at(from)));
  };
  c.barrier = [](ID3D12GraphicsCommandList*, const ho::Transition& t) {
    g_said.push_back(std::format("barrier {} {:#x} {:#x}", id(t.resource), t.before, t.after));
  };
  c.log = [](larp::Level, std::string_view text) { g_said.push_back(std::string("log ") + std::string(text)); };
  return c;
}

}  // namespace

// One pipeline per kind of twin and depth format, made once; the ring of views steps by the increment.
TEST(gpu_host_planes_pass_pipeline_once) {
  const Saved saved;
  ho::set_planes_calls(stand_ins());
  const u64 drawn = rs::g_planes[0].load();
  ho::record_plane_pass(nullptr, res(1), res(2));
  ho::record_plane_pass(nullptr, res(1), res(2));
  CHECK(g_compiles == 2);  // the corners and the steps, once
  int pipelines = 0, draws = 0;
  for (const std::string& s : g_said) {
    if (s == "pipeline 45") ++pipelines;
    if (s == "draw") ++draws;
  }
  CHECK(pipelines == 1 && draws == 4);
  CHECK(rs::g_planes[0].load() == drawn + 4);
  // The second mip's view and size; the fourth slot of the ring.
  CHECK(std::find(g_said.begin(), g_said.end(), "viewport 8 4") != g_said.end());
  CHECK(std::find(g_said.begin(), g_said.end(), "srv 57 0x1060") != g_said.end());
}

TEST(gpu_host_planes_ring_waits_for_recording_and_submission) {
  ho::Retirement retirement;
  auto ring = std::make_shared<ho::PlaneRing>(ho::PlaneHeap{
      {reinterpret_cast<ID3D12DescriptorHeap*>(usize{11}), [](ID3D12DescriptorHeap*) {}}, 0x4000, 0x8000, 32});
  auto recording = std::make_unique<ho::PlaneLease>();
  ho::PlaneLease other;
  const bool zero = recording->take(ring, 0);
  const bool oversized = recording->take(ring, ho::kPlaneViews + 1);
  CHECK(!zero && !oversized);
  const auto reserved = recording->take(ring, ho::kPlaneViews - 1);
  REQUIRE(reserved);
  const auto overflow = other.take(ring, 2);
  CHECK(!overflow);  // A failed pass must not claim the last slot.
  const auto last_slot = other.take(ring, 1);
  REQUIRE(last_slot);
  CHECK(other.slot(0) == ho::kPlaneViews - 1);

  const u64 first = retirement.enter_submit_guard().advance_started();
  retirement.finished.store(first);
  retirement.bury(first);
  ho::PlaneLease probe;
  const auto while_recording = probe.take(ring, 1);
  CHECK(!while_recording);  // The same recording can still be submitted again.
  auto again = retirement.enter_submit_guard();
  retirement.retire(ho::Retired(std::move(recording)));
  const u64 last = std::move(again).advance_started();
  retirement.bury(first);
  const auto while_pending = probe.take(ring, 1);
  CHECK(!while_pending);
  retirement.finished.store(last);
  retirement.bury(last);
  const auto after_retirement = probe.take(ring, ho::kPlaneViews - 1);
  REQUIRE(after_retirement);
  CHECK(probe.slot(0) == 0 && probe.slot(ho::kPlaneViews - 2) == ho::kPlaneViews - 2);
}

TEST(gpu_host_planes_main_ring_and_overflow) {
  ho::Retirement queue;
  const Saved saved;
  const auto saved_lists = ho::host_list_calls();
  ho::HostListCalls lists;
  lists.record_list_plane_pass = ho::record_list_plane_pass;
  lists.record_textures = [](ID3D12GraphicsCommandList*, std::span<const larp::gpu::barriers::Texture>) {};
  lists.fail = [](std::string) { g_said.push_back("refused"); };
  ho::set_host_list_calls(lists);
  auto c = stand_ins();
  c.retirements = &queue;
  c.desc = [](ID3D12Resource* resource) { return resource->GetDesc(); };
  c.create_descriptor_heap = [](const D3D12_DESCRIPTOR_HEAP_DESC& desc)
      -> std::expected<ID3D12DescriptorHeap*, ho::WinError> {
    g_said.push_back(std::format("create {}", desc.NumDescriptors));
    if (desc.NumDescriptors == 301) return std::unexpected(ho::error_empty());
    return reinterpret_cast<ID3D12DescriptorHeap*>(usize{desc.NumDescriptors});
  };
  c.release = [](IUnknown* object) { g_said.push_back(std::format("release {}", id(object))); };
  c.set_root_table = [](ID3D12GraphicsCommandList*, u32, u64 gpu) {
    g_said.push_back(std::format("table {:#x}", gpu));
  };
  ho::set_planes_calls(c);
  const auto saw = [](const char* command) { return std::ranges::count(g_said, command); };
  auto ring = std::make_shared<ho::PlaneRing>(ho::PlaneHeap{
      {reinterpret_cast<ID3D12DescriptorHeap*>(usize{11}), [](ID3D12DescriptorHeap*) {}}, 0x4000, 0x8000, 32});
  larp::gpu::list::HostList list;
  const auto record = [&](u32 slices) {
    const auto depth = rs::detail::texture_for_tests(new Fake(1, 1, slices), 0, std::nullopt);
    auto twin = std::make_shared<rs::Twin>();
    rs::g_twins[0].fetch_add(1, std::memory_order_relaxed);
    twin->colour = rs::detail::texture_for_tests(new Fake(2, 1, slices), 0, std::nullopt);
    twin->plane = rs::detail::texture_for_tests(new Fake(3, 1, slices), 0, std::nullopt);
    list.twin_out(depth, twin, larp::gpu::barriers::kWhole);
  };

  list.note_views_bound(ring);
  record(ho::kPlaneViews);
  CHECK(list.bound_ring() == ring && list.pass_state_left() && !list.pass_state_left());
  CHECK(saw("create 256") == 0);
  CHECK(saw("heap") == 0 && saw("table 0x8000") == 1 && saw("table 0x9fe0") == 1);
  record(ho::kPlaneViews);
  CHECK(!list.bound_ring() && list.pass_state_left());
  CHECK(saw("create 256") == 1);
  CHECK(saw("heap") == 1 && saw("table 0x2000") == 1 && saw("table 0x3fe0") == 1);
  record(2);  // Both rings are still held by this recording.
  CHECK(saw("create 2") == 1 && saw("release 2") == 0);
  record(300);
  CHECK(saw("create 300") == 1 && saw("release 300") == 0 && saw("draw") == 814);
  record(301);
  CHECK(saw("refused") == 1 && saw("heap") == 3 && saw("draw") == 814);
  list.note_views_bound(ring);
  const u64 sent = queue.enter_submit_guard().advance_started();
  list.release();
  CHECK(!list.bound_ring() && !list.pass_state_left());
  ho::PlaneLease available;
  const auto in_flight = available.take(ring, 1);
  CHECK(!in_flight);
  CHECK(saw("release 2") == 0 && saw("release 300") == 0);
  queue.finished.store(sent);
  queue.bury(sent);
  CHECK(saw("release 2") == 1 && saw("release 300") == 1);
  const auto reclaimed = available.take(ring, ho::kPlaneViews);
  CHECK(reclaimed);
  ho::set_host_list_calls(saved_lists);
}

// A pipeline that cannot be made is said once and the pass then records nothing, without asking again.
TEST(gpu_host_planes_pass_refused_once) {
  const Saved saved;
  ho::set_planes_calls(stand_ins());
  g_compile_fails = true;
  ho::record_plane_pass(nullptr, res(1), res(2));
  ho::record_plane_pass(nullptr, res(1), res(2));
  CHECK(g_compiles == 1);
  int warned = 0, compiled_not = 0;
  for (const std::string& s : g_said) {
    if (s.starts_with("log depth planes: no pipeline to draw one from its twin")) ++warned;
    if (s == "log shaders of ours: one did not compile: bad \xEF\xBF\xBD") ++compiled_not;
    CHECK(s != "draw" && s != "heap");
  }
  CHECK(warned == 1 && compiled_not == 1);
}

// compile: no code blob is the empty error.
TEST(gpu_host_planes_compile_no_code) {
  const Saved saved;
  ho::PlanesCalls c = stand_ins();
  c.d3d_compile = [](std::string_view, const char*, const char*) { return ho::Compiled{}; };
  ho::set_planes_calls(c);
  const auto code = ho::compile("x", "main", "cs_5_1");
  CHECK(!code && code.error().code() == 0);
}

// A stencil plane's twin: the plane's subresources (after the depth plane's) through the buffer, both ways; a
// twin with no buffer: one mip of a range, the range clipped to the shape.
TEST(gpu_host_planes_twin_copies) {
  const Saved saved;
  ho::set_planes_calls(stand_ins());
  const u64 into = rs::g_twins[3].load(), lacked = rs::g_planes[1].load();
  Fake* const depth_res = new Fake(1, 3, 2);
  Fake* const colour_res = new Fake(2, 1, 1);
  Fake* const through_res = new Fake(5, 1, 1);
  const auto depth = rs::detail::texture_for_tests(depth_res, 0, std::nullopt);
  auto twin = std::make_shared<rs::Twin>();
  twin->colour = rs::detail::texture_for_tests(colour_res, 0, std::nullopt);
  twin->through = through_res;
  twin->through_rows = {rs::PlacedFootprint{0, 61, 4, 4, 1, 256}, rs::PlacedFootprint{1024, 61, 2, 2, 1, 256}};
  twin->plane = rs::detail::texture_for_tests(new Fake(3, 1, 1), 0, std::nullopt);
  ho::record_twin_copy(nullptr, *depth, *twin, larp::gpu::barriers::kWhole, true);
  const std::vector<std::string> through = {
      "barrier 5 0x0 0x400", "region 5@0 1[2]", "region 5@1024 1[3]", "barrier 5 0x400 0x800",
      "region 2[0] 5@0",     "region 2[1] 5@1024", "barrier 5 0x800 0x0"};
  CHECK(g_said == through);
  CHECK(rs::g_twins[3].load() == into + 1 && rs::g_planes[1].load() == lacked + 1);
  g_said.clear();
  twin->through->Release();
  twin->through = nullptr;
  ho::record_twin_copy(nullptr, *depth, *twin, {1, 0, 0, 0, 0, 0}, false);
  // Mips 1..3 of slices 1..9: shape 3 mips by 2 slices.
  ho::record_twin_copy(nullptr, *depth, *twin, {1, 2, 1, 8, 0, 0}, false);
  const std::vector<std::string> plain = {"region 1[1] 2[1]", "region 1[4] 2[4]", "region 1[5] 2[5]"};
  CHECK(g_said == plain);
  CHECK(rs::g_planes[1].load() == lacked + 1);
}

// Upstream #5576: a twin copy's range clamped to the shape, an index outside it naming none.
TEST(gpu_host_planes_twin_copy_indices) {
  using V = std::vector<u32>;
  const auto indices = [](const std::array<u32, 6>& sub, u32 mips, u32 slices) {
    V out;
    ho::detail::for_each_twin_index(sub, mips, slices, [&](u32 i) { out.push_back(i); });
    return out;
  };
  constexpr u32 kMax = 0xFFFF'FFFFu;
  // Inside the shape: what the unclamped loops named.
  const auto unclamped = [](const std::array<u32, 6>& sub, u32 mips, u32 slices) {
    V v;
    for (u32 slice = sub[2]; slice < std::min(sub[2] + sub[3], slices); ++slice)
      for (u32 mip = sub[0]; mip < std::min(sub[0] + sub[1], mips); ++mip) v.push_back(mip + slice * mips);
    return v;
  };
  for (const std::array<u32, 6>& sub : {std::array<u32, 6>{0, 1, 0, 1, 0, 1}, std::array<u32, 6>{1, 2, 0, 3, 0, 1},
                                        std::array<u32, 6>{0, 4, 2, 1, 0, 1}, std::array<u32, 6>{2, 5, 1, 9, 0, 1}})
    CHECK(indices(sub, 4, 3) == unclamped(sub, 4, 3));
  CHECK(indices({1, 2, 1, 2, 0, 1}, 4, 3) == (V{5, 6, 9, 10}));
  // All that remain, clamped.
  CHECK(indices({1, kMax, 0, 1, 0, 1}, 4, 3) == (V{1, 2, 3}));
  CHECK(indices({0, 1, 1, kMax, 0, 1}, 4, 3) == (V{4, 8}));
  CHECK(indices({3, kMax, 2, kMax, 0, 1}, 4, 3) == (V{11}));
  // An index names itself inside the shape, none outside it, every one for u32 max.
  CHECK(indices({11, 0, 0, 0, 0, 0}, 4, 3) == (V{11}));
  CHECK(indices({12, 0, 0, 0, 0, 0}, 4, 3).empty());
  CHECK(indices({kMax, 0, 0, 0, 0, 0}, 2, 2) == (V{0, 1, 2, 3}));
  // A range starting past the shape, of no slices, or of a shape past u32: none.
  CHECK(indices({4, 1, 0, 1, 0, 1}, 4, 3).empty());
  CHECK(indices({0, 1, 3, 1, 0, 1}, 4, 3).empty());
  CHECK(indices({0, 1, 0, 0, 0, 1}, 4, 3).empty());
  CHECK(indices({0, 1, 0, 1, 0, 1}, kMax, kMax).empty());
  CHECK(indices({kMax, 0, 0, 0, 0, 0}, 0, kMax).empty());
  CHECK(indices({kMax, 0, 0, 0, 0, 0}, kMax, 1).empty());
}

// String::from_utf8_lossy's replacements.
TEST(gpu_host_planes_utf8_lossy) {
  CHECK(ho::detail::utf8_lossy("ok") == "ok");
  CHECK(ho::detail::utf8_lossy("a\xff" "b") == "a\xEF\xBF\xBD" "b");
  CHECK(ho::detail::utf8_lossy("\xe2\x82") == "\xEF\xBF\xBD");
  CHECK(ho::detail::utf8_lossy("\xe2\x82\xac") == "\xe2\x82\xac");
  CHECK(ho::detail::utf8_lossy("\xed\xa0\x80") == "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD");
}

// fill_planes_hooks sets the two HostList entries and host_compile and keeps the rest.
TEST(gpu_host_planes_fill_hooks) {
  const ho::HostListCalls lists = ho::host_list_calls();
  const larp::gpu::present::PresentHooks hooks = larp::gpu::present::present_hooks();
  ho::fill_planes_hooks();
  const ho::HostListCalls now = ho::host_list_calls();
  CHECK(now.record_twin_copy != nullptr && now.record_list_plane_pass == &ho::record_list_plane_pass);
  CHECK(now.resource_barrier == lists.resource_barrier && now.warn == lists.warn);
  const larp::gpu::present::PresentHooks after = larp::gpu::present::present_hooks();
  CHECK(after.host_compile != nullptr && after.shows_wrote == hooks.shows_wrote);
  larp::gpu::present::set_present_hooks(hooks);
  // set_host_list_calls keeps real entries under unset ones: put the saved table back whole.
  ho::HostListCalls back = lists;
  ho::set_host_list_calls(back);
  CHECK(ho::host_list_calls().record_list_plane_pass == lists.record_list_plane_pass);
  CHECK(ho::host_list_calls().record_plane_pass == lists.record_plane_pass);
}
