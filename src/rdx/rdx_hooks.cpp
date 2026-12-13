// rdx (D3D11): hooks on the game's D3D11 calls, firing ReShade's add-on events (rdx.hpp).
//
// Installed from DllMain (REFramework loads plugins before the game creates its device): the
// game's D3D11CreateDevice(AndSwapChain) import. From the device the game gets, the vtables of the
// device and its contexts are patched (each class with its own originals: with ReShade installed
// the game holds ReShade's objects). Events fire in ReShade's order (state changes after the call;
// draws, copies, clears, unmaps and updates before it, a draw skippable by a callback) and only
// for calls the game itself makes. Destruction comes from a private-data interface on each object.
// The swapchain is found by hooking the system DXGI factory's swapchain creation; its present is
// REFramework's present callback (refplugin.cpp).

#include "rdx.hpp"

#include <intrin.h>

#include <algorithm>

#include "rdx_convert.hpp"
#include "rdx_slots.h"

#pragma intrinsic(_ReturnAddress)

namespace rdx {

using namespace reshade::d3d11;

namespace {

int g_slot[kSlotCount];
uintptr_t g_exeBase = 0, g_exeEnd = 0;

inline bool FromGame(void* ret) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(ret);
    return a >= g_exeBase && a < g_exeEnd;
}
#define GAME FromGame(_ReturnAddress())

// ---------------------------------------------------------------- vtable patching (as the D3D12 rdx)

struct VtEntry {
    std::atomic<void**> vt{nullptr};
    void* orig[kSlotCount] = {};
};
constexpr int kMaxVts = 64;
VtEntry g_vts[kMaxVts];
std::mutex g_vtMutex;

// ---------------------------------------------------------------- contexts with their own function table
//
// D3D11's device contexts don't share a vtable in d3d11.dll: each context object holds its own
// copy of the function table right after the vtable pointer (object + 8), and D3D11 rewrites
// entries in it as state changes (Draw and others switch between specialised versions). A hook
// written into that table is soon overwritten (draws were never seen). Instead the context's
// vtable pointer is pointed at a table of rdx's: hooked methods go to the hooks, which call
// whatever D3D11's live table holds now; every other method is a thunk that jumps through the
// live table (jmp [rcx + 8 + slot * 8]). D3D11 keeps rewriting its own table as before.
//
// Table layout (per context): [-2] D3D11's table, [-1] its RTTI entry, [0..kInlineSlots) entries.

constexpr int kInlineSlots = 1024;  // more than any D3D11 context table holds
uint8_t* g_thunks = nullptr;        // kInlineSlots x 8 bytes: FF A1 <disp32> (jmp [rcx+disp32]), CC CC
constexpr int kMaxInline = 256;  // contexts made in a run (tables aren't reused)
std::atomic<void**> g_inlineTables[kMaxInline];

bool IsInlineTable(void** vt) {
    for (auto& t : g_inlineTables) {
        void** v = t.load(std::memory_order_acquire);
        if (v == vt) return true;
        if (!v) break;
    }
    return false;
}

inline void* OrigFor(void* obj, RdxSlot s) {
    void** vt = *static_cast<void***>(obj);
    for (VtEntry& e : g_vts) {
        void** v = e.vt.load(std::memory_order_acquire);
        if (v == vt) return e.orig[s];
        if (!v) break;
    }
    if (IsInlineTable(vt)) return static_cast<void**>(vt[-2])[g_slot[s]];  // D3D11's live entry
    return nullptr;
}

template <typename F>
inline F O(void* obj, RdxSlot s) {
    return reinterpret_cast<F>(OrigFor(obj, s));
}

struct Hook {
    RdxSlot slot;
    void* fn;
};

void Patch(void* obj, std::initializer_list<Hook> hooks) {
    void** vt = *static_cast<void***>(obj);
    std::lock_guard<std::mutex> lock(g_vtMutex);
    VtEntry* e = nullptr;
    for (VtEntry& x : g_vts) {
        void** v = x.vt.load();
        if (v == vt || !v) {
            e = &x;
            break;
        }
    }
    if (!e) {
        Log("too many hooked classes");
        return;
    }
    const bool fresh = e->vt.load() == nullptr;
    for (const Hook& h : hooks) {
        if (!fresh && e->orig[h.slot]) continue;
        void** slot = vt + g_slot[h.slot];
        if (*slot == h.fn) continue;
        e->orig[h.slot] = *slot;  // before the vtable is published, before the slot points at us
    }
    if (fresh) e->vt.store(vt, std::memory_order_release);
    for (const Hook& h : hooks) {
        void** slot = vt + g_slot[h.slot];
        if (*slot == h.fn || !e->orig[h.slot]) continue;
        DWORD old;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
            Log("couldn't patch slot %d", g_slot[h.slot]);
            continue;
        }
        *slot = h.fn;
        VirtualProtect(slot, sizeof(void*), old, &old);
    }
}

template <typename F>
void* P(F f) {
    return reinterpret_cast<void*>(f);
}

inline Device* Dev() { return GameDevice(); }
inline resource Res(ID3D11Resource* r) { return resource{reinterpret_cast<uintptr_t>(r)}; }
inline resource_view View(const void* v) { return resource_view{reinterpret_cast<uintptr_t>(v)}; }
inline pipeline Pipe(const void* p) { return pipeline{reinterpret_cast<uintptr_t>(p)}; }

// The game's context making this call (nullptr: not the game, or not a context it created).
inline Context* GameCtx(void* ret, ID3D11DeviceContext* c) { return FromGame(ret) ? ContextOf(c) : nullptr; }

// ---------------------------------------------------------------- destruction notices

// {7C2B5D62-1E1A-4E4B-9C5E-5D2A3F0B11D1}
constexpr GUID kNoticeGuid = {0x7c2b5d62, 0x1e1a, 0x4e4b, {0x9c, 0x5e, 0x5d, 0x2a, 0x3f, 0x0b, 0x11, 0xd1}};

class Notice final : public IUnknown {
public:
    Notice(void (*fn)(void*, void*), void* obj, void* ctx) : fn_(fn), obj_(obj), ctx_(ctx) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown)) {
            *out = this;
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --ref_;
        if (!r) {
            if (armed_) fn_(obj_, ctx_);
            delete this;
        }
        return r;
    }
    bool armed_ = false;

private:
    std::atomic<ULONG> ref_{1};
    void (*fn_)(void*, void*);
    void* obj_;
    void* ctx_;
};

// Attaches a notice unless the object has one already (D3D11 hands out the same sampler for the
// same description: it's still the one already followed). False: it had one, or it can't take one.
template <typename T>
bool Attach(T* o, void (*fn)(void*, void*), void* ctx) {
    IUnknown* had = nullptr;
    UINT size = sizeof(had);
    if (SUCCEEDED(o->GetPrivateData(kNoticeGuid, &size, &had)) && had) {
        had->Release();
        return false;
    }
    auto* n = new Notice(fn, o, ctx);
    n->armed_ = SUCCEEDED(o->SetPrivateDataInterface(kNoticeGuid, n));
    const bool ok = n->armed_;
    n->Release();  // the object holds it now (or it's gone)
    return ok;
}

}  // namespace

void OnDestroyed(ID3D11DeviceChild* object, void (*fn)(void* object, void* ctx), void* ctx) { Attach(object, fn, ctx); }

namespace {

void ResourceGone(void* o, void*) {
    if (Device* d = Dev()) Invoke<addon_event::destroy_resource>(static_cast<device*>(d), Res(static_cast<ID3D11Resource*>(o)));
}
void ViewGone(void* o, void*) {
    if (Device* d = Dev()) Invoke<addon_event::destroy_resource_view>(static_cast<device*>(d), View(o));
}
void PipeGone(void* o, void*) {
    if (Device* d = Dev()) Invoke<addon_event::destroy_pipeline>(static_cast<device*>(d), Pipe(o));
}
void SamplerGone(void* o, void*) {
    if (Device* d = Dev()) Invoke<addon_event::destroy_sampler>(static_cast<device*>(d), sampler{reinterpret_cast<uintptr_t>(o)});
}
void ContextGone(void* o, void*) {
    if (Context* c = ContextOf(o)) Invoke<addon_event::destroy_command_list>(static_cast<command_list*>(c));
    ForgetContext(static_cast<ID3D11DeviceContext*>(o));
}
void DeviceGone(void*, void*) {
    if (Device* d = Dev()) Invoke<addon_event::destroy_device>(static_cast<device*>(d));
}
void SwapchainGone(void* o, void*) {
    if (Swapchain* s = GameSwapchain(); s && s->dxgi() == o) {
        SetSwapchain(nullptr, nullptr);
        Log("the game's swapchain was released");
    }
}

// ---------------------------------------------------------------- device: resources, views, shaders, samplers

void NewResource(ID3D11Resource* r, const resource_desc& desc, const void* init) {
    Device* d = Dev();
    if (!d || !r) return;
    Invoke<addon_event::init_resource>(static_cast<device*>(d), desc, static_cast<const subresource_data*>(init), resource_usage::general, Res(r));
    Attach(r, &ResourceGone, nullptr);
}

HRESULT STDMETHODCALLTYPE HkCreateBuffer(ID3D11Device* dev, const D3D11_BUFFER_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                         ID3D11Buffer** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateBuffer)>(dev, kDevCreateBuffer)(dev, desc, init, out);
    if (game && SUCCEEDED(hr) && out && *out && desc) NewResource(*out, convert_resource_desc(*desc), init);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateTexture1D(ID3D11Device* dev, const D3D11_TEXTURE1D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                            ID3D11Texture1D** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateTexture1D)>(dev, kDevCreateTexture1D)(dev, desc, init, out);
    if (game && SUCCEEDED(hr) && out && *out && desc) NewResource(*out, convert_resource_desc(*desc), init);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateTexture2D(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                            ID3D11Texture2D** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateTexture2D)>(dev, kDevCreateTexture2D)(dev, desc, init, out);
    if (game && SUCCEEDED(hr) && out && *out && desc) NewResource(*out, convert_resource_desc(*desc), init);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateTexture3D(ID3D11Device* dev, const D3D11_TEXTURE3D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                            ID3D11Texture3D** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateTexture3D)>(dev, kDevCreateTexture3D)(dev, desc, init, out);
    if (game && SUCCEEDED(hr) && out && *out && desc) NewResource(*out, convert_resource_desc(*desc), init);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateTexture2D1(ID3D11Device3* dev, const D3D11_TEXTURE2D_DESC1* desc, const D3D11_SUBRESOURCE_DATA* init,
                                             ID3D11Texture2D1** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateTexture2D1)>(dev, kDevCreateTexture2D1)(dev, desc, init, out);
    if (game && SUCCEEDED(hr) && out && *out && desc) NewResource(*out, convert_resource_desc(*desc), init);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateTexture3D1(ID3D11Device3* dev, const D3D11_TEXTURE3D_DESC1* desc, const D3D11_SUBRESOURCE_DATA* init,
                                             ID3D11Texture3D1** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateTexture3D1)>(dev, kDevCreateTexture3D1)(dev, desc, init, out);
    if (game && SUCCEEDED(hr) && out && *out && desc) NewResource(*out, convert_resource_desc(*desc), init);
    return hr;
}

// Views created without a description are reported with the one D3D11 gave them.
void ViewDesc(ID3D11ShaderResourceView* v, D3D11_SHADER_RESOURCE_VIEW_DESC* d) { v->GetDesc(d); }
void ViewDesc(ID3D11UnorderedAccessView* v, D3D11_UNORDERED_ACCESS_VIEW_DESC* d) { v->GetDesc(d); }
void ViewDesc(ID3D11RenderTargetView* v, D3D11_RENDER_TARGET_VIEW_DESC* d) { v->GetDesc(d); }
void ViewDesc(ID3D11DepthStencilView* v, D3D11_DEPTH_STENCIL_VIEW_DESC* d) { v->GetDesc(d); }
void ViewDesc(ID3D11ShaderResourceView1* v, D3D11_SHADER_RESOURCE_VIEW_DESC1* d) { v->GetDesc1(d); }
void ViewDesc(ID3D11UnorderedAccessView1* v, D3D11_UNORDERED_ACCESS_VIEW_DESC1* d) { v->GetDesc1(d); }
void ViewDesc(ID3D11RenderTargetView1* v, D3D11_RENDER_TARGET_VIEW_DESC1* d) { v->GetDesc1(d); }

template <typename V, typename Desc>
void NewView(ID3D11Resource* r, V* v, const Desc* desc, resource_usage usage) {
    Device* d = Dev();
    if (!d || !v) return;
    Desc actual;
    if (!desc) {
        ViewDesc(v, &actual);
        desc = &actual;
    }
    Invoke<addon_event::init_resource_view>(static_cast<device*>(d), Res(r), usage, convert_resource_view_desc(*desc), View(v));
    Attach(v, &ViewGone, nullptr);
}

HRESULT STDMETHODCALLTYPE HkCreateSrv(ID3D11Device* dev, ID3D11Resource* r, const D3D11_SHADER_RESOURCE_VIEW_DESC* desc,
                                      ID3D11ShaderResourceView** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateSrv)>(dev, kDevCreateShaderResourceView)(dev, r, desc, out);
    if (game && SUCCEEDED(hr) && out && *out) NewView(r, *out, desc, resource_usage::shader_resource);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateUav(ID3D11Device* dev, ID3D11Resource* r, const D3D11_UNORDERED_ACCESS_VIEW_DESC* desc,
                                      ID3D11UnorderedAccessView** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateUav)>(dev, kDevCreateUnorderedAccessView)(dev, r, desc, out);
    if (game && SUCCEEDED(hr) && out && *out) NewView(r, *out, desc, resource_usage::unordered_access);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateRtv(ID3D11Device* dev, ID3D11Resource* r, const D3D11_RENDER_TARGET_VIEW_DESC* desc,
                                      ID3D11RenderTargetView** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateRtv)>(dev, kDevCreateRenderTargetView)(dev, r, desc, out);
    if (game && SUCCEEDED(hr) && out && *out) NewView(r, *out, desc, resource_usage::render_target);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateDsv(ID3D11Device* dev, ID3D11Resource* r, const D3D11_DEPTH_STENCIL_VIEW_DESC* desc,
                                      ID3D11DepthStencilView** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateDsv)>(dev, kDevCreateDepthStencilView)(dev, r, desc, out);
    if (game && SUCCEEDED(hr) && out && *out) NewView(r, *out, desc, resource_usage::depth_stencil);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateSrv1(ID3D11Device3* dev, ID3D11Resource* r, const D3D11_SHADER_RESOURCE_VIEW_DESC1* desc,
                                       ID3D11ShaderResourceView1** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateSrv1)>(dev, kDevCreateShaderResourceView1)(dev, r, desc, out);
    if (game && SUCCEEDED(hr) && out && *out) NewView(r, *out, desc, resource_usage::shader_resource);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateUav1(ID3D11Device3* dev, ID3D11Resource* r, const D3D11_UNORDERED_ACCESS_VIEW_DESC1* desc,
                                       ID3D11UnorderedAccessView1** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateUav1)>(dev, kDevCreateUnorderedAccessView1)(dev, r, desc, out);
    if (game && SUCCEEDED(hr) && out && *out) NewView(r, *out, desc, resource_usage::unordered_access);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateRtv1(ID3D11Device3* dev, ID3D11Resource* r, const D3D11_RENDER_TARGET_VIEW_DESC1* desc,
                                       ID3D11RenderTargetView1** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateRtv1)>(dev, kDevCreateRenderTargetView1)(dev, r, desc, out);
    if (game && SUCCEEDED(hr) && out && *out) NewView(r, *out, desc, resource_usage::render_target);
    return hr;
}

template <typename S>
void NewShader(S* s, pipeline_subobject_type type, const void* code, SIZE_T size) {
    Device* d = Dev();
    if (!d || !s) return;
    shader_desc sd = {};
    sd.code = code;
    sd.code_size = size;
    const pipeline_subobject sub = {type, 1, &sd};
    Invoke<addon_event::init_pipeline>(static_cast<device*>(d), pipeline_layout{0}, 1u, &sub, Pipe(s));
    Attach(s, &PipeGone, nullptr);
}

HRESULT STDMETHODCALLTYPE HkCreateVs(ID3D11Device* dev, const void* code, SIZE_T size, ID3D11ClassLinkage* link, ID3D11VertexShader** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateVs)>(dev, kDevCreateVertexShader)(dev, code, size, link, out);
    if (game && SUCCEEDED(hr) && out && *out) NewShader(*out, pipeline_subobject_type::vertex_shader, code, size);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreatePs(ID3D11Device* dev, const void* code, SIZE_T size, ID3D11ClassLinkage* link, ID3D11PixelShader** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreatePs)>(dev, kDevCreatePixelShader)(dev, code, size, link, out);
    if (game && SUCCEEDED(hr) && out && *out) NewShader(*out, pipeline_subobject_type::pixel_shader, code, size);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateCs(ID3D11Device* dev, const void* code, SIZE_T size, ID3D11ClassLinkage* link, ID3D11ComputeShader** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateCs)>(dev, kDevCreateComputeShader)(dev, code, size, link, out);
    if (game && SUCCEEDED(hr) && out && *out) NewShader(*out, pipeline_subobject_type::compute_shader, code, size);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateSampler(ID3D11Device* dev, const D3D11_SAMPLER_DESC* desc, ID3D11SamplerState** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateSampler)>(dev, kDevCreateSamplerState)(dev, desc, out);
    if (!game || FAILED(hr) || !out || !*out || !desc) return hr;
    Device* d = Dev();
    if (!d) return hr;
    // An identical sampler the game already has comes back as the same object: already followed.
    IUnknown* had = nullptr;
    UINT size = sizeof(had);
    if (SUCCEEDED((*out)->GetPrivateData(kNoticeGuid, &size, &had)) && had) {
        had->Release();
        return hr;
    }
    Invoke<addon_event::init_sampler>(static_cast<device*>(d), convert_sampler_desc(*desc), sampler{reinterpret_cast<uintptr_t>(*out)});
    Attach(*out, &SamplerGone, nullptr);
    return hr;
}

void HookContext(ID3D11DeviceContext* c);

void NewDeferredContext(ID3D11DeviceContext* c) {
    HookContext(c);
    Context* w = CreateContextWrapper(c);
    if (!w) return;
    Invoke<addon_event::init_command_list>(static_cast<command_list*>(w));
    Attach(c, &ContextGone, nullptr);
}

HRESULT STDMETHODCALLTYPE HkCreateDeferred(ID3D11Device* dev, UINT flags, ID3D11DeviceContext** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateDeferred)>(dev, kDevCreateDeferredContext)(dev, flags, out);
    if (game && SUCCEEDED(hr) && out && *out) NewDeferredContext(*out);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateDeferred1(ID3D11Device1* dev, UINT flags, ID3D11DeviceContext1** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateDeferred1)>(dev, kDevCreateDeferredContext1)(dev, flags, out);
    if (game && SUCCEEDED(hr) && out && *out) NewDeferredContext(*out);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateDeferred2(ID3D11Device2* dev, UINT flags, ID3D11DeviceContext2** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateDeferred2)>(dev, kDevCreateDeferredContext2)(dev, flags, out);
    if (game && SUCCEEDED(hr) && out && *out) NewDeferredContext(*out);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateDeferred3(ID3D11Device3* dev, UINT flags, ID3D11DeviceContext3** out) {
    const bool game = GAME;
    const HRESULT hr = O<decltype(&HkCreateDeferred3)>(dev, kDevCreateDeferredContext3)(dev, flags, out);
    if (game && SUCCEEDED(hr) && out && *out) NewDeferredContext(*out);
    return hr;
}

// ---------------------------------------------------------------- context: bindings (events after the call)

using Ctx = ID3D11DeviceContext;
using Ctx1 = ID3D11DeviceContext1;

void PushViews(Context* w, shader_stage stage, UINT param, descriptor_type type, UINT first, UINT n, const void* objs) {
    if (!n || !objs) return;
    static_assert(sizeof(void*) == sizeof(uint64_t));
    Invoke<addon_event::push_descriptors>(static_cast<command_list*>(w), stage, pipeline_layout{0}, param,
                                          descriptor_table_update{{}, first, 0, n, type, objs});
}

void PushCbs(Context* w, shader_stage stage, UINT first, UINT n, ID3D11Buffer* const* bufs, const UINT* firstConst, const UINT* numConst) {
    if (!n || !bufs || !Has(addon_event::push_descriptors)) return;
    buffer_range r[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
    const UINT k = n < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT ? n : D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    for (UINT i = 0; i < k; ++i)
        r[i] = {Res(bufs[i]), firstConst ? static_cast<uint64_t>(firstConst[i]) * 16 : 0,
                numConst ? static_cast<uint64_t>(numConst[i]) * 16 : UINT64_MAX};
    Invoke<addon_event::push_descriptors>(static_cast<command_list*>(w), stage, pipeline_layout{0}, 2u,
                                          descriptor_table_update{{}, first, 0, k, descriptor_type::constant_buffer, r});
}

#define CTX_SRVS(Name, Slot, Stage)                                                                             \
    void STDMETHODCALLTYPE Hk##Name(Ctx* c, UINT first, UINT n, ID3D11ShaderResourceView* const* v) {           \
        O<decltype(&Hk##Name)>(c, Slot)(c, first, n, v);                                                         \
        if (Context* w = GameCtx(_ReturnAddress(), c))                                                          \
            PushViews(w, Stage, 1, descriptor_type::shader_resource_view, first, n, v);                         \
    }
CTX_SRVS(VSSetSrvs, kCtxVSSetShaderResources, shader_stage::vertex)
CTX_SRVS(PSSetSrvs, kCtxPSSetShaderResources, shader_stage::pixel)
CTX_SRVS(CSSetSrvs, kCtxCSSetShaderResources, shader_stage::compute)

#define CTX_SAMPLERS(Name, Slot, Stage)                                                                         \
    void STDMETHODCALLTYPE Hk##Name(Ctx* c, UINT first, UINT n, ID3D11SamplerState* const* s) {                 \
        O<decltype(&Hk##Name)>(c, Slot)(c, first, n, s);                                                         \
        if (Context* w = GameCtx(_ReturnAddress(), c)) PushViews(w, Stage, 0, descriptor_type::sampler, first, n, s); \
    }
CTX_SAMPLERS(VSSetSamplers, kCtxVSSetSamplers, shader_stage::vertex)
CTX_SAMPLERS(PSSetSamplers, kCtxPSSetSamplers, shader_stage::pixel)
CTX_SAMPLERS(CSSetSamplers, kCtxCSSetSamplers, shader_stage::compute)

#define CTX_CBS(Name, Slot, Stage)                                                                              \
    void STDMETHODCALLTYPE Hk##Name(Ctx* c, UINT first, UINT n, ID3D11Buffer* const* b) {                       \
        O<decltype(&Hk##Name)>(c, Slot)(c, first, n, b);                                                         \
        if (Context* w = GameCtx(_ReturnAddress(), c)) PushCbs(w, Stage, first, n, b, nullptr, nullptr);        \
    }
CTX_CBS(VSSetCbs, kCtxVSSetConstantBuffers, shader_stage::vertex)
CTX_CBS(PSSetCbs, kCtxPSSetConstantBuffers, shader_stage::pixel)
CTX_CBS(CSSetCbs, kCtxCSSetConstantBuffers, shader_stage::compute)

#define CTX_CBS1(Name, Slot, Stage)                                                                             \
    void STDMETHODCALLTYPE Hk##Name(Ctx1* c, UINT first, UINT n, ID3D11Buffer* const* b, const UINT* f, const UINT* k) { \
        O<decltype(&Hk##Name)>(c, Slot)(c, first, n, b, f, k);                                                   \
        if (Context* w = GameCtx(_ReturnAddress(), c)) PushCbs(w, Stage, first, n, b, f, k);                    \
    }
CTX_CBS1(VSSetCbs1, kCtxVSSetConstantBuffers1, shader_stage::vertex)
CTX_CBS1(PSSetCbs1, kCtxPSSetConstantBuffers1, shader_stage::pixel)
CTX_CBS1(CSSetCbs1, kCtxCSSetConstantBuffers1, shader_stage::compute)

#define CTX_SHADER(Name, Slot, Type, Stage)                                                                     \
    void STDMETHODCALLTYPE Hk##Name(Ctx* c, Type* s, ID3D11ClassInstance* const* ci, UINT nci) {                 \
        O<decltype(&Hk##Name)>(c, Slot)(c, s, ci, nci);                                                          \
        if (Context* w = GameCtx(_ReturnAddress(), c))                                                          \
            Invoke<addon_event::bind_pipeline>(static_cast<command_list*>(w), Stage, Pipe(s));                  \
    }
CTX_SHADER(VSSetShader, kCtxVSSetShader, ID3D11VertexShader, pipeline_stage::vertex_shader)
CTX_SHADER(PSSetShader, kCtxPSSetShader, ID3D11PixelShader, pipeline_stage::pixel_shader)
CTX_SHADER(CSSetShader, kCtxCSSetShader, ID3D11ComputeShader, pipeline_stage::compute_shader)

void STDMETHODCALLTYPE HkCSSetUavs(Ctx* c, UINT first, UINT n, ID3D11UnorderedAccessView* const* v, const UINT* counts) {
    O<decltype(&HkCSSetUavs)>(c, kCtxCSSetUnorderedAccessViews)(c, first, n, v, counts);
    if (Context* w = GameCtx(_ReturnAddress(), c)) PushViews(w, shader_stage::compute, 3, descriptor_type::unordered_access_view, first, n, v);
}

void STDMETHODCALLTYPE HkOMSetRts(Ctx* c, UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv) {
    O<decltype(&HkOMSetRts)>(c, kCtxOMSetRenderTargets)(c, n, rtvs, dsv);
    if (Context* w = GameCtx(_ReturnAddress(), c))
        Invoke<addon_event::bind_render_targets_and_depth_stencil>(static_cast<command_list*>(w), n,
                                                                   reinterpret_cast<const resource_view*>(rtvs), View(dsv));
}

void STDMETHODCALLTYPE HkOMSetRtsUavs(Ctx* c, UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv, UINT uavFirst,
                                      UINT nUav, ID3D11UnorderedAccessView* const* uavs, const UINT* counts) {
    O<decltype(&HkOMSetRtsUavs)>(c, kCtxOMSetRenderTargetsAndUnorderedAccessViews)(c, n, rtvs, dsv, uavFirst, nUav, uavs, counts);
    Context* w = GameCtx(_ReturnAddress(), c);
    if (!w) return;
    if (n != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
        Invoke<addon_event::bind_render_targets_and_depth_stencil>(static_cast<command_list*>(w), n,
                                                                   reinterpret_cast<const resource_view*>(rtvs), View(dsv));
    if (nUav != D3D11_KEEP_UNORDERED_ACCESS_VIEWS)
        PushViews(w, shader_stage::pixel, 3, descriptor_type::unordered_access_view, uavFirst, nUav, uavs);
}

void STDMETHODCALLTYPE HkRSSetViewports(Ctx* c, UINT n, const D3D11_VIEWPORT* vps) {
    O<decltype(&HkRSSetViewports)>(c, kCtxRSSetViewports)(c, n, vps);
    if (Context* w = GameCtx(_ReturnAddress(), c))
        Invoke<addon_event::bind_viewports>(static_cast<command_list*>(w), 0u, n, reinterpret_cast<const viewport*>(vps));
}

void STDMETHODCALLTYPE HkRSSetScissors(Ctx* c, UINT n, const D3D11_RECT* rects) {
    O<decltype(&HkRSSetScissors)>(c, kCtxRSSetScissorRects)(c, n, rects);
    if (Context* w = GameCtx(_ReturnAddress(), c))
        Invoke<addon_event::bind_scissor_rects>(static_cast<command_list*>(w), 0u, n, reinterpret_cast<const rect*>(rects));
}

// ---------------------------------------------------------------- context: work (events before the call)

// Diagnostics: draws by anyone, and where one not seen as the game's came from.
std::atomic<uint32_t> g_drawsAll{0}, g_drawsGameUnknownCtx{0};
std::atomic<void*> g_otherDrawCaller{nullptr};

void CountDraw(void* ret, Ctx* c) {
    if (!g_counting.load(std::memory_order_relaxed)) return;
    g_drawsAll.fetch_add(1, std::memory_order_relaxed);
    if (!FromGame(ret)) {
        void* none = nullptr;
        g_otherDrawCaller.compare_exchange_strong(none, ret);
    } else if (!ContextOf(c)) {
        g_drawsGameUnknownCtx.fetch_add(1, std::memory_order_relaxed);
    }
}

void STDMETHODCALLTYPE HkDraw(Ctx* c, UINT n, UINT start) {
    CountDraw(_ReturnAddress(), c);
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::draw>(static_cast<command_list*>(w), n, 1u, start, 0u)) return;
    O<decltype(&HkDraw)>(c, kCtxDraw)(c, n, start);
}

void STDMETHODCALLTYPE HkDrawInstanced(Ctx* c, UINT n, UINT inst, UINT start, UINT startInst) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::draw>(static_cast<command_list*>(w), n, inst, start, startInst)) return;
    O<decltype(&HkDrawInstanced)>(c, kCtxDrawInstanced)(c, n, inst, start, startInst);
}

void STDMETHODCALLTYPE HkDrawIndexed(Ctx* c, UINT n, UINT start, INT base) {
    CountDraw(_ReturnAddress(), c);
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::draw_indexed>(static_cast<command_list*>(w), n, 1u, start, static_cast<int32_t>(base), 0u)) return;
    O<decltype(&HkDrawIndexed)>(c, kCtxDrawIndexed)(c, n, start, base);
}

void STDMETHODCALLTYPE HkDrawIndexedInstanced(Ctx* c, UINT n, UINT inst, UINT start, INT base, UINT startInst) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::draw_indexed>(static_cast<command_list*>(w), n, inst, start, static_cast<int32_t>(base), startInst)) return;
    O<decltype(&HkDrawIndexedInstanced)>(c, kCtxDrawIndexedInstanced)(c, n, inst, start, base, startInst);
}

void STDMETHODCALLTYPE HkDrawIndexedIndirect(Ctx* c, ID3D11Buffer* b, UINT off) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::draw_or_dispatch_indirect>(static_cast<command_list*>(w), indirect_command::draw_indexed, Res(b),
                                                           static_cast<uint64_t>(off), 1u, 0u))
            return;
    O<decltype(&HkDrawIndexedIndirect)>(c, kCtxDrawIndexedInstancedIndirect)(c, b, off);
}

void STDMETHODCALLTYPE HkDrawIndirect(Ctx* c, ID3D11Buffer* b, UINT off) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::draw_or_dispatch_indirect>(static_cast<command_list*>(w), indirect_command::draw, Res(b),
                                                           static_cast<uint64_t>(off), 1u, 0u))
            return;
    O<decltype(&HkDrawIndirect)>(c, kCtxDrawInstancedIndirect)(c, b, off);
}

void STDMETHODCALLTYPE HkDispatch(Ctx* c, UINT x, UINT y, UINT z) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::dispatch>(static_cast<command_list*>(w), x, y, z)) return;
    O<decltype(&HkDispatch)>(c, kCtxDispatch)(c, x, y, z);
}

void STDMETHODCALLTYPE HkDispatchIndirect(Ctx* c, ID3D11Buffer* b, UINT off) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::draw_or_dispatch_indirect>(static_cast<command_list*>(w), indirect_command::dispatch, Res(b),
                                                           static_cast<uint64_t>(off), 1u, 0u))
            return;
    O<decltype(&HkDispatchIndirect)>(c, kCtxDispatchIndirect)(c, b, off);
}

bool IsBuffer(ID3D11Resource* r) {
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    if (r) r->GetType(&dim);
    return dim == D3D11_RESOURCE_DIMENSION_BUFFER;
}

// Texture copies only (buffer copies are ReShade's copy_buffer_region, which the add-on doesn't use).
bool CopyRegionEvent(Context* w, ID3D11Resource* dst, UINT dstSub, UINT x, UINT y, UINT z, ID3D11Resource* src, UINT srcSub,
                     const D3D11_BOX* box) {
    if (!Has(addon_event::copy_texture_region) || IsBuffer(dst)) return false;
    subresource_box db = {};
    const subresource_box* dstBox = nullptr;
    if (box) {
        db = {x, y, z, x + box->right - box->left, y + box->bottom - box->top, z + box->back - box->front};
        dstBox = &db;
    }
    return Invoke<addon_event::copy_texture_region>(static_cast<command_list*>(w), Res(src), srcSub,
                                                    reinterpret_cast<const subresource_box*>(box), Res(dst), dstSub, dstBox,
                                                    filter_mode::min_mag_mip_point);
}

void STDMETHODCALLTYPE HkCopyRegion(Ctx* c, ID3D11Resource* dst, UINT dstSub, UINT x, UINT y, UINT z, ID3D11Resource* src, UINT srcSub,
                                    const D3D11_BOX* box) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (CopyRegionEvent(w, dst, dstSub, x, y, z, src, srcSub, box)) return;
    O<decltype(&HkCopyRegion)>(c, kCtxCopySubresourceRegion)(c, dst, dstSub, x, y, z, src, srcSub, box);
}

void STDMETHODCALLTYPE HkCopyRegion1(Ctx1* c, ID3D11Resource* dst, UINT dstSub, UINT x, UINT y, UINT z, ID3D11Resource* src, UINT srcSub,
                                     const D3D11_BOX* box, UINT flags) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (CopyRegionEvent(w, dst, dstSub, x, y, z, src, srcSub, box)) return;
    O<decltype(&HkCopyRegion1)>(c, kCtxCopySubresourceRegion1)(c, dst, dstSub, x, y, z, src, srcSub, box, flags);
}

void STDMETHODCALLTYPE HkCopyResource(Ctx* c, ID3D11Resource* dst, ID3D11Resource* src) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::copy_resource>(static_cast<command_list*>(w), Res(src), Res(dst))) return;
    O<decltype(&HkCopyResource)>(c, kCtxCopyResource)(c, dst, src);
}

void STDMETHODCALLTYPE HkResolve(Ctx* c, ID3D11Resource* dst, UINT dstSub, ID3D11Resource* src, UINT srcSub, DXGI_FORMAT fmt) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::resolve_texture_region>(static_cast<command_list*>(w), Res(src), srcSub,
                                                        static_cast<const subresource_box*>(nullptr), Res(dst), dstSub, 0u, 0u, 0u,
                                                        convert_format(fmt)))
            return;
    O<decltype(&HkResolve)>(c, kCtxResolveSubresource)(c, dst, dstSub, src, srcSub, fmt);
}

void STDMETHODCALLTYPE HkClearRtv(Ctx* c, ID3D11RenderTargetView* rtv, const FLOAT color[4]) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (Invoke<addon_event::clear_render_target_view>(static_cast<command_list*>(w), View(rtv), color, 0u,
                                                          static_cast<const rect*>(nullptr)))
            return;
    O<decltype(&HkClearRtv)>(c, kCtxClearRenderTargetView)(c, rtv, color);
}

// ---------------------------------------------------------------- context: buffer contents

HRESULT STDMETHODCALLTYPE HkMap(Ctx* c, ID3D11Resource* r, UINT sub, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* out) {
    void* const ret = _ReturnAddress();
    const HRESULT hr = O<decltype(&HkMap)>(c, kCtxMap)(c, r, sub, type, flags, out);
    if (SUCCEEDED(hr) && Has(addon_event::map_buffer_region) && GameCtx(ret, c) && IsBuffer(r))
        if (Device* d = Dev())
            Invoke<addon_event::map_buffer_region>(static_cast<device*>(d), Res(r), uint64_t{0}, UINT64_MAX, convert_access_flags(type),
                                                   out ? &out->pData : static_cast<void**>(nullptr));
    return hr;
}

void STDMETHODCALLTYPE HkUnmap(Ctx* c, ID3D11Resource* r, UINT sub) {
    if (Has(addon_event::unmap_buffer_region) && GameCtx(_ReturnAddress(), c) && IsBuffer(r))
        if (Device* d = Dev()) Invoke<addon_event::unmap_buffer_region>(static_cast<device*>(d), Res(r));
    O<decltype(&HkUnmap)>(c, kCtxUnmap)(c, r, sub);
}

// Immediate context: ReShade's update_buffer_region (a device event); deferred: ..._command.
bool UpdateEvent(Context* w, ID3D11DeviceContext* c, ID3D11Resource* r, const D3D11_BOX* box, const void* data) {
    if (!IsBuffer(r)) return false;
    const uint64_t off = box ? box->left : 0, size = box ? box->right - box->left : UINT64_MAX;
    if (c->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        Device* d = Dev();
        return d && Invoke<addon_event::update_buffer_region>(static_cast<device*>(d), data, Res(r), off, size);
    }
    return Invoke<addon_event::update_buffer_region_command>(static_cast<command_list*>(w), data, Res(r), off, size);
}

void STDMETHODCALLTYPE HkUpdate(Ctx* c, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT row, UINT depth) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (UpdateEvent(w, c, r, box, data)) return;
    O<decltype(&HkUpdate)>(c, kCtxUpdateSubresource)(c, r, sub, box, data, row, depth);
}

void STDMETHODCALLTYPE HkUpdate1(Ctx1* c, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT row, UINT depth,
                                 UINT flags) {
    if (Context* w = GameCtx(_ReturnAddress(), c))
        if (UpdateEvent(w, c, r, box, data)) return;
    O<decltype(&HkUpdate1)>(c, kCtxUpdateSubresource1)(c, r, sub, box, data, row, depth, flags);
}

// ---------------------------------------------------------------- context: command lists

// ReShade reports an ID3D11CommandList as a command_list whose native object is the command list;
// the add-on only asks for that. A stand-in wrapper (never used to record) serves it.
void STDMETHODCALLTYPE HkExecute(Ctx* c, ID3D11CommandList* list, BOOL restore) {
    if (Context* w = GameCtx(_ReturnAddress(), c)) {
        Context secondary(Dev(), reinterpret_cast<ID3D11DeviceContext*>(list));
        Invoke<addon_event::execute_secondary_command_list>(static_cast<command_list*>(w), static_cast<command_list*>(&secondary));
    }
    O<decltype(&HkExecute)>(c, kCtxExecuteCommandList)(c, list, restore);
}

HRESULT STDMETHODCALLTYPE HkFinish(Ctx* c, BOOL restore, ID3D11CommandList** out) {
    void* const ret = _ReturnAddress();
    const HRESULT hr = O<decltype(&HkFinish)>(c, kCtxFinishCommandList)(c, restore, out);
    if (SUCCEEDED(hr) && out && *out)
        if (Context* w = GameCtx(ret, c)) {
            // As ReShade: (the new command list, the deferred context that recorded it).
            Context list(Dev(), reinterpret_cast<ID3D11DeviceContext*>(*out));
            Invoke<addon_event::execute_secondary_command_list>(static_cast<command_list*>(&list), static_cast<command_list*>(w));
        }
    return hr;
}

// ---------------------------------------------------------------- patching

const Hook kCtxHooks[] = {{kCtxVSSetConstantBuffers, P(&HkVSSetCbs)},
              {kCtxPSSetShaderResources, P(&HkPSSetSrvs)},
              {kCtxPSSetShader, P(&HkPSSetShader)},
              {kCtxPSSetSamplers, P(&HkPSSetSamplers)},
              {kCtxVSSetShader, P(&HkVSSetShader)},
              {kCtxDrawIndexed, P(&HkDrawIndexed)},
              {kCtxDraw, P(&HkDraw)},
              {kCtxMap, P(&HkMap)},
              {kCtxUnmap, P(&HkUnmap)},
              {kCtxPSSetConstantBuffers, P(&HkPSSetCbs)},
              {kCtxDrawIndexedInstanced, P(&HkDrawIndexedInstanced)},
              {kCtxDrawInstanced, P(&HkDrawInstanced)},
              {kCtxVSSetShaderResources, P(&HkVSSetSrvs)},
              {kCtxOMSetRenderTargets, P(&HkOMSetRts)},
              {kCtxOMSetRenderTargetsAndUnorderedAccessViews, P(&HkOMSetRtsUavs)},
              {kCtxDrawIndexedInstancedIndirect, P(&HkDrawIndexedIndirect)},
              {kCtxDrawInstancedIndirect, P(&HkDrawIndirect)},
              {kCtxDispatch, P(&HkDispatch)},
              {kCtxDispatchIndirect, P(&HkDispatchIndirect)},
              {kCtxRSSetViewports, P(&HkRSSetViewports)},
              {kCtxRSSetScissorRects, P(&HkRSSetScissors)},
              {kCtxCopySubresourceRegion, P(&HkCopyRegion)},
              {kCtxCopyResource, P(&HkCopyResource)},
              {kCtxUpdateSubresource, P(&HkUpdate)},
              {kCtxClearRenderTargetView, P(&HkClearRtv)},
              {kCtxResolveSubresource, P(&HkResolve)},
              {kCtxExecuteCommandList, P(&HkExecute)},
              {kCtxVSSetSamplers, P(&HkVSSetSamplers)},
              {kCtxCSSetShaderResources, P(&HkCSSetSrvs)},
              {kCtxCSSetUnorderedAccessViews, P(&HkCSSetUavs)},
              {kCtxCSSetShader, P(&HkCSSetShader)},
              {kCtxCSSetSamplers, P(&HkCSSetSamplers)},
              {kCtxCSSetConstantBuffers, P(&HkCSSetCbs)},
              {kCtxFinishCommandList, P(&HkFinish)}};
const Hook kCtx1Hooks[] = {{kCtxCopySubresourceRegion1, P(&HkCopyRegion1)},
                   {kCtxUpdateSubresource1, P(&HkUpdate1)},
                   {kCtxVSSetConstantBuffers1, P(&HkVSSetCbs1)},
                   {kCtxPSSetConstantBuffers1, P(&HkPSSetCbs1)},
                   {kCtxCSSetConstantBuffers1, P(&HkCSSetCbs1)}};

// Points context <c> (whose own function table is at c + 8) at a table of rdx's (see "contexts
// with their own function table" above).
bool InlineContext(ID3D11DeviceContext* c, bool has1) {
    void** live = *reinterpret_cast<void***>(c);
    if (!g_thunks) {
        g_thunks = static_cast<uint8_t*>(VirtualAlloc(nullptr, kInlineSlots * 8, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!g_thunks) return false;
        for (int i = 0; i < kInlineSlots; ++i) {
            uint8_t* t = g_thunks + i * 8;
            const int32_t disp = 8 + i * 8;  // jmp qword ptr [rcx + 8 + i*8]: the live entry
            t[0] = 0xFF, t[1] = 0xA1;
            memcpy(t + 2, &disp, 4);
            t[6] = 0xCC, t[7] = 0xCC;
        }
        DWORD old;
        VirtualProtect(g_thunks, kInlineSlots * 8, PAGE_EXECUTE_READ, &old);
        FlushInstructionCache(GetCurrentProcess(), g_thunks, kInlineSlots * 8);
    }
    void** mem = static_cast<void**>(VirtualAlloc(nullptr, (kInlineSlots + 2) * sizeof(void*), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!mem) return false;
    void** table = mem + 2;
    table[-2] = live;
    table[-1] = live[-1];
    for (int i = 0; i < kInlineSlots; ++i) table[i] = g_thunks + i * 8;
    for (const Hook& h : kCtxHooks) table[g_slot[h.slot]] = h.fn;
    if (has1)
        for (const Hook& h : kCtx1Hooks) table[g_slot[h.slot]] = h.fn;
    for (auto& t : g_inlineTables) {
        void** expected = nullptr;
        if (t.compare_exchange_strong(expected, table)) {
            *reinterpret_cast<void***>(c) = table;  // before the game gets the context (or on its thread)
            return true;
        }
    }
    Log("too many contexts with their own function table");
    VirtualFree(mem, 0, MEM_RELEASE);
    return false;
}

void HookContext(ID3D11DeviceContext* c) {
    void** vt = *reinterpret_cast<void***>(c);
    if (IsInlineTable(vt)) return;
    ID3D11DeviceContext1* c1 = nullptr;
    const bool has1 = SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&c1)));
    if (c1) c1->Release();
    if (reinterpret_cast<uint8_t*>(vt) == reinterpret_cast<uint8_t*>(c) + 8 && (!c1 || static_cast<void*>(c1) == static_cast<void*>(c))) {
        static std::atomic<int> logged{0};
        if (InlineContext(c, has1)) {
            if (logged++ < 4) Log("context %p: own function table (D3D11's): rdx's table put in front of it", static_cast<void*>(c));
            return;
        }
        Log("context %p: own function table, but rdx's couldn't be set up: hooking it in place", static_cast<void*>(c));
    }
    Patch(c, {{kCtxVSSetConstantBuffers, P(&HkVSSetCbs)},
              {kCtxPSSetShaderResources, P(&HkPSSetSrvs)},
              {kCtxPSSetShader, P(&HkPSSetShader)},
              {kCtxPSSetSamplers, P(&HkPSSetSamplers)},
              {kCtxVSSetShader, P(&HkVSSetShader)},
              {kCtxDrawIndexed, P(&HkDrawIndexed)},
              {kCtxDraw, P(&HkDraw)},
              {kCtxMap, P(&HkMap)},
              {kCtxUnmap, P(&HkUnmap)},
              {kCtxPSSetConstantBuffers, P(&HkPSSetCbs)},
              {kCtxDrawIndexedInstanced, P(&HkDrawIndexedInstanced)},
              {kCtxDrawInstanced, P(&HkDrawInstanced)},
              {kCtxVSSetShaderResources, P(&HkVSSetSrvs)},
              {kCtxOMSetRenderTargets, P(&HkOMSetRts)},
              {kCtxOMSetRenderTargetsAndUnorderedAccessViews, P(&HkOMSetRtsUavs)},
              {kCtxDrawIndexedInstancedIndirect, P(&HkDrawIndexedIndirect)},
              {kCtxDrawInstancedIndirect, P(&HkDrawIndirect)},
              {kCtxDispatch, P(&HkDispatch)},
              {kCtxDispatchIndirect, P(&HkDispatchIndirect)},
              {kCtxRSSetViewports, P(&HkRSSetViewports)},
              {kCtxRSSetScissorRects, P(&HkRSSetScissors)},
              {kCtxCopySubresourceRegion, P(&HkCopyRegion)},
              {kCtxCopyResource, P(&HkCopyResource)},
              {kCtxUpdateSubresource, P(&HkUpdate)},
              {kCtxClearRenderTargetView, P(&HkClearRtv)},
              {kCtxResolveSubresource, P(&HkResolve)},
              {kCtxExecuteCommandList, P(&HkExecute)},
              {kCtxVSSetSamplers, P(&HkVSSetSamplers)},
              {kCtxCSSetShaderResources, P(&HkCSSetSrvs)},
              {kCtxCSSetUnorderedAccessViews, P(&HkCSSetUavs)},
              {kCtxCSSetShader, P(&HkCSSetShader)},
              {kCtxCSSetSamplers, P(&HkCSSetSamplers)},
              {kCtxCSSetConstantBuffers, P(&HkCSSetCbs)},
              {kCtxFinishCommandList, P(&HkFinish)}});
    if (c1) {
        Patch(c1, {{kCtxCopySubresourceRegion1, P(&HkCopyRegion1)},
                   {kCtxUpdateSubresource1, P(&HkUpdate1)},
                   {kCtxVSSetConstantBuffers1, P(&HkVSSetCbs1)},
                   {kCtxPSSetConstantBuffers1, P(&HkPSSetCbs1)},
                   {kCtxCSSetConstantBuffers1, P(&HkCSSetCbs1)}});
        if (static_cast<void*>(c1) != static_cast<void*>(c)) Log("context: ID3D11DeviceContext1 is a separate object (hooked too)");
    }
}

void HookDevice(ID3D11Device* d) {
    Patch(d, {{kDevCreateBuffer, P(&HkCreateBuffer)},
              {kDevCreateTexture1D, P(&HkCreateTexture1D)},
              {kDevCreateTexture2D, P(&HkCreateTexture2D)},
              {kDevCreateTexture3D, P(&HkCreateTexture3D)},
              {kDevCreateShaderResourceView, P(&HkCreateSrv)},
              {kDevCreateUnorderedAccessView, P(&HkCreateUav)},
              {kDevCreateRenderTargetView, P(&HkCreateRtv)},
              {kDevCreateDepthStencilView, P(&HkCreateDsv)},
              {kDevCreateVertexShader, P(&HkCreateVs)},
              {kDevCreatePixelShader, P(&HkCreatePs)},
              {kDevCreateComputeShader, P(&HkCreateCs)},
              {kDevCreateSamplerState, P(&HkCreateSampler)},
              {kDevCreateDeferredContext, P(&HkCreateDeferred)}});
    ID3D11Device1* d1 = nullptr;
    if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&d1)))) {
        Patch(d1, {{kDevCreateDeferredContext1, P(&HkCreateDeferred1)}});
        d1->Release();
    }
    ID3D11Device2* d2 = nullptr;
    if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&d2)))) {
        Patch(d2, {{kDevCreateDeferredContext2, P(&HkCreateDeferred2)}});
        d2->Release();
    }
    ID3D11Device3* d3 = nullptr;
    if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&d3)))) {
        Patch(d3, {{kDevCreateTexture2D1, P(&HkCreateTexture2D1)},
                   {kDevCreateTexture3D1, P(&HkCreateTexture3D1)},
                   {kDevCreateShaderResourceView1, P(&HkCreateSrv1)},
                   {kDevCreateUnorderedAccessView1, P(&HkCreateUav1)},
                   {kDevCreateRenderTargetView1, P(&HkCreateRtv1)},
                   {kDevCreateDeferredContext3, P(&HkCreateDeferred3)}});
        d3->Release();
    }
}

// The module an address is in (nullptr: none).
HMODULE ModuleAt(const void* p) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(p), &m);
    return m;
}

const char* ModuleName(const void* p, char (&buf)[MAX_PATH]) {
    strcpy(buf, "?");
    if (HMODULE m = ModuleAt(p)) GetModuleFileNameA(m, buf, MAX_PATH);
    const char* s = strrchr(buf, '\\');
    return s ? s + 1 : buf;
}

// ---------------------------------------------------------------- swapchain (the system DXGI factory's creation)

void NewSwapchain(IUnknown* obj, IUnknown* dev, HWND wnd) {
    IDXGISwapChain* sc = nullptr;
    if (!obj || FAILED(obj->QueryInterface(IID_PPV_ARGS(&sc)))) return;
    sc->Release();
    ID3D11Device* d = nullptr;
    if (!dev || FAILED(dev->QueryInterface(IID_PPV_ARGS(&d)))) return;  // not a D3D11 one
    d->Release();
    // REFramework's own test swapchain (on the desktop window) isn't the game's: only windows of this process.
    DWORD pid = 0;
    if (!wnd || !GetWindowThreadProcessId(wnd, &pid) || pid != GetCurrentProcessId()) return;
    if (!GameDevice()) return;
    SetSwapchain(sc, wnd);
    IDXGIObject* o = sc;
    Attach(o, &SwapchainGone, nullptr);
    DXGI_SWAP_CHAIN_DESC desc = {};
    sc->GetDesc(&desc);
    char vt[MAX_PATH];
    Log("game's swapchain %p: %ux%u format %u, %u buffers, swap effect %u (vtable in %s)", static_cast<void*>(sc), desc.BufferDesc.Width,
        desc.BufferDesc.Height, desc.BufferDesc.Format, desc.BufferCount, desc.SwapEffect, ModuleName(*reinterpret_cast<void**>(sc), vt));
}

thread_local int t_scDepth = 0;  // ReShade's factory calls the system one: only the outermost call counts

HRESULT STDMETHODCALLTYPE HkCreateSwapChain(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** out) {
    auto orig = O<decltype(&HkCreateSwapChain)>(f, kFactoryCreateSwapChain);
    ++t_scDepth;
    const HRESULT hr = orig(f, dev, desc, out);
    --t_scDepth;
    if (t_scDepth == 0 && SUCCEEDED(hr) && out && *out) NewSwapchain(*out, dev, desc ? desc->OutputWindow : nullptr);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkCreateForHwnd(IDXGIFactory2* f, IUnknown* dev, HWND wnd, const DXGI_SWAP_CHAIN_DESC1* desc,
                                          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs, IDXGIOutput* output, IDXGISwapChain1** out) {
    auto orig = O<decltype(&HkCreateForHwnd)>(f, kFactoryCreateSwapChainForHwnd);
    ++t_scDepth;
    const HRESULT hr = orig(f, dev, wnd, desc, fs, output, out);
    --t_scDepth;
    if (t_scDepth == 0 && SUCCEEDED(hr) && out && *out) NewSwapchain(*out, dev, wnd);
    return hr;
}

// The system DXGI factory's swapchain creation, hooked once (all its factories share the class).
std::once_flag g_factoryOnce;
void HookSystemFactory() {
    std::call_once(g_factoryOnce, [] {
        wchar_t sys[MAX_PATH] = {};
        GetSystemDirectoryW(sys, MAX_PATH);
        HMODULE dxgi = LoadLibraryW((std::wstring(sys) + L"\\dxgi.dll").c_str());
        using Fn = HRESULT(WINAPI*)(REFIID, void**);
        Fn create = dxgi ? reinterpret_cast<Fn>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
        IDXGIFactory2* f = nullptr;
        if (!create || FAILED(create(IID_PPV_ARGS(&f)))) {
            Log("couldn't create a DXGI factory: the swapchain isn't followed");
            return;
        }
        Patch(f, {{kFactoryCreateSwapChain, P(&HkCreateSwapChain)}, {kFactoryCreateSwapChainForHwnd, P(&HkCreateForHwnd)}});
        f->Release();
        Log("DXGI swapchain creation hooked");
    });
}

// ---------------------------------------------------------------- the game's device

void NewGameDevice(ID3D11Device* d, void* caller) {
    if (GameDevice()) {
        if (GameDevice()->d3d() != d) Log("the game created a second D3D11 device (not followed)");
        return;
    }
    HookDevice(d);
    Device* w = CreateDeviceWrapper(d);
    ID3D11DeviceContext* imm = nullptr;
    d->GetImmediateContext(&imm);
    Context* immW = nullptr;
    if (imm) {
        HookContext(imm);
        immW = CreateContextWrapper(imm);
        imm->Release();  // the device keeps it
    }
    Attach(d, &DeviceGone, nullptr);
    char by[MAX_PATH], vt[MAX_PATH];
    Log("game's D3D11 device %p (created by %s, vtable in %s), feature level %x, immediate context %p", static_cast<void*>(d),
        ModuleName(caller, by), ModuleName(*reinterpret_cast<void**>(d), vt), d->GetFeatureLevel(), static_cast<void*>(imm));
    Invoke<addon_event::init_device>(static_cast<device*>(w));
    if (immW) {
        Invoke<addon_event::init_command_list>(static_cast<command_list*>(immW));
        if (Queue* q = GameQueue()) Invoke<addon_event::init_command_queue>(static_cast<command_queue*>(q));
    }
    HookSystemFactory();
}

using CreateDeviceFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**,
                                        D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using CreateDeviceAndSwapChainFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
                                                    const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*,
                                                    ID3D11DeviceContext**);
CreateDeviceFn g_realCreateDevice = nullptr;
CreateDeviceAndSwapChainFn g_realCreateDeviceAndSwapChain = nullptr;

HRESULT WINAPI HkD3D11CreateDevice(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* levels,
                                   UINT nLevels, UINT sdk, ID3D11Device** dev, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** ctx) {
    void* const caller = _ReturnAddress();
    HookSystemFactory();  // before the game makes its swapchain
    const HRESULT hr = g_realCreateDevice(adapter, type, sw, flags, levels, nLevels, sdk, dev, level, ctx);
    static std::atomic<int> n{0};
    if (n++ < 8) Log("D3D11CreateDevice (flags %x, %s) -> 0x%08lx", flags, dev ? "device" : "support check", static_cast<unsigned long>(hr));
    if (SUCCEEDED(hr) && dev && *dev) NewGameDevice(*dev, caller);
    return hr;
}

HRESULT WINAPI HkD3D11CreateDeviceAndSwapChain(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE sw, UINT flags,
                                               const D3D_FEATURE_LEVEL* levels, UINT nLevels, UINT sdk, const DXGI_SWAP_CHAIN_DESC* scDesc,
                                               IDXGISwapChain** sc, ID3D11Device** dev, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** ctx) {
    void* const caller = _ReturnAddress();
    HookSystemFactory();
    const HRESULT hr = g_realCreateDeviceAndSwapChain(adapter, type, sw, flags, levels, nLevels, sdk, scDesc, sc, dev, level, ctx);
    Log("D3D11CreateDeviceAndSwapChain (flags %x) -> 0x%08lx", flags, static_cast<unsigned long>(hr));
    if (SUCCEEDED(hr) && dev && *dev) {
        NewGameDevice(*dev, caller);
        if (sc && *sc && !GameSwapchain()) NewSwapchain(*sc, *dev, scDesc ? scDesc->OutputWindow : nullptr);
    }
    return hr;
}

// The game's import table entry for <dll>!<fn> (by name), or nullptr.
void** FindImport(const char* dll, const char* fn) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<const char*>(base + imp->Name), dll) || !imp->OriginalFirstThunk) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
        auto* funcs = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++funcs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (!strcmp(reinterpret_cast<const char*>(ibn->Name), fn)) return reinterpret_cast<void**>(&funcs->u1.Function);
        }
    }
    return nullptr;
}

bool PatchImport(const char* dll, const char* fn, void* hook, void** orig) {
    void** slot = FindImport(dll, fn);
    if (!slot) return false;
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *orig = *slot;
    *slot = hook;
    VirtualProtect(slot, sizeof(void*), old, &old);
    return true;
}

}  // namespace

void InstallEarly(HMODULE) {
    RdxFillSlots(g_slot);
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    g_exeBase = reinterpret_cast<uintptr_t>(base);
    g_exeEnd = g_exeBase + nt->OptionalHeader.SizeOfImage;

    void* orig = nullptr;
    const bool cd = PatchImport("d3d11.dll", "D3D11CreateDevice", reinterpret_cast<void*>(&HkD3D11CreateDevice), &orig);
    if (cd) g_realCreateDevice = reinterpret_cast<CreateDeviceFn>(orig);
    const bool cds = PatchImport("d3d11.dll", "D3D11CreateDeviceAndSwapChain", reinterpret_cast<void*>(&HkD3D11CreateDeviceAndSwapChain), &orig);
    if (cds) g_realCreateDeviceAndSwapChain = reinterpret_cast<CreateDeviceAndSwapChainFn>(orig);
    char m1[MAX_PATH] = "-";
    if (cd) ModuleName(reinterpret_cast<void*>(g_realCreateDevice), m1);
    Log("hooks installed: the game's D3D11CreateDevice import %s (now leads to %s), D3D11CreateDeviceAndSwapChain %s",
        cd ? "hooked" : "NOT FOUND", m1, cds ? "hooked" : "not imported");
    Log("context slots: DrawIndexed %d, Draw %d, Map %d, DrawIndexedInstanced %d, Dispatch %d, PSSetShader %d", g_slot[kCtxDrawIndexed],
        g_slot[kCtxDraw], g_slot[kCtxMap], g_slot[kCtxDrawIndexedInstanced], g_slot[kCtxDispatch], g_slot[kCtxPSSetShader]);
}

namespace {

bool KnownVt(void** vt) {
    if (IsInlineTable(vt)) return true;
    for (VtEntry& e : g_vts) {
        void** v = e.vt.load(std::memory_order_acquire);
        if (v == vt) return true;
        if (!v) break;
    }
    return false;
}

// Each present: a context now on a vtable not hooked (D3D11 can change a context's vtable after
// it's made) gets hooked there too; a Draw slot that no longer leads to us is logged (once each).
void CheckContexts(bool report) {
    ID3D11DeviceContext* ctxs[64];
    const int n = ListContexts(ctxs, 64);
    static std::vector<void*> loggedSlots;
    for (int i = 0; i < n; ++i) {
        ID3D11DeviceContext* c = ctxs[i];
        void** vt = *reinterpret_cast<void***>(c);
        if (!KnownVt(vt)) {
            char m[MAX_PATH];
            Log("context %p (%s) is now on another vtable (in %s): hooked there too", static_cast<void*>(c),
                c->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? "immediate" : "deferred", ModuleName(vt[0], m));
            HookContext(c);
        }
        void* draw = vt[g_slot[kCtxDraw]];
        if (draw != P(&HkDraw) && std::find(loggedSlots.begin(), loggedSlots.end(), static_cast<void*>(vt)) == loggedSlots.end()) {
            loggedSlots.push_back(vt);
            char m[MAX_PATH];
            Log("context %p: its Draw slot leads to %s, not rdx", static_cast<void*>(c), ModuleName(draw, m));
        }
        if (report) {
            char m[MAX_PATH], m2[MAX_PATH];
            Log("  context %p %s: vtable %p (%s), Draw -> %s, DrawIndexedInstanced -> %s", static_cast<void*>(c),
                c->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? "immediate" : "deferred", static_cast<void*>(vt), ModuleName(vt[0], m),
                ModuleName(draw, m2), ModuleName(vt[g_slot[kCtxDrawIndexedInstanced]], m));
            if (IsInlineTable(vt)) Log("    D3D11's live table %p: Draw -> %s", vt[-2], ModuleName(static_cast<void**>(vt[-2])[g_slot[kCtxDraw]], m));
        }
    }
}

}  // namespace

// REFramework's present callback (refplugin.cpp): the game's present.
void RefwPresent() {
    Swapchain* sc = GameSwapchain();
    Queue* q = GameQueue();
    if (!sc || !q) {
        static std::atomic<int> n{0};
        if (n++ < 4) Log("present without %s", !sc ? "a known swapchain" : "the game's device");
        return;
    }
    static uint32_t frames = 0;
    ++frames;
    const bool report = frames == 300 || frames == 1800;
    CheckContexts(report && frames <= 300);
    if (report) {
        auto f = [](addon_event e) { return g_fired[static_cast<int>(e)].load(); };
        char other[MAX_PATH] = "-";
        if (void* p = g_otherDrawCaller.load()) ModuleName(p, other);
        Log("frame %u: draws %u by anyone (game's on unknown contexts %u, a non-game caller: %s); events: draw %u, draw_indexed %u, "
            "dispatch %u, bind_pipeline %u, push_descriptors %u, render targets %u, init_pipeline %u, init_resource %u, "
            "init_resource_view %u, init_sampler %u, map %u, unmap %u, update %u/%u, contexts: secondary %u",
            frames, g_drawsAll.load(), g_drawsGameUnknownCtx.load(), other, f(addon_event::draw), f(addon_event::draw_indexed),
            f(addon_event::dispatch), f(addon_event::bind_pipeline), f(addon_event::push_descriptors),
            f(addon_event::bind_render_targets_and_depth_stencil), f(addon_event::init_pipeline), f(addon_event::init_resource),
            f(addon_event::init_resource_view), f(addon_event::init_sampler), f(addon_event::map_buffer_region),
            f(addon_event::unmap_buffer_region), f(addon_event::update_buffer_region), f(addon_event::update_buffer_region_command),
            f(addon_event::execute_secondary_command_list));
        if (frames == 1800) g_counting.store(false);
    }
    Invoke<addon_event::present>(static_cast<command_queue*>(q), static_cast<swapchain*>(sc), static_cast<const rect*>(nullptr),
                                 static_cast<const rect*>(nullptr), 0u, static_cast<const rect*>(nullptr));
}

}  // namespace rdx

// For main.cpp and refplugin.cpp (which don't include rdx.hpp).
reshade::api::device* rdx_GameDevice() { return rdx::GameDevice(); }
void rdx_InstallEarly(HMODULE self) { rdx::InstallEarly(self); }
void rdx_RefwPresent() { rdx::RefwPresent(); }
void rdx_RefwDeviceReset() {}  // nothing to tear down: the add-on holds no back-buffer references
void rdx_RefwCallbacks(bool present, bool reset) {
    rdx::Log("REFramework's present callback %s, device reset %s", present ? "registered" : "FAILED", reset ? "registered" : "FAILED");
}
