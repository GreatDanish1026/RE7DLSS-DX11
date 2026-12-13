// rdx (D3D11): the hook layer that replaces ReShade for the DX11 add-on 2.0 (a REFramework plugin,
// no ReShade). Port of the D3D12 rdx in RE2/RE3/RE4/RE7/VillageDLSS 2.0.
//
// The add-on code (main.cpp, upscaler.cpp) is written against ReShade's add-on API. rdx serves
// that API itself:
//   - rdx_hooks.cpp: hooks the game's D3D11CreateDevice import from this DLL's DllMain (REFramework
//     loads plugins before the game creates its device), then the device and device-context
//     vtables, and fires ReShade's add-on events from them in ReShade's order (state changes after
//     the call; draws, copies, clears and unmaps before it, with a callback able to skip a draw).
//     Events fire only for calls the game itself makes (return address in the game's exe): the
//     add-on's own D3D11 calls, the DLSS / FSR bridge and REFramework's overlay stay invisible.
//     Destruction is seen through a private-data interface D3D11 releases with the object.
//   - rdx_api.cpp: ReShade's device / command_list / command_queue / swapchain objects on D3D11
//     (handles are the native pointers, as in ReShade's D3D11 backend).
//   - rdx_convert.cpp: ReShade's own D3D11 description conversions.
//   - rdx_events.cpp: the event registry, settings (<product>.ini), logging.
// Present comes from REFramework's present callback (refplugin.cpp), like Windows' own swapchain
// in the D3D12 rdx: no swapchain hooks.
// With ReShade still installed, the device and contexts the game holds are ReShade's: rdx hooks
// those, above ReShade, so it sees the game's own calls.
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <reshade.hpp>

namespace rdx {
using namespace reshade::api;
using reshade::addon_event;

// ---------------------------------------------------------------- events (rdx_events.cpp)

constexpr int kMaxEvents = 128;
constexpr int kMaxCallbacks = 16;
extern std::atomic<void*> g_events[kMaxEvents][kMaxCallbacks];
extern std::atomic<bool> g_eventUsed[kMaxEvents];
extern std::atomic<uint32_t> g_fired[kMaxEvents];  // events fired (diagnostics, logged at presents)
extern std::atomic<bool> g_counting;                // the counters run for the first 1800 frames

inline bool Has(addon_event ev) { return g_eventUsed[static_cast<int>(ev)].load(std::memory_order_relaxed); }

// Calls every callback of <ev>; for events that can skip the call, true once one asks to skip
// (the rest aren't called, as in ReShade).
template <addon_event ev, typename... Args>
inline bool Invoke(Args&&... args) {
    using Traits = reshade::addon_event_traits<ev>;
    if (!Has(ev)) return false;
    if (g_counting.load(std::memory_order_relaxed)) g_fired[static_cast<int>(ev)].fetch_add(1, std::memory_order_relaxed);
    for (auto& slot : g_events[static_cast<int>(ev)]) {
        void* p = slot.load(std::memory_order_acquire);
        if (!p) continue;
        auto fn = reinterpret_cast<typename Traits::decl>(p);
        if constexpr (std::is_same_v<typename Traits::type, bool>) {
            if (fn(args...)) return true;
        } else {
            fn(args...);
        }
    }
    return false;
}

void Log(const char* fmt, ...);
std::wstring ExeDirW();

// ---------------------------------------------------------------- private data (ReShade's api_object)

class PrivateData {
public:
    void Get(const uint8_t guid[16], uint64_t* data) const;
    void Set(const uint8_t guid[16], uint64_t data);

private:
    mutable std::mutex m_;
    std::vector<std::pair<GUID, uint64_t>> v_;
};

// ---------------------------------------------------------------- API objects (rdx_api.cpp)

class Device;
class Context;
class Swapchain;

Device* GameDevice();
Context* ContextOf(void* nativeContext);  // nullptr: not one of the game's contexts
Context* ImmediateContext();
Swapchain* GameSwapchain();

class Device final : public device {
public:
    explicit Device(ID3D11Device* d) : d_(d) {}
    ID3D11Device* d3d() const { return d_; }

    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(d_); }
    void get_private_data(const uint8_t guid[16], uint64_t* data) const override { pd_.Get(guid, data); }
    void set_private_data(const uint8_t guid[16], const uint64_t data) override { pd_.Set(guid, data); }
    device_api get_api() const override { return device_api::d3d11; }
    bool check_capability(device_caps) const override;
    bool check_format_support(format, resource_usage) const override;
    bool create_sampler(const sampler_desc& desc, sampler* out) override;
    void destroy_sampler(sampler s) override;
    bool create_resource(const resource_desc& desc, const subresource_data* initial, resource_usage state, resource* out,
                         void** shared = nullptr) override;
    void destroy_resource(resource r) override;
    resource_desc get_resource_desc(resource r) const override;
    bool create_resource_view(resource r, resource_usage usage, const resource_view_desc& desc, resource_view* out) override;
    void destroy_resource_view(resource_view v) override;
    resource get_resource_from_view(resource_view v) const override;
    resource_view_desc get_resource_view_desc(resource_view v) const override;
    bool map_buffer_region(resource r, uint64_t offset, uint64_t size, map_access access, void** out) override;
    void unmap_buffer_region(resource r) override;
    bool map_texture_region(resource, uint32_t, const subresource_box*, map_access, subresource_data*) override { return false; }
    void unmap_texture_region(resource, uint32_t) override {}
    void update_buffer_region(const void* data, resource r, uint64_t offset, uint64_t size) override;
    void update_texture_region(const subresource_data&, resource, uint32_t, const subresource_box*) override {}
    bool create_pipeline(pipeline_layout, uint32_t, const pipeline_subobject*, pipeline*) override { return false; }
    void destroy_pipeline(pipeline p) override;
    bool create_pipeline_layout(uint32_t, const pipeline_layout_param*, pipeline_layout* out) override {
        *out = {0};
        return true;
    }
    void destroy_pipeline_layout(pipeline_layout) override {}
    bool allocate_descriptor_tables(uint32_t, pipeline_layout, uint32_t, descriptor_table*) override { return false; }
    void free_descriptor_tables(uint32_t, const descriptor_table*) override {}
    void get_descriptor_heap_offset(descriptor_table, uint32_t, uint32_t, descriptor_heap* heap, uint32_t* offset) const override {
        *heap = {0}, *offset = 0;
    }
    void copy_descriptor_tables(uint32_t, const descriptor_table_copy*) override {}
    void update_descriptor_tables(uint32_t, const descriptor_table_update*) override {}
    bool create_query_heap(query_type, uint32_t, query_heap*) override { return false; }
    void destroy_query_heap(query_heap) override {}
    bool get_query_heap_results(query_heap, query_type, uint32_t, uint32_t, void*, uint32_t) override { return false; }
    void set_resource_name(resource, const char*) override {}
    void set_resource_view_name(resource_view, const char*) override {}
    bool create_fence(uint64_t, fence_flags, fence*, void**) override { return false; }
    void destroy_fence(fence) override {}
    uint64_t get_completed_fence_value(fence) const override { return 0; }
    bool wait(fence, uint64_t, uint64_t) override { return false; }
    bool signal(fence, uint64_t) override { return false; }
    bool get_property(device_properties, void*) const override { return false; }
    uint64_t get_resource_view_gpu_address(resource_view) const override { return 0; }
    void get_acceleration_structure_size(acceleration_structure_type, acceleration_structure_build_flags, uint32_t,
                                         const acceleration_structure_build_input*, uint64_t*, uint64_t*, uint64_t*) const override {}
    bool get_pipeline_shader_group_handles(pipeline, uint32_t, uint32_t, void*) override { return false; }

private:
    ID3D11Device* d_;
    PrivateData pd_;
};

// A device context (immediate or deferred) as ReShade's command_list; the immediate one is also
// the command_queue (ReShade's D3D11 backend: the queue's native object is the immediate context).
class Context final : public command_list {
public:
    Context(Device* dev, ID3D11DeviceContext* c) : dev_(dev), c_(c) {}
    ID3D11DeviceContext* d3d() const { return c_; }

    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(c_); }
    void get_private_data(const uint8_t guid[16], uint64_t* data) const override { pd_.Get(guid, data); }
    void set_private_data(const uint8_t guid[16], const uint64_t data) override { pd_.Set(guid, data); }
    device* get_device() override { return dev_; }
    void barrier(uint32_t, const resource*, const resource_usage*, const resource_usage*) override {}
    void begin_render_pass2(uint32_t, const render_pass_render_target_desc*, const render_pass_depth_stencil_desc*, render_pass_flags) override {}
    void end_render_pass() override {}
    void bind_render_targets_and_depth_stencil(uint32_t count, const resource_view* rtvs, resource_view dsv) override;
    void bind_pipeline(pipeline_stage stages, pipeline p) override;
    void bind_pipeline_states(uint32_t, const dynamic_state*, const uint32_t*) override {}
    void bind_viewports(uint32_t first, uint32_t count, const viewport* vps) override;
    void bind_scissor_rects(uint32_t first, uint32_t count, const rect* rects) override;
    void push_constants(shader_stage, pipeline_layout, uint32_t, uint32_t, uint32_t, const void*) override {}
    void push_descriptors(shader_stage stages, pipeline_layout layout, uint32_t param, const descriptor_table_update& update) override;
    void bind_descriptor_tables2(shader_stage, pipeline_layout, uint32_t, uint32_t, const descriptor_table*, uint32_t, const uint32_t*) override {}
    void bind_index_buffer(resource, uint64_t, uint32_t) override {}
    void bind_vertex_buffers(uint32_t, uint32_t, const resource*, const uint64_t*, const uint32_t*) override {}
    void bind_stream_output_buffers(uint32_t, uint32_t, const resource*, const uint64_t*, const uint64_t*, const resource*,
                                    const uint64_t*) override {}
    void draw(uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance) override;
    void draw_indexed(uint32_t indices, uint32_t instances, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) override;
    void dispatch(uint32_t x, uint32_t y, uint32_t z) override;
    void dispatch_mesh(uint32_t, uint32_t, uint32_t) override {}
    void dispatch_rays(resource, uint64_t, uint64_t, resource, uint64_t, uint64_t, uint64_t, resource, uint64_t, uint64_t, uint64_t,
                       resource, uint64_t, uint64_t, uint64_t, uint32_t, uint32_t, uint32_t) override {}
    void draw_or_dispatch_indirect(indirect_command, resource, uint64_t, uint32_t, uint32_t) override {}
    void copy_resource(resource src, resource dst) override;
    void copy_buffer_region(resource, uint64_t, resource, uint64_t, uint64_t) override {}
    void copy_buffer_to_texture(resource, uint64_t, uint32_t, uint32_t, resource, uint32_t, const subresource_box*) override {}
    void copy_texture_region(resource src, uint32_t src_sub, const subresource_box* src_box, resource dst, uint32_t dst_sub,
                             const subresource_box* dst_box, filter_mode filter) override;
    void copy_texture_to_buffer(resource, uint32_t, const subresource_box*, resource, uint64_t, uint32_t, uint32_t) override {}
    void resolve_texture_region(resource, uint32_t, const subresource_box*, resource, uint32_t, uint32_t, uint32_t, uint32_t,
                                format) override {}
    void clear_depth_stencil_view(resource_view, const float*, const uint8_t*, uint32_t, const rect*) override {}
    void clear_render_target_view(resource_view rtv, const float color[4], uint32_t, const rect*) override;
    void clear_unordered_access_view_uint(resource_view, const uint32_t[4], uint32_t, const rect*) override {}
    void clear_unordered_access_view_float(resource_view, const float[4], uint32_t, const rect*) override {}
    void generate_mipmaps(resource_view) override {}
    void begin_query(query_heap, query_type, uint32_t) override {}
    void end_query(query_heap, query_type, uint32_t) override {}
    void copy_query_heap_results(query_heap, query_type, uint32_t, uint32_t, resource, uint64_t, uint32_t) override {}
    void copy_acceleration_structure(resource_view, resource_view, acceleration_structure_copy_mode) override {}
    void build_acceleration_structure(acceleration_structure_type, acceleration_structure_build_flags, uint32_t,
                                      const acceleration_structure_build_input*, resource, uint64_t, resource_view, resource_view,
                                      acceleration_structure_build_mode) override {}
    void query_acceleration_structures(uint32_t, const resource_view*, query_heap, query_type, uint32_t) override {}
    void update_buffer_region(const void* data, resource r, uint64_t offset, uint64_t size) override;
    void update_texture_region(const subresource_data&, resource, uint32_t, const subresource_box*) override {}
    void begin_debug_event(const char*, const float[4]) override {}
    void end_debug_event() override {}
    void insert_debug_marker(const char*, const float[4]) override {}

private:
    Device* dev_;
    ID3D11DeviceContext* c_;
    PrivateData pd_;
};

class Queue final : public command_queue {
public:
    Queue(Device* dev, Context* immediate) : dev_(dev), imm_(immediate) {}
    uint64_t get_native() const override { return imm_->get_native(); }
    void get_private_data(const uint8_t guid[16], uint64_t* data) const override { pd_.Get(guid, data); }
    void set_private_data(const uint8_t guid[16], const uint64_t data) override { pd_.Set(guid, data); }
    device* get_device() override { return dev_; }
    command_queue_type get_type() const override { return command_queue_type::graphics | command_queue_type::compute | command_queue_type::copy; }
    void wait_idle() const override {}
    void flush_immediate_command_list() const override { imm_->d3d()->Flush(); }
    command_list* get_immediate_command_list() override { return imm_; }
    void begin_debug_event(const char*, const float[4]) override {}
    void end_debug_event() override {}
    void insert_debug_marker(const char*, const float[4]) override {}
    bool wait(fence, uint64_t) override { return false; }
    bool signal(fence, uint64_t) override { return false; }
    uint64_t get_timestamp_frequency() const override { return 0; }

private:
    Device* dev_;
    Context* imm_;
    PrivateData pd_;
};

class Swapchain final : public swapchain {
public:
    Swapchain(Device* dev, IDXGISwapChain* sc, HWND wnd) : dev_(dev), sc_(sc), wnd_(wnd) {}
    IDXGISwapChain* dxgi() const { return sc_; }

    uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(sc_); }
    void get_private_data(const uint8_t guid[16], uint64_t* data) const override { pd_.Get(guid, data); }
    void set_private_data(const uint8_t guid[16], const uint64_t data) override { pd_.Set(guid, data); }
    device* get_device() override { return dev_; }
    void* get_hwnd() const override { return wnd_; }
    resource get_back_buffer(uint32_t index) override;
    uint32_t get_back_buffer_count() const override { return 1; }
    uint32_t get_current_back_buffer_index() const override { return 0; }
    bool check_color_space_support(color_space) const override { return false; }
    color_space get_color_space() const override { return color_space::unknown; }

private:
    Device* dev_;
    IDXGISwapChain* sc_;
    HWND wnd_;
    PrivateData pd_;
};

// Called by the hooks.
Device* CreateDeviceWrapper(ID3D11Device* d);
Context* CreateContextWrapper(ID3D11DeviceContext* c);
void ForgetContext(ID3D11DeviceContext* c);
int ListContexts(ID3D11DeviceContext** out, int max);  // the game's contexts now
Queue* GameQueue();
Swapchain* SetSwapchain(IDXGISwapChain* sc, HWND wnd);  // the game's (nullptr: gone)

// ---------------------------------------------------------------- hooks (rdx_hooks.cpp)

// From DllMain: the game's D3D11CreateDevice import and DXGI swapchain creation.
void InstallEarly(HMODULE self);

// Destruction notice: D3D11 releases this with the object it's attached to.
void OnDestroyed(ID3D11DeviceChild* object, void (*fn)(void* object, void* ctx), void* ctx);

}  // namespace rdx
