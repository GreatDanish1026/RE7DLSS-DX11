// RE7DLSS-DX11: DLSS or FSR in place of the TAA of Resident Evil 7's DirectX 11 build (Steam beta
// branch dx11_non-rt), upscaler.cpp. Since 2.0 a REFramework plugin (reframework\plugins\RE7DLSS-DX11.dll)
// with its own D3D11 hook layer (src/rdx) in place of ReShade. This file: the game's state the
// add-on follows (resources, shaders, bindings, constant buffers), logging, crashes, and the frame
// capture tool that found the passes (docs/FINDINGS.md).
//
// Frame capture (overlay button, or F10 with RE7DLSS-DX11.ini [RE7DLSS-DX11] CaptureHotkey=1) records
// two frames to RE7DLSS-DX11-frame-N.txt next to re7.exe:
//   - every compute dispatch and every full-screen draw (up to 4 vertices / 6 indices, one
//     instance), with a stable id of its shaders (FNV-1a of the bytecode), the viewport, render
//     targets, and the textures, UAVs and constant buffers bound in the registers its shader
//     declares;
//   - other draws only as a count between those passes, plus copies, resolves and which device
//     context recorded them (deferred contexts' work appears where the immediate context runs it).
// D3D11 keeps bindings until they're changed, so they're tracked all the time, not only while
// recording. Shaders listed in RE7DLSS-DX11.ini [RE7DLSS-DX11] DumpShaders=ps1234abcd,cs... also get
// their bytecode saved and their constant buffers dumped (from the CPU's last write to them).

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common.hpp"
#include "version.h"

// The rdx hook layer (src/rdx), in place of ReShade since 2.0.
reshade::api::device* rdx_GameDevice();
void rdx_InstallEarly(HMODULE self);
extern bool rdx_Blocked;  // 1.x still installed (rdx_overlay.cpp shows why nothing runs)

extern "C" __declspec(dllexport) const char* NAME = RD_PRODUCT;
extern "C" __declspec(dllexport) const char* DESCRIPTION = "DLSS in place of " RD_GAME "'s TAA (in development).";

namespace {

using namespace reshade::api;

constexpr int kCaptureHotkey = VK_F10;
constexpr int kCaptureFrames = 2;

// ---------------------------------------------------------------- logging

std::mutex g_logMutex;
FILE* g_log = nullptr;
ULONGLONG g_loadTick = 0;
std::wstring g_exeDir;

void LogV(const char* fmt, va_list ap) {
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02u:%02u:%02u.%03u [+%5.1f s] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
            (GetTickCount64() - g_loadTick) / 1000.0, buf);
    fflush(g_log);
}

void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(fmt, ap);
    va_end(ap);
}

void OpenLog() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    g_exeDir.assign(path, n);
    g_exeDir.resize(g_exeDir.find_last_of(L"\\/") + 1);
    g_log = _wfopen((g_exeDir + L"" RD_PRODUCT ".log").c_str(), L"w");
    Log(RD_PRODUCT " " RD_VERSION " loaded");
}

std::string Format(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return buf;
}

// ---------------------------------------------------------------- crash catcher
//
// Faults with this add-on on the stack: logged (module + offset and a stack, first three) and
// <product>-crash.dmp written next to the exe. Since 2.0.2 also faults elsewhere (each place once,
// may be handled) and, through the unhandled-exception filter, the crash that ends the game
// (as the D3D12 mods' 2.0.2).

HMODULE g_self = nullptr;
void* g_veh = nullptr;
std::atomic<int> g_faults{0};

std::string ModuleOffset(const void* addr) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(addr), &m) || !m) {
        char b[32];
        snprintf(b, sizeof(b), "%p", addr);
        return b;
    }
    char name[MAX_PATH] = {};
    GetModuleFileNameA(m, name, MAX_PATH);
    const char* base = strrchr(name, '\\');
    char b[MAX_PATH + 32];
    snprintf(b, sizeof(b), "%s+0x%llx", base ? base + 1 : name,
             static_cast<unsigned long long>(reinterpret_cast<const uint8_t*>(addr) - reinterpret_cast<const uint8_t*>(m)));
    return b;
}

typedef BOOL(WINAPI* MiniDumpWriteDumpFn)(HANDLE, DWORD, HANDLE, int, void*, void*, void*);

// MINIDUMP_EXCEPTION_INFORMATION, which dbghelp declares with 4-byte packing (before 2.0.2 this
// was declared with default packing: the pointer sat at the wrong offset and every dump was empty).
#pragma pack(push, 4)
struct DumpExceptionInfo {
    DWORD ThreadId;
    EXCEPTION_POINTERS* ExceptionPointers;
    BOOL ClientPointers;
};
#pragma pack(pop)
static_assert(sizeof(DumpExceptionInfo) == 16, "MINIDUMP_EXCEPTION_INFORMATION layout");

#define RD_WIDE2(x) L##x
#define RD_WIDE(x) RD_WIDE2(x)

bool IsFatalCode(DWORD code) {
    return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_STACK_OVERFLOW ||
           code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_PRIV_INSTRUCTION || code == EXCEPTION_IN_PAGE_ERROR ||
           code == 0xC0000409 /* fail fast */ || code == 0xC0000374 /* heap corruption */;
}

void LogFault(const char* what, EXCEPTION_POINTERS* e, void* const* frames, USHORT count) {
    Log("%s 0x%08lx at %s (thread %lu), info %llx %llx", what, e->ExceptionRecord->ExceptionCode,
        ModuleOffset(e->ExceptionRecord->ExceptionAddress).c_str(), GetCurrentThreadId(),
        static_cast<unsigned long long>(e->ExceptionRecord->ExceptionInformation[0]),
        static_cast<unsigned long long>(e->ExceptionRecord->ExceptionInformation[1]));
    // The stack from the faulting frame on (the frames before it are this handler and ntdll's
    // exception dispatch).
    USHORT first = 0;
    for (USHORT i = 0; i < count; ++i)
        if (frames[i] == e->ExceptionRecord->ExceptionAddress) {
            first = i;
            break;
        }
    for (USHORT i = first; i < count; ++i) Log("  stack %2u: %s", i - first, ModuleOffset(frames[i]).c_str());
}

std::atomic<bool> g_dumped{false};

void WriteDump(EXCEPTION_POINTERS* e) {
    if (g_dumped.exchange(true)) return;
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);  // Windows' dbghelp, not an older copy something else ships
    HMODULE dbghelp = LoadLibraryW((std::wstring(sys) + L"\\dbghelp.dll").c_str());
    if (!dbghelp) dbghelp = LoadLibraryW(L"dbghelp.dll");
    auto write = dbghelp ? reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump")) : nullptr;
    if (!write) {
        Log("crash dump not written: dbghelp.dll unavailable");
        return;
    }
    const std::wstring path = g_exeDir + RD_WIDE(RD_PRODUCT) L"-crash.dmp";
    DumpExceptionInfo info = {GetCurrentThreadId(), e, FALSE};
    // MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo, then plain MiniDumpNormal.
    for (const int flags : {0x40 | 0x1000, 0}) {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            Log("crash dump not written: couldn't create the file (%lu)", GetLastError());
            g_dumped = false;
            return;
        }
        const BOOL ok = write(GetCurrentProcess(), GetCurrentProcessId(), f, flags, &info, nullptr, nullptr);
        const DWORD err = ok ? 0 : GetLastError();
        LARGE_INTEGER size = {};
        GetFileSizeEx(f, &size);
        CloseHandle(f);
        if (ok && size.QuadPart > 0) {
            Log("wrote " RD_PRODUCT "-crash.dmp (%lld KB)", size.QuadPart / 1024);
            return;
        }
        Log("crash dump attempt failed (flags 0x%x, error 0x%08lx)", flags, err);
    }
    g_dumped = false;  // the last-chance filter may try again
}

LONG CALLBACK OnException(EXCEPTION_POINTERS* e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (!IsFatalCode(code)) return EXCEPTION_CONTINUE_SEARCH;
    void* frames[32];
    const USHORT count = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    bool ours = false;  // this add-on on the stack (frame 0 is this handler, so it's skipped)
    for (USHORT i = 1; i < count && !ours; ++i) {
        HMODULE m = nullptr;
        ours = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  static_cast<LPCWSTR>(frames[i]), &m) && m == g_self;
    }
    if (ours) {
        const int n = ++g_faults;
        if (n > 3) return EXCEPTION_CONTINUE_SEARCH;
        LogFault("EXCEPTION", e, frames, count);
        if (n == 1) WriteDump(e);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // 2.0.2: faults elsewhere too (the game, its driver, other mods), each place once, with a short
    // stack. Seen before any handler runs, so some are handled (REFramework's at startup): the
    // last one before the log ends is the one that ended the game. The unhandled filter below
    // confirms it and writes the dump.
    static std::mutex m;
    static std::vector<void*> seen;
    {
        std::lock_guard<std::mutex> lock(m);
        void* at = e->ExceptionRecord->ExceptionAddress;
        if (seen.size() >= 24 || std::find(seen.begin(), seen.end(), at) != seen.end()) return EXCEPTION_CONTINUE_SEARCH;
        seen.push_back(at);
    }
    LogFault("fault outside " RD_PRODUCT " (may be handled)", e, frames, count < 16 ? count : 16);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Last chance: nothing handled it, the game is ending. Logs it, writes the dump, then hands it to
// the filter that was there before (REFramework's or the game's crash reporter). Installed at
// load and again when REFramework starts the plugin, since others may install their own later.
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;

LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* e) {
    void* frames[32];
    const USHORT count = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    LogFault("UNHANDLED (the game ends)", e, frames, count);
    WriteDump(e);
    return g_prevFilter ? g_prevFilter(e) : EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void rd_InstallCrashFilter() {
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(&OnUnhandled);
    if (prev != &OnUnhandled) g_prevFilter = prev;
}

namespace {

// ---------------------------------------------------------------- shader ids
//
// D3D11 shaders are separate objects (ReShade reports each as a pipeline with one shader); a hash
// of the bytecode names them the same way every run.

struct Decl {
    char cls;  // 't', 'u', 'b' or 's'
    uint32_t lo, hi;
};

struct ShaderInfo {
    char kind = 0;  // 'v', 'p', 'c' or 0
    uint32_t id = 0;
};

std::mutex g_pipeMutex;
std::unordered_map<uint64_t, ShaderInfo> g_shaders;              // shader object -> id
std::unordered_map<uint32_t, std::vector<Decl>> g_decls;         // id -> registers it declares
size_t g_counts[3] = {};                                          // vertex, pixel, compute shaders seen
std::unordered_set<uint32_t> g_dumpPs, g_dumpCs, g_dumpVs;        // <product>.ini DumpShaders

uint32_t Fnv(const void* data, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

// The registers an SM 5.0 shader declares (DXBC RDEF part).
std::vector<Decl> ParseDecls(const uint8_t* p, size_t n) {
    std::vector<Decl> out;
    auto u32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        if (off + 4 <= n) memcpy(&v, p + off, 4);
        return v;
    };
    if (n < 32 || memcmp(p, "DXBC", 4) != 0) return out;
    const uint32_t parts = u32(28);
    for (uint32_t i = 0; i < parts && 32 + i * 4 + 4 <= n; ++i) {
        const size_t part = u32(32 + i * 4);
        if (part + 8 > n || memcmp(p + part, "RDEF", 4) != 0) continue;
        const size_t data = part + 8, size = u32(part + 4);
        if (data + size > n) continue;
        const uint32_t count = u32(data + 8), off = u32(data + 12);
        const uint32_t version = u32(data + 16);
        const bool sm51 = ((version >> 8) & 0xff) == 5 && (version & 0xff) == 1;
        const uint32_t stride = sm51 ? 40 : 32;
        for (uint32_t k = 0; k < count; ++k) {
            const size_t at = data + off + k * stride;
            if (at + stride > data + size) break;
            const uint32_t type = u32(at + 4);  // D3D_SHADER_INPUT_TYPE
            const char cls = type == 0 ? 'b' : type == 3 ? 's' : (type == 4 || type >= 6) && type != 7 ? 'u' : 't';
            const uint32_t lo = u32(at + 20), cnt = u32(at + 24);
            out.push_back({cls, lo, cnt ? lo + cnt - 1 : lo});
        }
    }
    return out;
}

void SaveBytecode(char kind, uint32_t id, const void* code, size_t size) {
    static std::mutex m;
    static std::unordered_set<uint64_t> saved;
    std::lock_guard<std::mutex> lock(m);
    if (!saved.insert((static_cast<uint64_t>(kind) << 32) | id).second) return;
    wchar_t name[96];
    swprintf(name, 96, L"" RD_PRODUCT "-%cs%08x.cso", kind, id);
    if (FILE* f = _wfopen((g_exeDir + name).c_str(), L"wb")) {
        fwrite(code, 1, size, f);
        fclose(f);
        Log("saved %cs%08x bytecode (%zu bytes)", kind, id, size);
    }
}

void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipe) {
    for (uint32_t i = 0; i < count; ++i) {
        const pipeline_subobject& s = subobjects[i];
        char kind = 0;
        int slot = 0;
        if (s.type == pipeline_subobject_type::vertex_shader) kind = 'v', slot = 0;
        else if (s.type == pipeline_subobject_type::pixel_shader) kind = 'p', slot = 1;
        else if (s.type == pipeline_subobject_type::compute_shader) kind = 'c', slot = 2;
        if (!kind || !s.data) continue;
        const shader_desc& d = *static_cast<const shader_desc*>(s.data);
        if (!d.code || !d.code_size) continue;
        const uint32_t id = Fnv(d.code, d.code_size);
        if ((kind == 'p' && g_dumpPs.count(id)) || (kind == 'c' && g_dumpCs.count(id)) || (kind == 'v' && g_dumpVs.count(id)))
            SaveBytecode(kind, id, d.code, d.code_size);
        std::vector<Decl> decls = ParseDecls(static_cast<const uint8_t*>(d.code), d.code_size);
        std::lock_guard<std::mutex> lock(g_pipeMutex);
        g_decls[id] = std::move(decls);
        g_shaders[pipe.handle] = {kind, id};
        ++g_counts[slot];
        return;  // D3D11: one shader per object
    }
}

void OnDestroyPipeline(device*, pipeline pipe) {
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    g_shaders.erase(pipe.handle);
}

ShaderInfo Shader(pipeline pipe) {
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    auto it = g_shaders.find(pipe.handle);
    return it == g_shaders.end() ? ShaderInfo{} : it->second;
}

std::vector<Decl> Decls(uint32_t id, bool* known) {
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    auto it = g_decls.find(id);
    *known = it != g_decls.end() && !it->second.empty();
    return *known ? it->second : std::vector<Decl>{};
}

void LoadDumpList() {
    char buf[2048] = {};
    size_t size = sizeof(buf);
    if (!reshade::get_config_value(nullptr, RD_PRODUCT, "DumpShaders", buf, &size)) return;
    std::string s(buf, size && size <= sizeof(buf) ? size : strlen(buf));
    for (char& c : s)
        if (c == ' ' || c == ';' || c == '\0') c = ',';
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find(',', pos);
        if (end == std::string::npos) end = s.size();
        std::string t = s.substr(pos, end - pos);
        pos = end + 1;
        if (t.size() != 10) continue;
        const uint32_t id = static_cast<uint32_t>(strtoul(t.c_str() + 2, nullptr, 16));
        if (t.compare(0, 2, "ps") == 0) g_dumpPs.insert(id);
        else if (t.compare(0, 2, "cs") == 0) g_dumpCs.insert(id);
        else if (t.compare(0, 2, "vs") == 0) g_dumpVs.insert(id);
    }
    Log("dumping %zu pixel, %zu compute and %zu vertex shaders", g_dumpPs.size(), g_dumpCs.size(), g_dumpVs.size());
}

// ---------------------------------------------------------------- resources

const char* FormatName(format f) {
    switch (static_cast<uint32_t>(f)) {
        case 2: return "rgba32f";
        case 10: return "rgba16f";
        case 11: return "rgba16unorm";
        case 13: return "rgba16snorm";
        case 16: return "rg32f";
        case 19: return "r32g8x24_typeless";
        case 20: return "d32s8";
        case 21: return "r32f_x8x24";
        case 23: return "rgb10a2_typeless";
        case 24: return "rgb10a2unorm";
        case 26: return "r11g11b10f";
        case 27: return "rgba8_typeless";
        case 28: return "rgba8unorm";
        case 29: return "rgba8srgb";
        case 33: return "rg16_typeless";
        case 34: return "rg16f";
        case 35: return "rg16unorm";
        case 36: return "rg16uint";
        case 37: return "rg16snorm";
        case 39: return "r32_typeless";
        case 40: return "d32f";
        case 41: return "r32f";
        case 42: return "r32uint";
        case 44: return "r24g8_typeless";
        case 45: return "d24s8";
        case 46: return "r24x8";
        case 49: return "rg8unorm";
        case 50: return "rg8uint";
        case 51: return "rg8snorm";
        case 53: return "r16_typeless";
        case 54: return "r16f";
        case 55: return "d16";
        case 56: return "r16unorm";
        case 57: return "r16uint";
        case 61: return "r8unorm";
        case 62: return "r8uint";
        case 87: return "bgra8unorm";
        default: return nullptr;
    }
}

struct ViewInfo {
    resource res;
    resource_view_desc desc;
};

std::mutex g_resMutex;
std::unordered_map<uint64_t, resource_desc> g_resources;
std::unordered_map<uint64_t, ViewInfo> g_views;

// Constant buffers' contents as the CPU last wrote them (Map/Unmap, UpdateSubresource), for
// dumping the constants of shaders in the dump list. Only buffers of 4 KB or less.
std::unordered_map<uint64_t, std::vector<uint8_t>> g_cbData;
std::unordered_map<uint64_t, void*> g_mapped;

// SceneInfo (608 bytes) always; other constant buffers only while shaders are in the dump list.
bool TrackCb(const resource_desc& desc) {
    if (desc.type != resource_type::buffer || (desc.usage & resource_usage::constant_buffer) == 0) return false;
    if (desc.buffer.size == rd::kSceneInfoBytes || desc.buffer.size == 256) return true;  // SceneInfo, Tonemap
    return desc.buffer.size <= 4096 && !(g_dumpPs.empty() && g_dumpCs.empty());
}

void OnInitResource(device*, const resource_desc& desc, const subresource_data* initial, resource_usage, resource r) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    g_resources[r.handle] = desc;
    if (TrackCb(desc)) {
        std::vector<uint8_t>& v = g_cbData[r.handle];
        v.assign(static_cast<size_t>(desc.buffer.size), 0);
        if (initial && initial->data) memcpy(v.data(), initial->data, v.size());
    }
}

void OnDestroyResource(device*, resource r) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    g_resources.erase(r.handle);
    g_cbData.erase(r.handle);
    g_mapped.erase(r.handle);
}

void OnInitView(device*, resource r, resource_usage, const resource_view_desc& desc, resource_view v) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    g_views[v.handle] = {r, desc};
}

void OnDestroyView(device*, resource_view v) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    g_views.erase(v.handle);
}

void OnMapBuffer(device*, resource r, uint64_t offset, uint64_t, map_access access, void** data) {
    if (access == map_access::read_only || !data || !*data || offset) return;
    std::lock_guard<std::mutex> lock(g_resMutex);
    if (g_cbData.count(r.handle)) g_mapped[r.handle] = *data;
}

void OnUnmapBuffer(device*, resource r) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    auto m = g_mapped.find(r.handle);
    if (m == g_mapped.end()) return;
    std::vector<uint8_t>& v = g_cbData[r.handle];
    // SceneInfo: the jitter is replaced before the GPU sees it (upscaler.cpp, longer sequence).
    if (v.size() == rd::kSceneInfoBytes) rd::PatchSceneInfo(static_cast<float*>(m->second));
    memcpy(v.data(), m->second, v.size());
    g_mapped.erase(m);
}

void CopyCb(resource r, const void* data, uint64_t offset, uint64_t size) {
    if (!data) return;
    std::lock_guard<std::mutex> lock(g_resMutex);
    auto it = g_cbData.find(r.handle);
    if (it == g_cbData.end() || offset >= it->second.size()) return;
    // SceneInfo written with UpdateSubresource: the game's source data is patched in place (it
    // writes it again every frame).
    if (it->second.size() == rd::kSceneInfoBytes && offset == 0 && (size == UINT64_MAX || size >= rd::kSceneInfoBytes))
        rd::PatchSceneInfo(const_cast<float*>(static_cast<const float*>(data)));
    if (size == UINT64_MAX || offset + size > it->second.size()) size = it->second.size() - offset;
    memcpy(it->second.data() + offset, data, static_cast<size_t>(size));
}

bool OnUpdateBuffer(device*, const void* data, resource r, uint64_t offset, uint64_t size) {
    CopyCb(r, data, offset, size);
    return false;
}

bool OnUpdateBufferCommand(command_list*, const void* data, resource r, uint64_t offset, uint64_t size) {
    CopyCb(r, data, offset, size);
    return false;
}

bool FindView(resource_view v, ViewInfo* out) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    auto it = g_views.find(v.handle);
    if (it == g_views.end()) return false;
    *out = it->second;
    return true;
}

std::string Describe(device* dev, resource r) {
    if (!r.handle) return "null";
    std::string id = Format("#%05llx", (r.handle >> 4) & 0xfffff);
    resource_desc d;
    {
        std::lock_guard<std::mutex> lock(g_resMutex);
        auto it = g_resources.find(r.handle);
        d = it != g_resources.end() ? it->second : dev->get_resource_desc(r);
    }
    if (d.type == resource_type::buffer) return id + Format(" buf %llu", d.buffer.size);
    const char* fn = FormatName(d.texture.format);
    std::string fmt = fn ? fn : Format("fmt%u", static_cast<uint32_t>(d.texture.format));
    std::string s = id + Format(" tex %ux%u %s", d.texture.width, d.texture.height, fmt.c_str());
    if (d.texture.depth_or_layers > 1) s += Format(" x%u", d.texture.depth_or_layers);
    if (d.texture.levels > 1) s += Format(" mips%u", d.texture.levels);
    return s;
}

std::string DescribeView(device* dev, resource_view v) {
    if (!v.handle) return "null";
    ViewInfo info;
    if (!FindView(v, &info)) return Format("view %llx (unknown)", v.handle);
    std::string s = Describe(dev, info.res);
    if (const char* fn = FormatName(info.desc.format)) s += Format(" as %s", fn);
    if (info.desc.type == resource_view_type::texture_2d && info.desc.texture.first_level)
        s += Format(" mip%u", info.desc.texture.first_level);
    return s;
}

// ---------------------------------------------------------------- binding state (always tracked)

struct Stage {
    ShaderInfo shader;
    resource_view srv[rd::kSrvSlots] = {};
    resource_view uav[rd::kUavSlots] = {};
    buffer_range cb[rd::kCbSlots] = {};
};

struct Context {
    Stage vs, ps, cs;
    viewport vp = {};
    rect scissor = {};
    std::vector<resource_view> rtvs;
    resource_view dsv = {0};
    resource_view lastDsv = {0};  // the last non-null depth target (RE7's TAA reads no depth)
    // capture
    std::vector<std::string> lines;
    uint32_t draws = 0;
    uint64_t id = 0;
};

std::mutex g_ctxMutex;
std::unordered_map<uint64_t, Context> g_contexts;                           // device context -> state
std::unordered_map<uint64_t, std::vector<std::string>> g_finished;         // ID3D11CommandList -> its lines
uint64_t g_nextCtx = 1;
uint64_t g_immediate = 0;  // the immediate context (the one that presents)
std::atomic<uint64_t> g_executes{0}, g_deferredSeen{0};

Context& Ctx(command_list* cl) {  // g_ctxMutex held
    Context& c = g_contexts[cl->get_native()];
    if (!c.id) c.id = g_nextCtx++;
    return c;
}

Stage* StageOf(Context& c, shader_stage s) {
    if ((s & shader_stage::compute) != 0) return &c.cs;
    if ((s & shader_stage::pixel) != 0) return &c.ps;
    if ((s & shader_stage::vertex) != 0) return &c.vs;
    return nullptr;
}

void OnInitCommandList(command_list* cl) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    Ctx(cl);
}

void OnDestroyCommandList(command_list* cl) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    g_contexts.erase(cl->get_native());
    g_finished.erase(cl->get_native());
}

void OnBindPipeline(command_list* cl, pipeline_stage stages, pipeline pipe) {
    const ShaderInfo s = pipe.handle ? Shader(pipe) : ShaderInfo{};
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    Context& c = Ctx(cl);
    if ((stages & pipeline_stage::compute_shader) != 0) c.cs.shader = s;
    if ((stages & pipeline_stage::pixel_shader) != 0) c.ps.shader = s;
    if ((stages & pipeline_stage::vertex_shader) != 0) c.vs.shader = s;
}

void OnPushDescriptors(command_list* cl, shader_stage stages, pipeline_layout, uint32_t, const descriptor_table_update& u) {
    if (u.type == descriptor_type::sampler) {
        rd::UpscalerOnSamplers(cl, stages, u);  // material samplers -> copies with the mip bias
        return;
    }
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    Context& c = Ctx(cl);
    Stage* st = StageOf(c, stages);
    if (!st) return;
    for (uint32_t i = 0; i < u.count; ++i) {
        const uint32_t slot = u.binding + i;
        switch (u.type) {
            case descriptor_type::constant_buffer:
                if (slot < rd::kCbSlots) st->cb[slot] = static_cast<const buffer_range*>(u.descriptors)[i];
                break;
            case descriptor_type::shader_resource_view:  // = texture_shader_resource_view
            case descriptor_type::buffer_shader_resource_view:
                if (slot < rd::kSrvSlots) st->srv[slot] = static_cast<const resource_view*>(u.descriptors)[i];
                break;
            case descriptor_type::unordered_access_view:  // = texture_unordered_access_view
            case descriptor_type::buffer_unordered_access_view:
                if (slot < rd::kUavSlots) st->uav[slot] = static_cast<const resource_view*>(u.descriptors)[i];
                break;
            default: break;
        }
    }
}

void OnBindViewports(command_list* cl, uint32_t first, uint32_t count, const viewport* vps) {
    if (first != 0 || !count) return;
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    Ctx(cl).vp = vps[0];
}

void OnBindScissors(command_list* cl, uint32_t first, uint32_t count, const rect* rects) {
    if (first != 0 || !count) return;
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    Ctx(cl).scissor = rects[0];
}

// ---------------------------------------------------------------- capture

enum class Capture { Idle, Recording };
std::atomic<Capture> g_capture{Capture::Idle};
int g_framesLeft = 0;
int g_captureCount = 0;
std::string g_status;
std::vector<std::string> g_frame;  // g_ctxMutex
size_t g_passes = 0;

bool Recording() { return g_capture.load(std::memory_order_relaxed) == Capture::Recording; }

void FlushDraws(Context& c) {
    if (!c.draws) return;
    c.lines.push_back(Format("  draw x%u", c.draws));
    c.draws = 0;
}

void AddLocked(Context& c, std::string line) {
    FlushDraws(c);
    c.lines.push_back("  " + std::move(line));
}

void OnBindRenderTargets(command_list* cl, uint32_t count, const resource_view* rtvs, resource_view dsv) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    Context& c = Ctx(cl);
    c.rtvs.assign(rtvs, rtvs + count);
    c.dsv = dsv;
    if (dsv.handle) c.lastDsv = dsv;
    if (!Recording()) return;
    device* dev = cl->get_device();
    std::string s;
    for (uint32_t i = 0; i < count; ++i) s += " " + DescribeView(dev, rtvs[i]);
    if (dsv.handle) s += " depth " + DescribeView(dev, dsv);
    AddLocked(c, "render targets:" + s);
}

std::string Floats(const uint32_t* v, size_t n) {
    std::string s;
    for (size_t k = 0; k < n; ++k) {
        float f;
        memcpy(&f, &v[k], 4);
        const uint32_t e = (v[k] >> 23) & 0xff;
        if (v[k] == 0) s += "          0";
        else if (e > 90 && e < 165) s += Format(" %10.6g", f);
        else s += Format("  0x%08x", v[k]);
    }
    return s;
}

void DumpCb(Context& c, uint32_t slot, const buffer_range& b) {
    std::vector<uint8_t> data;
    {
        std::lock_guard<std::mutex> lock(g_resMutex);
        auto it = g_cbData.find(b.buffer.handle);
        if (it == g_cbData.end()) {
            AddLocked(c, Format("    b%u: contents not tracked (larger than 4 KB?)", slot));
            return;
        }
        data = it->second;
    }
    const size_t off = static_cast<size_t>(b.offset);
    if (off >= data.size()) return;
    std::vector<uint32_t> v((data.size() - off) / 4);
    memcpy(v.data(), data.data() + off, v.size() * 4);
    AddLocked(c, Format("    b%u: %zu bytes (CPU's last write)", slot, v.size() * 4));
    for (size_t i = 0; i < v.size(); i += 4)
        AddLocked(c, Format("      c %4zu:", i * 4) + Floats(&v[i], v.size() - i < 4 ? v.size() - i : 4));
}

void WriteStage(device* dev, Context& c, const Stage& st, bool dump) {
    bool known = false;
    const std::vector<Decl> decls = Decls(st.shader.id, &known);
    auto declared = [&](char cls, uint32_t reg) {
        if (!known) return reg < 16;
        for (const Decl& d : decls)
            if (d.cls == cls && reg >= d.lo && reg <= d.hi) return true;
        return false;
    };
    if (!known) AddLocked(c, "    (shader declarations unknown: first 16 slots shown)");
    for (uint32_t slot = 0; slot < rd::kSrvSlots; ++slot)
        if (st.srv[slot].handle && declared('t', slot))
            AddLocked(c, Format("    t%u = %s", slot, DescribeView(dev, st.srv[slot]).c_str()));
    for (uint32_t slot = 0; slot < rd::kUavSlots; ++slot)
        if (st.uav[slot].handle && declared('u', slot))
            AddLocked(c, Format("    u%u = %s", slot, DescribeView(dev, st.uav[slot]).c_str()));
    for (uint32_t slot = 0; slot < rd::kCbSlots; ++slot) {
        const buffer_range& b = st.cb[slot];
        if (!b.buffer.handle || !declared('b', slot)) continue;
        AddLocked(c, Format("    b%u = cb %s +%llu", slot, Describe(dev, b.buffer).c_str(), b.offset));
        if (dump) DumpCb(c, slot, b);
    }
}

void Pass(command_list* cl, bool compute, const std::string& head) {
    device* dev = cl->get_device();
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    Context& c = Ctx(cl);
    ++g_passes;
    if (compute) {
        AddLocked(c, Format("DISPATCH cs%08x ", c.cs.shader.id) + head);
        WriteStage(dev, c, c.cs, g_dumpCs.count(c.cs.shader.id) != 0);
        return;
    }
    std::string rts;
    for (resource_view v : c.rtvs) rts += " " + DescribeView(dev, v);
    if (c.dsv.handle) rts += " depth " + DescribeView(dev, c.dsv);
    AddLocked(c, Format("FULLSCREEN ps%08x vs%08x ", c.ps.shader.id, c.vs.shader.id) + head +
                     Format(" viewport %gx%g at %g,%g ->%s", c.vp.width, c.vp.height, c.vp.x, c.vp.y, rts.c_str()));
    WriteStage(dev, c, c.ps, g_dumpPs.count(c.ps.shader.id) != 0);
}

bool OnDispatch(command_list* cl, uint32_t x, uint32_t y, uint32_t z) {
    rd::UpscalerBeforeWork(cl);
    if (Recording()) Pass(cl, true, Format("%u x %u x %u", x, y, z));
    return false;
}

void Other(command_list* cl) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    ++Ctx(cl).draws;
}

bool OnDraw(command_list* cl, uint32_t vertices, uint32_t instances, uint32_t, uint32_t) {
    const bool skipped = rd::UpscalerOnDraw(cl, vertices, instances);
    if (!Recording()) return skipped;
    if (vertices <= 4 && instances == 1) Pass(cl, false, Format("draw %u verts%s", vertices, skipped ? " (replaced)" : ""));
    else Other(cl);
    return skipped;
}

bool OnDrawIndexed(command_list* cl, uint32_t indices, uint32_t instances, uint32_t, int32_t, uint32_t) {
    rd::UpscalerBeforeWork(cl);
    if (!Recording()) return false;
    if (indices <= 6 && instances == 1) Pass(cl, false, Format("draw %u indices", indices));
    else Other(cl);
    return false;
}

bool OnIndirect(command_list* cl, indirect_command type, resource, uint64_t, uint32_t count, uint32_t) {
    rd::UpscalerBeforeWork(cl);
    if (!Recording()) return false;
    if (type == indirect_command::dispatch) Pass(cl, true, Format("indirect x%u", count));
    else Other(cl);
    return false;
}

void Note(command_list* cl, std::string s) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    AddLocked(Ctx(cl), std::move(s));
}

bool OnCopyResource(command_list* cl, resource src, resource dst) {
    rd::UpscalerBeforeWork(cl);
    if (Recording()) Note(cl, Format("copy %s -> %s", Describe(cl->get_device(), src).c_str(), Describe(cl->get_device(), dst).c_str()));
    return false;
}

bool OnCopyTexture(command_list* cl, resource src, uint32_t, const subresource_box*, resource dst, uint32_t,
                   const subresource_box*, filter_mode) {
    rd::UpscalerBeforeWork(cl);
    if (Recording())
        Note(cl, Format("copy region %s -> %s", Describe(cl->get_device(), src).c_str(), Describe(cl->get_device(), dst).c_str()));
    return false;
}

bool OnResolve(command_list* cl, resource src, uint32_t, const subresource_box*, resource dst, uint32_t, uint32_t,
               uint32_t, uint32_t, format) {
    rd::UpscalerBeforeWork(cl);
    if (Recording())
        Note(cl, Format("resolve %s -> %s", Describe(cl->get_device(), src).c_str(), Describe(cl->get_device(), dst).c_str()));
    return false;
}

bool OnClearRtv(command_list* cl, resource_view rtv, const float color[4], uint32_t, const rect*) {
    rd::UpscalerBeforeWork(cl);
    if (Recording())
        Note(cl, Format("clear %s to %g %g %g %g", DescribeView(cl->get_device(), rtv).c_str(), color[0], color[1], color[2], color[3]));
    return false;
}

// D3D11: FinishCommandList (secondary = the new command list, cl = the deferred context) and
// ExecuteCommandList (cl = the context running it). The deferred context's lines move with the
// command list into the stream of the context that runs it.
void OnSecondary(command_list* cl, command_list* secondary) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    const uint64_t key = secondary->get_native();
    auto f = g_finished.find(key);
    if (f == g_finished.end()) {  // FinishCommandList
        Context& c = Ctx(cl);
        ++g_deferredSeen;
        if (!Recording()) return;
        FlushDraws(c);
        std::vector<std::string>& out = g_finished[key];
        out.push_back(Format("  -- command list from deferred context C%llu, %zu events --", c.id, c.lines.size()));
        for (std::string& s : c.lines) out.push_back("  " + std::move(s));
        c.lines.clear();
        return;
    }
    ++g_executes;  // ExecuteCommandList
    Context& c = Ctx(cl);
    if (Recording()) {
        FlushDraws(c);
        for (std::string& s : f->second) c.lines.push_back(std::move(s));
    }
    g_finished.erase(f);
}

void WriteCapture() {
    std::vector<std::string> frame;
    size_t passes;
    {
        std::lock_guard<std::mutex> lock(g_ctxMutex);
        frame.swap(g_frame);
        for (auto& [k, c] : g_contexts) c.lines.clear(), c.draws = 0;
        g_finished.clear();
        passes = g_passes;
    }
    ++g_captureCount;
    std::wstring name = g_exeDir + L"" RD_PRODUCT "-frame-" + std::to_wstring(g_captureCount) + L".txt";
    FILE* f = _wfopen(name.c_str(), L"w");
    if (!f) {
        g_status = "couldn't write the capture file";
        return;
    }
    for (const std::string& s : frame) {
        fputs(s.c_str(), f);
        fputc('\n', f);
    }
    fclose(f);
    g_status = Format("Capture %d: %zu lines, %zu passes -> " RD_PRODUCT "-frame-%d.txt", g_captureCount, frame.size(),
                      passes, g_captureCount);
    Log("%s", g_status.c_str());
}

void StartCapture() {
    if (g_capture.load() != Capture::Idle) return;
    {
        std::lock_guard<std::mutex> lock(g_ctxMutex);
        for (auto& [k, c] : g_contexts) c.lines.clear(), c.draws = 0;
        g_finished.clear();
        g_frame.clear();
        g_passes = 0;
        g_frame.push_back("==== capture start (deferred work recorded before this point is missing)");
    }
    g_framesLeft = kCaptureFrames;
    g_capture = Capture::Recording;
    Log("capture started");
}

bool g_keyWasDown = false;
bool g_captureHotkey = false;
std::atomic<uint64_t> g_presents{0};

void OnPresent(command_queue* q, swapchain* sc, const rect*, const rect*, uint32_t, const rect*) {
    ++g_presents;
    rd::UpscalerPresent(q, sc);
    if (!g_immediate) {
        g_immediate = q->get_native();
        const resource_desc d = sc->get_device()->get_resource_desc(sc->get_current_back_buffer());
        const char* fn = FormatName(d.texture.format);
        Log("first present: API %s, back buffer %ux%u %s", sc->get_device()->get_api() == device_api::d3d11 ? "D3D11" : "not D3D11",
            d.texture.width, d.texture.height, fn ? fn : "?");
    }
    if (g_capture.load() == Capture::Recording) {
        {
            std::lock_guard<std::mutex> lock(g_ctxMutex);
            Context& c = g_contexts[q->get_native()];  // D3D11: the queue is the immediate context
            if (!c.id) c.id = g_nextCtx++;
            FlushDraws(c);
            g_frame.push_back(Format("---- immediate context C%llu, %zu events", c.id, c.lines.size()));
            for (std::string& s : c.lines) g_frame.push_back(std::move(s));
            c.lines.clear();
            for (auto& [k, other] : g_contexts) {  // deferred work never executed (shouldn't happen)
                if (k == q->get_native() || other.lines.empty()) continue;
                g_frame.push_back(Format("---- deferred context C%llu, %zu events not yet in a command list", other.id,
                                         other.lines.size()));
            }
            g_frame.push_back(Format("==== PRESENT (back buffer %s), %d more", Describe(sc->get_device(), sc->get_current_back_buffer()).c_str(),
                                     g_framesLeft - 1));
        }
        if (--g_framesLeft <= 0) {
            WriteCapture();
            g_capture = Capture::Idle;
        }
    }
    if (g_captureHotkey) {
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        const bool down = pid == GetCurrentProcessId() && (GetAsyncKeyState(kCaptureHotkey) & 0x8000);
        if (down && !g_keyWasDown) StartCapture();
        g_keyWasDown = down;
    }
}

// ---------------------------------------------------------------- overlay

void DrawOverlay(effect_runtime*) { rd::UpscalerOverlay(); }

void OnDestroyDevice(device* dev) { rd::UpscalerDestroyDevice(dev); }

}  // namespace

namespace rd {

void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(fmt, ap);
    va_end(ap);
}

std::wstring ExeDir() { return g_exeDir; }

bool GetGameState(command_list* cl, GameState* out) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    auto it = g_contexts.find(cl->get_native());
    if (it == g_contexts.end()) return false;
    const Context& c = it->second;
    *out = GameState();
    out->ps = c.ps.shader.id;
    for (int i = 0; i < 8; ++i) out->psSrv[i] = c.ps.srv[i];
    for (int i = 0; i < 4; ++i) out->psCb[i] = c.ps.cb[i];
    out->vsSrv0 = c.vs.srv[0];
    out->rtvCount = static_cast<uint32_t>(c.rtvs.size() < 8 ? c.rtvs.size() : 8);
    for (uint32_t i = 0; i < out->rtvCount; ++i) out->rtv[i] = c.rtvs[i];
    out->dsv = c.dsv;
    out->lastDsv = c.lastDsv;
    out->vp = c.vp;
    out->scissor = c.scissor;
    return true;
}

void RestoreGameState(command_list* cl) {
    GameState g;
    if (!GetGameState(cl, &g)) return;
    cl->bind_render_targets_and_depth_stencil(g.rtvCount, g.rtv, g.dsv);
    cl->bind_viewports(0, 1, &g.vp);
    cl->bind_scissor_rects(0, 1, &g.scissor);
    descriptor_table_update u = {};
    u.count = 8;
    u.type = descriptor_type::shader_resource_view;
    u.descriptors = g.psSrv;
    cl->push_descriptors(shader_stage::pixel, pipeline_layout{0}, 0, u);
    u.count = 4;
    u.type = descriptor_type::constant_buffer;
    u.descriptors = g.psCb;
    cl->push_descriptors(shader_stage::pixel, pipeline_layout{0}, 0, u);
}

resource ViewResource(resource_view view) {
    ViewInfo info;
    return FindView(view, &info) ? info.res : resource{0};
}

bool ReadCb(resource buffer, uint64_t offset, void* out, size_t size) {
    std::lock_guard<std::mutex> lock(g_resMutex);
    auto it = g_cbData.find(buffer.handle);
    if (it == g_cbData.end() || offset + size > it->second.size()) return false;
    memcpy(out, it->second.data() + offset, size);
    return true;
}

void DrawCaptureTool() {
    ImGui::BeginDisabled(g_capture.load() != Capture::Idle);
    if (ImGui::Button(g_captureHotkey ? "Capture frame (F10)" : "Capture frame")) StartCapture();
    ImGui::EndDisabled();
    Help("Writes two frames of the game's GPU work to " RD_PRODUCT "-frame-N.txt next to re7.exe, for finding the "
         "game's passes.");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", g_capture.load() == Capture::Recording ? "recording..." : g_status.c_str());
    std::lock_guard<std::mutex> lock(g_pipeMutex);
    ImGui::TextDisabled("shaders: %zu vertex, %zu pixel, %zu compute", g_counts[0], g_counts[1], g_counts[2]);
}

}  // namespace rd

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            g_loadTick = GetTickCount64();
            OpenLog();
            g_self = module;
            // 1.x (the ReShade add-on) still installed: it would replace the TAA too. 2.0 stays out of
            // the way (no hooks) and says so in its menu until <product>.addon64 is removed.
            if (GetFileAttributesW((g_exeDir + L"" RD_PRODUCT ".addon64").c_str()) != INVALID_FILE_ATTRIBUTES) {
                Log(RD_PRODUCT " 1.x (" RD_PRODUCT ".addon64, ReShade add-on) is still installed: 2.0 is off until it's removed");
                rdx_Blocked = true;
                break;
            }
            rdx_InstallEarly(module);  // the game's D3D11 calls (REFramework loads us before it makes its device)
            g_veh = AddVectoredExceptionHandler(1, &OnException);
            rd_InstallCrashFilter();
            LoadDumpList();
            reshade::get_config_value(nullptr, RD_PRODUCT, "CaptureHotkey", g_captureHotkey);
            reshade::register_event<reshade::addon_event::init_resource>(&OnInitResource);
            reshade::register_event<reshade::addon_event::destroy_resource>(&OnDestroyResource);
            reshade::register_event<reshade::addon_event::init_resource_view>(&OnInitView);
            reshade::register_event<reshade::addon_event::destroy_resource_view>(&OnDestroyView);
            reshade::register_event<reshade::addon_event::map_buffer_region>(&OnMapBuffer);
            reshade::register_event<reshade::addon_event::unmap_buffer_region>(&OnUnmapBuffer);
            reshade::register_event<reshade::addon_event::update_buffer_region>(&OnUpdateBuffer);
            reshade::register_event<reshade::addon_event::update_buffer_region_command>(&OnUpdateBufferCommand);
            reshade::register_event<reshade::addon_event::init_pipeline>(&OnInitPipeline);
            reshade::register_event<reshade::addon_event::destroy_pipeline>(&OnDestroyPipeline);
            reshade::register_event<reshade::addon_event::init_command_list>(&OnInitCommandList);
            reshade::register_event<reshade::addon_event::destroy_command_list>(&OnDestroyCommandList);
            reshade::register_event<reshade::addon_event::execute_secondary_command_list>(&OnSecondary);
            reshade::register_event<reshade::addon_event::bind_pipeline>(&OnBindPipeline);
            reshade::register_event<reshade::addon_event::push_descriptors>(&OnPushDescriptors);
            reshade::register_event<reshade::addon_event::bind_viewports>(&OnBindViewports);
            reshade::register_event<reshade::addon_event::bind_scissor_rects>(&OnBindScissors);
            reshade::register_event<reshade::addon_event::destroy_device>(&OnDestroyDevice);
            reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(&OnBindRenderTargets);
            reshade::register_event<reshade::addon_event::dispatch>(&OnDispatch);
            reshade::register_event<reshade::addon_event::draw>(&OnDraw);
            reshade::register_event<reshade::addon_event::draw_indexed>(&OnDrawIndexed);
            reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(&OnIndirect);
            reshade::register_event<reshade::addon_event::copy_resource>(&OnCopyResource);
            reshade::register_event<reshade::addon_event::copy_texture_region>(&OnCopyTexture);
            reshade::register_event<reshade::addon_event::resolve_texture_region>(&OnResolve);
            reshade::register_event<reshade::addon_event::clear_render_target_view>(&OnClearRtv);
            reshade::register_event<reshade::addon_event::present>(&OnPresent);
            reshade::register_overlay(RD_PRODUCT, &DrawOverlay);
            rd::UpscalerInit();
            break;
        case DLL_PROCESS_DETACH:
            // A log that ends without this line (or an UNHANDLED one) means the process was killed
            // outright: a fail-fast, the driver, or a crash reporter that terminated it.
            Log("unloading (%s)", reserved ? "the game is exiting" : "plugin unloaded");
            if (g_log) fflush(g_log);
            if (!rdx_Blocked) rd::UpscalerShutdown();
            if (g_veh) RemoveVectoredExceptionHandler(g_veh);
            if (g_log) fclose(g_log);
            break;
    }
    return TRUE;
}
