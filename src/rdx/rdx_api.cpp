// rdx (D3D11): ReShade's device / command_list / command_queue / swapchain objects on D3D11, as
// ReShade's D3D11 backend serves them (handles are the native object pointers). Only what the
// add-on uses does anything; the rest is there to complete ReShade's interfaces.
//
// The add-on's own calls through these objects go through the hooked vtables like anyone's, but
// they don't come from the game's exe, so they fire no events (ReShade's API calls don't either).

#include "rdx.hpp"

#include "rdx_convert.hpp"

namespace rdx {

using namespace reshade::d3d11;

namespace {

std::atomic<Device*> g_device{nullptr};
std::atomic<Queue*> g_queue{nullptr};
std::atomic<Context*> g_immediate{nullptr};
std::atomic<Swapchain*> g_swapchain{nullptr};

// The game's contexts by native pointer: a short list read without a lock on every hooked call.
// Wrappers of destroyed contexts are left allocated (a few, once each): a call in flight on
// another thread may still hold one.
constexpr int kMaxContexts = 64;
std::atomic<void*> g_ctxNative[kMaxContexts];
std::atomic<Context*> g_ctxWrap[kMaxContexts];
std::mutex g_ctxMutex;

template <typename T>
T* Ptr(uint64_t handle) {
    return reinterpret_cast<T*>(static_cast<uintptr_t>(handle));
}

ID3D11DeviceContext* Imm() {
    Context* c = g_immediate.load();
    return c ? c->d3d() : nullptr;
}

}  // namespace

Device* GameDevice() { return g_device.load(std::memory_order_acquire); }
Queue* GameQueue() { return g_queue.load(std::memory_order_acquire); }
Context* ImmediateContext() { return g_immediate.load(std::memory_order_acquire); }
Swapchain* GameSwapchain() { return g_swapchain.load(std::memory_order_acquire); }

Context* ContextOf(void* native) {
    if (!native) return nullptr;
    for (int i = 0; i < kMaxContexts; ++i)
        if (g_ctxNative[i].load(std::memory_order_acquire) == native) return g_ctxWrap[i].load(std::memory_order_acquire);
    return nullptr;
}

Device* CreateDeviceWrapper(ID3D11Device* d) {
    Device* w = new Device(d);
    g_device.store(w, std::memory_order_release);
    return w;
}

Context* CreateContextWrapper(ID3D11DeviceContext* c) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    if (Context* w = ContextOf(c)) return w;
    Context* w = new Context(GameDevice(), c);
    for (int i = 0; i < kMaxContexts; ++i) {
        if (g_ctxNative[i].load()) continue;
        g_ctxWrap[i].store(w, std::memory_order_release);
        g_ctxNative[i].store(c, std::memory_order_release);
        if (c->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && !g_immediate.load()) {
            g_immediate.store(w, std::memory_order_release);
            g_queue.store(new Queue(GameDevice(), w), std::memory_order_release);
        }
        return w;
    }
    Log("too many device contexts (%d): the rest aren't followed", kMaxContexts);
    return nullptr;
}

int ListContexts(ID3D11DeviceContext** out, int max) {
    int n = 0;
    for (int i = 0; i < kMaxContexts && n < max; ++i)
        if (void* c = g_ctxNative[i].load(std::memory_order_acquire)) out[n++] = static_cast<ID3D11DeviceContext*>(c);
    return n;
}

void ForgetContext(ID3D11DeviceContext* c) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    for (int i = 0; i < kMaxContexts; ++i)
        if (g_ctxNative[i].load() == c) g_ctxNative[i].store(nullptr, std::memory_order_release);
}

Swapchain* SetSwapchain(IDXGISwapChain* sc, HWND wnd) {
    Swapchain* w = sc ? new Swapchain(GameDevice(), sc, wnd) : nullptr;  // the old one stays allocated (see contexts)
    g_swapchain.store(w, std::memory_order_release);
    return w;
}

// ---------------------------------------------------------------- device

bool Device::check_capability(device_caps c) const {
    switch (c) {
        case device_caps::compute_shader:
        case device_caps::sampler_anisotropic:
        case device_caps::sampler_compare:
        case device_caps::copy_buffer_region:
        case device_caps::shared_resource:
            return true;
        default:
            return false;
    }
}

bool Device::check_format_support(format f, resource_usage usage) const {
    UINT support = 0;
    if (FAILED(d_->CheckFormatSupport(convert_format(f), &support))) return false;
    if ((usage & resource_usage::render_target) != 0 && !(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET)) return false;
    if ((usage & resource_usage::depth_stencil) != 0 && !(support & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL)) return false;
    if ((usage & resource_usage::shader_resource) != 0 && !(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) return false;
    if ((usage & resource_usage::unordered_access) != 0 && !(support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW)) return false;
    return true;
}

bool Device::create_sampler(const sampler_desc& desc, sampler* out) {
    D3D11_SAMPLER_DESC d = {};
    convert_sampler_desc(desc, d);
    ID3D11SamplerState* s = nullptr;
    if (FAILED(d_->CreateSamplerState(&d, &s))) {
        *out = {0};
        return false;
    }
    *out = {reinterpret_cast<uintptr_t>(s)};
    return true;
}

void Device::destroy_sampler(sampler s) {
    if (s.handle) Ptr<ID3D11SamplerState>(s.handle)->Release();
}

bool Device::create_resource(const resource_desc& desc, const subresource_data* initial, resource_usage, resource* out, void**) {
    *out = {0};
    const auto* init = reinterpret_cast<const D3D11_SUBRESOURCE_DATA*>(initial);
    switch (desc.type) {
        case resource_type::buffer: {
            D3D11_BUFFER_DESC d = {};
            convert_resource_desc(desc, d);
            ID3D11Buffer* b = nullptr;
            if (FAILED(d_->CreateBuffer(&d, init, &b))) return false;
            *out = {reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(b))};
            return true;
        }
        case resource_type::texture_1d: {
            D3D11_TEXTURE1D_DESC d = {};
            convert_resource_desc(desc, d);
            ID3D11Texture1D* t = nullptr;
            if (FAILED(d_->CreateTexture1D(&d, init, &t))) return false;
            *out = {reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(t))};
            return true;
        }
        case resource_type::texture_2d: {
            D3D11_TEXTURE2D_DESC d = {};
            convert_resource_desc(desc, d);
            ID3D11Texture2D* t = nullptr;
            if (FAILED(d_->CreateTexture2D(&d, init, &t))) return false;
            *out = {reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(t))};
            return true;
        }
        case resource_type::texture_3d: {
            D3D11_TEXTURE3D_DESC d = {};
            convert_resource_desc(desc, d);
            ID3D11Texture3D* t = nullptr;
            if (FAILED(d_->CreateTexture3D(&d, init, &t))) return false;
            *out = {reinterpret_cast<uintptr_t>(static_cast<ID3D11Resource*>(t))};
            return true;
        }
        default:
            return false;
    }
}

void Device::destroy_resource(resource r) {
    if (r.handle) Ptr<ID3D11Resource>(r.handle)->Release();
}

resource_desc Device::get_resource_desc(resource r) const {
    auto* res = Ptr<ID3D11Resource>(r.handle);
    if (!res) return {};
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    res->GetType(&dim);
    switch (dim) {
        case D3D11_RESOURCE_DIMENSION_BUFFER: {
            D3D11_BUFFER_DESC d;
            static_cast<ID3D11Buffer*>(res)->GetDesc(&d);
            return convert_resource_desc(d);
        }
        case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
            D3D11_TEXTURE1D_DESC d;
            static_cast<ID3D11Texture1D*>(res)->GetDesc(&d);
            return convert_resource_desc(d);
        }
        case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
            D3D11_TEXTURE2D_DESC d;
            static_cast<ID3D11Texture2D*>(res)->GetDesc(&d);
            return convert_resource_desc(d);
        }
        case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
            D3D11_TEXTURE3D_DESC d;
            static_cast<ID3D11Texture3D*>(res)->GetDesc(&d);
            return convert_resource_desc(d);
        }
        default:
            return {};
    }
}

bool Device::create_resource_view(resource r, resource_usage usage, const resource_view_desc& desc, resource_view* out) {
    *out = {0};
    auto* res = Ptr<ID3D11Resource>(r.handle);
    if (!res) return false;
    const bool hasDesc = desc.type != resource_view_type::unknown;
    if (usage == resource_usage::shader_resource) {
        D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
        if (hasDesc) convert_resource_view_desc(desc, d);
        ID3D11ShaderResourceView* v = nullptr;
        if (FAILED(d_->CreateShaderResourceView(res, hasDesc ? &d : nullptr, &v))) return false;
        *out = {reinterpret_cast<uintptr_t>(v)};
        return true;
    }
    if (usage == resource_usage::render_target) {
        D3D11_RENDER_TARGET_VIEW_DESC d = {};
        if (hasDesc) convert_resource_view_desc(desc, d);
        ID3D11RenderTargetView* v = nullptr;
        if (FAILED(d_->CreateRenderTargetView(res, hasDesc ? &d : nullptr, &v))) return false;
        *out = {reinterpret_cast<uintptr_t>(v)};
        return true;
    }
    if (usage == resource_usage::unordered_access) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC d = {};
        if (hasDesc) convert_resource_view_desc(desc, d);
        ID3D11UnorderedAccessView* v = nullptr;
        if (FAILED(d_->CreateUnorderedAccessView(res, hasDesc ? &d : nullptr, &v))) return false;
        *out = {reinterpret_cast<uintptr_t>(v)};
        return true;
    }
    if (usage == resource_usage::depth_stencil || usage == resource_usage::depth_stencil_write ||
        usage == resource_usage::depth_stencil_read) {
        D3D11_DEPTH_STENCIL_VIEW_DESC d = {};
        if (hasDesc) convert_resource_view_desc(desc, d);
        ID3D11DepthStencilView* v = nullptr;
        if (FAILED(d_->CreateDepthStencilView(res, hasDesc ? &d : nullptr, &v))) return false;
        *out = {reinterpret_cast<uintptr_t>(v)};
        return true;
    }
    return false;
}

void Device::destroy_resource_view(resource_view v) {
    if (v.handle) Ptr<ID3D11View>(v.handle)->Release();
}

resource Device::get_resource_from_view(resource_view v) const {
    auto* view = Ptr<ID3D11View>(v.handle);
    if (!view) return {0};
    ID3D11Resource* r = nullptr;
    view->GetResource(&r);
    if (r) r->Release();  // the view keeps it
    return {reinterpret_cast<uintptr_t>(r)};
}

resource_view_desc Device::get_resource_view_desc(resource_view v) const {
    auto* view = Ptr<ID3D11View>(v.handle);
    if (!view) return {};
    void* p = nullptr;
    if (SUCCEEDED(view->QueryInterface(__uuidof(ID3D11ShaderResourceView), &p))) {
        auto* s = static_cast<ID3D11ShaderResourceView*>(p);
        D3D11_SHADER_RESOURCE_VIEW_DESC d;
        s->GetDesc(&d);
        s->Release();
        return convert_resource_view_desc(d);
    }
    if (SUCCEEDED(view->QueryInterface(__uuidof(ID3D11RenderTargetView), &p))) {
        auto* s = static_cast<ID3D11RenderTargetView*>(p);
        D3D11_RENDER_TARGET_VIEW_DESC d;
        s->GetDesc(&d);
        s->Release();
        return convert_resource_view_desc(d);
    }
    if (SUCCEEDED(view->QueryInterface(__uuidof(ID3D11UnorderedAccessView), &p))) {
        auto* s = static_cast<ID3D11UnorderedAccessView*>(p);
        D3D11_UNORDERED_ACCESS_VIEW_DESC d;
        s->GetDesc(&d);
        s->Release();
        return convert_resource_view_desc(d);
    }
    if (SUCCEEDED(view->QueryInterface(__uuidof(ID3D11DepthStencilView), &p))) {
        auto* s = static_cast<ID3D11DepthStencilView*>(p);
        D3D11_DEPTH_STENCIL_VIEW_DESC d;
        s->GetDesc(&d);
        s->Release();
        return convert_resource_view_desc(d);
    }
    return {};
}

bool Device::map_buffer_region(resource r, uint64_t offset, uint64_t, map_access access, void** out) {
    *out = nullptr;
    ID3D11DeviceContext* ctx = Imm();
    if (!ctx || !r.handle) return false;
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(ctx->Map(Ptr<ID3D11Resource>(r.handle), 0, convert_access_flags(access), 0, &m))) return false;
    *out = static_cast<uint8_t*>(m.pData) + offset;
    return true;
}

void Device::unmap_buffer_region(resource r) {
    if (ID3D11DeviceContext* ctx = Imm(); ctx && r.handle) ctx->Unmap(Ptr<ID3D11Resource>(r.handle), 0);
}

void Device::update_buffer_region(const void* data, resource r, uint64_t offset, uint64_t size) {
    if (Context* c = g_immediate.load()) c->update_buffer_region(data, r, offset, size);
}

void Device::destroy_pipeline(pipeline p) {
    if (p.handle) Ptr<IUnknown>(p.handle)->Release();
}

// ---------------------------------------------------------------- device context

void Context::bind_render_targets_and_depth_stencil(uint32_t count, const resource_view* rtvs, resource_view dsv) {
    static_assert(sizeof(resource_view) == sizeof(ID3D11RenderTargetView*));
    c_->OMSetRenderTargets(count, reinterpret_cast<ID3D11RenderTargetView* const*>(rtvs), Ptr<ID3D11DepthStencilView>(dsv.handle));
}

void Context::bind_pipeline(pipeline_stage stages, pipeline p) {
    if ((stages & pipeline_stage::vertex_shader) != 0) c_->VSSetShader(Ptr<ID3D11VertexShader>(p.handle), nullptr, 0);
    if ((stages & pipeline_stage::pixel_shader) != 0) c_->PSSetShader(Ptr<ID3D11PixelShader>(p.handle), nullptr, 0);
    if ((stages & pipeline_stage::compute_shader) != 0) c_->CSSetShader(Ptr<ID3D11ComputeShader>(p.handle), nullptr, 0);
}

void Context::bind_viewports(uint32_t first, uint32_t count, const viewport* vps) {
    if (first != 0) return;  // D3D11 sets them all at once
    static_assert(sizeof(viewport) == sizeof(D3D11_VIEWPORT));
    c_->RSSetViewports(count, reinterpret_cast<const D3D11_VIEWPORT*>(vps));
}

void Context::bind_scissor_rects(uint32_t first, uint32_t count, const rect* rects) {
    if (first != 0) return;
    static_assert(sizeof(rect) == sizeof(D3D11_RECT));
    c_->RSSetScissorRects(count, reinterpret_cast<const D3D11_RECT*>(rects));
}

void Context::push_descriptors(shader_stage stages, pipeline_layout, uint32_t, const descriptor_table_update& u) {
    const UINT first = u.binding, n = u.count;
    if (!n) return;
    switch (u.type) {
        case descriptor_type::sampler: {
            auto* s = static_cast<ID3D11SamplerState* const*>(u.descriptors);
            if ((stages & shader_stage::vertex) != 0) c_->VSSetSamplers(first, n, s);
            if ((stages & shader_stage::pixel) != 0) c_->PSSetSamplers(first, n, s);
            if ((stages & shader_stage::compute) != 0) c_->CSSetSamplers(first, n, s);
            break;
        }
        case descriptor_type::shader_resource_view:
        case descriptor_type::buffer_shader_resource_view: {
            auto* v = static_cast<ID3D11ShaderResourceView* const*>(u.descriptors);
            if ((stages & shader_stage::vertex) != 0) c_->VSSetShaderResources(first, n, v);
            if ((stages & shader_stage::pixel) != 0) c_->PSSetShaderResources(first, n, v);
            if ((stages & shader_stage::compute) != 0) c_->CSSetShaderResources(first, n, v);
            break;
        }
        case descriptor_type::unordered_access_view:
        case descriptor_type::buffer_unordered_access_view:
            if ((stages & shader_stage::compute) != 0)
                c_->CSSetUnorderedAccessViews(first, n, static_cast<ID3D11UnorderedAccessView* const*>(u.descriptors), nullptr);
            break;
        case descriptor_type::constant_buffer: {
            const auto* ranges = static_cast<const buffer_range*>(u.descriptors);
            ID3D11Buffer* bufs[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
            UINT firstConst[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT], numConst[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
            const UINT k = n < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT ? n : D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
            bool ranged = false;
            for (UINT i = 0; i < k; ++i) {
                bufs[i] = Ptr<ID3D11Buffer>(ranges[i].buffer.handle);
                firstConst[i] = static_cast<UINT>(ranges[i].offset / 16);
                numConst[i] = ranges[i].size == UINT64_MAX ? 4096 : static_cast<UINT>((ranges[i].size + 15) / 16);
                ranged |= ranges[i].offset != 0 || ranges[i].size != UINT64_MAX;
            }
            ID3D11DeviceContext1* c1 = nullptr;
            if (ranged && SUCCEEDED(c_->QueryInterface(IID_PPV_ARGS(&c1)))) {
                if ((stages & shader_stage::vertex) != 0) c1->VSSetConstantBuffers1(first, k, bufs, firstConst, numConst);
                if ((stages & shader_stage::pixel) != 0) c1->PSSetConstantBuffers1(first, k, bufs, firstConst, numConst);
                if ((stages & shader_stage::compute) != 0) c1->CSSetConstantBuffers1(first, k, bufs, firstConst, numConst);
                c1->Release();
            } else {
                if ((stages & shader_stage::vertex) != 0) c_->VSSetConstantBuffers(first, k, bufs);
                if ((stages & shader_stage::pixel) != 0) c_->PSSetConstantBuffers(first, k, bufs);
                if ((stages & shader_stage::compute) != 0) c_->CSSetConstantBuffers(first, k, bufs);
            }
            break;
        }
        default:
            break;
    }
}

void Context::draw(uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance) {
    if (instances > 1 || first_instance) c_->DrawInstanced(vertices, instances, first_vertex, first_instance);
    else c_->Draw(vertices, first_vertex);
}

void Context::draw_indexed(uint32_t indices, uint32_t instances, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
    if (instances > 1 || first_instance) c_->DrawIndexedInstanced(indices, instances, first_index, vertex_offset, first_instance);
    else c_->DrawIndexed(indices, first_index, vertex_offset);
}

void Context::dispatch(uint32_t x, uint32_t y, uint32_t z) { c_->Dispatch(x, y, z); }

void Context::copy_resource(resource src, resource dst) {
    c_->CopyResource(Ptr<ID3D11Resource>(dst.handle), Ptr<ID3D11Resource>(src.handle));
}

void Context::copy_texture_region(resource src, uint32_t src_sub, const subresource_box* src_box, resource dst, uint32_t dst_sub,
                                  const subresource_box* dst_box, filter_mode) {
    c_->CopySubresourceRegion(Ptr<ID3D11Resource>(dst.handle), dst_sub, dst_box ? dst_box->left : 0, dst_box ? dst_box->top : 0,
                              dst_box ? dst_box->front : 0, Ptr<ID3D11Resource>(src.handle), src_sub,
                              reinterpret_cast<const D3D11_BOX*>(src_box));
}

void Context::clear_render_target_view(resource_view rtv, const float color[4], uint32_t, const rect*) {
    c_->ClearRenderTargetView(Ptr<ID3D11RenderTargetView>(rtv.handle), color);
}

void Context::update_buffer_region(const void* data, resource r, uint64_t offset, uint64_t size) {
    if (!r.handle || !data) return;
    D3D11_BUFFER_DESC bd = {};
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    Ptr<ID3D11Resource>(r.handle)->GetType(&dim);
    if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) Ptr<ID3D11Buffer>(r.handle)->GetDesc(&bd);
    // The whole buffer: no box (constant buffers take no partial updates on every driver).
    if (offset == 0 && (size == UINT64_MAX || size >= bd.ByteWidth)) {
        c_->UpdateSubresource(Ptr<ID3D11Resource>(r.handle), 0, nullptr, data, 0, 0);
        return;
    }
    const D3D11_BOX box = {static_cast<UINT>(offset), 0, 0, static_cast<UINT>(offset + size), 1, 1};
    c_->UpdateSubresource(Ptr<ID3D11Resource>(r.handle), 0, &box, data, 0, 0);
}

// ---------------------------------------------------------------- swapchain

resource Swapchain::get_back_buffer(uint32_t) {
    ID3D11Resource* r = nullptr;
    if (FAILED(sc_->GetBuffer(0, IID_PPV_ARGS(&r))) || !r) return {0};
    r->Release();  // the swapchain keeps it
    return {reinterpret_cast<uintptr_t>(r)};
}

}  // namespace rdx
