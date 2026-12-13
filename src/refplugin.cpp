// 2.0: the REFramework plugin entry (reframework\plugins\<product>.dll is the whole add-on). From
// REFramework it takes the settings menu (on_imgui_draw_ui, plugin API 1.10 and later) and the
// game's present (on_present), which drives the add-on's per-frame work as ReShade's present
// event did.
//
// Only what's needed from REFramework's plugin API (include/reframework/API.h, plugin version
// 1.x) is declared here; the structures' first members are laid out as there.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "version.h"  // RD_PRODUCT

// rdx_overlay.cpp
void rdx_OnDrawUi(void* refwModule);
void rd_LogPlugin(bool ui, int apiMajor, int apiMinor);
void rd_InstallCrashFilter();  // main.cpp: again here, after REFramework and the game set up theirs
// rdx_hooks.cpp
void rdx_RefwPresent();
void rdx_RefwDeviceReset();
void rdx_RefwCallbacks(bool present, bool reset);

namespace {

struct PluginVersion {
    int major, minor, patch;
    const char* game_name;
};

using EntryCb = void (*)();
using OnEntryFn = bool (*)(const char*, EntryCb);
using LogFn = void (*)(const char*, ...);

struct PluginFunctions {
    void* on_lua_state_created;
    void* on_lua_state_destroyed;
    bool (*on_present)(void (*)());
    OnEntryFn on_pre_application_entry;
    OnEntryFn on_post_application_entry;
    void* lock_lua;
    void* unlock_lua;
    bool (*on_device_reset)(void (*)());
    void* on_message;
    LogFn log_error;
    LogFn log_warn;
    LogFn log_info;
    // Plugin API 1.10+ (REFramework's include/reframework/API.h).
    void* is_drawing_ui;
    void* create_script_state;
    void* delete_script_state;
    bool (*on_imgui_frame)(void (*)(void*));
    bool (*on_imgui_draw_ui)(void (*)(void*));
};

struct InitializeParam {
    void* reframework_module;
    const PluginVersion* version;
    const PluginFunctions* functions;
};

void* g_refw = nullptr;
void DrawUi(void*) { rdx_OnDrawUi(g_refw); }

}  // namespace

extern "C" __declspec(dllexport) void reframework_plugin_required_version(PluginVersion* version) {
    version->major = 1, version->minor = 0, version->patch = 0;
}

extern "C" __declspec(dllexport) bool reframework_plugin_initialize(const InitializeParam* param) {
    if (!param || !param->functions) return false;
    // The settings overlay in REFramework's menu. on_imgui_draw_ui is in plugin API 1.10 and later
    // (1.8 and older lack the field).
    bool ui = false;
    g_refw = param->reframework_module;
    const int major = param->version ? param->version->major : 0, minor = param->version ? param->version->minor : -1;
    if (major == 1 && minor >= 10 && param->functions->on_imgui_draw_ui) ui = param->functions->on_imgui_draw_ui(&DrawUi);
    if (param->functions->log_info)
        param->functions->log_info("[" RD_PRODUCT "] menu %s (plugin API %d.%d)", ui ? "ok" : "unavailable", major, minor);
    rd_LogPlugin(ui, major, minor);
    const bool present = param->functions->on_present && param->functions->on_present(&rdx_RefwPresent);
    const bool reset = param->functions->on_device_reset && param->functions->on_device_reset(&rdx_RefwDeviceReset);
    rdx_RefwCallbacks(present, reset);
    rd_InstallCrashFilter();
    return present;
}
