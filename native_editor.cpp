#define NOMINMAX
#include "modloader.h"
#include "editor.hpp"
#include "native_market.hpp"
#include "imgui_internal.h"

#include <array>
#include <cmath>
#include <cstring>
#include <string>

namespace {

using namespace land_ownership;
namespace fs = std::filesystem;

constexpr char mod_id[] = "land_ownership";
constexpr char target_build[] = "8bc760ee0dcf";

// Steam public build 27535554. All calls are in the native site editor.
constexpr uint32_t begin_session_call = 0x9F12CA;
constexpr uint32_t begin_session_target = 0x18403E0;
constexpr uint32_t toolbar_call = 0x9F3D92;
constexpr uint32_t toolbar_target = 0xB32C80;
constexpr uint32_t stock_button_call = 0xB140EA;
constexpr uint32_t stock_button_target = 0x137AAF0;
constexpr uint32_t mission_help_call = 0xB14819;
constexpr uint32_t mission_help_target = 0xB03B20;
constexpr uint32_t editor_event_call = 0x9F3161;
constexpr uint32_t editor_event_target = 0x19031C0;

constexpr uintptr_t set_tool_rva = 0xB6A930;
constexpr uintptr_t push_editor_window_style_rva = 0x1376C50;
constexpr uintptr_t pop_editor_window_style_rva = 0x1376C90;
constexpr uintptr_t pick_rva = 0x9A0F60;
constexpr uintptr_t project_rva = 0x9A0D70;
constexpr uintptr_t outline_rva = 0xB48030;
constexpr uintptr_t terrain_height_rva = 0xB43CC0;
constexpr uintptr_t imgui_context_rva = 0x22BA728;
constexpr uintptr_t imgui_alloc_rva = 0x1D25678;
constexpr uintptr_t imgui_free_rva = 0x1D25670;
constexpr uintptr_t imgui_allocator_user_rva = 0x22BA7A0;

constexpr uintptr_t site_rect_offset = 0x2C20;
constexpr uintptr_t cell_size_offset = 0x5D14;
constexpr uintptr_t filename_offset = 0x5D20;
constexpr uintptr_t editor_tool_offset = 0xFF8;
constexpr uintptr_t editor_card_offset = 0x18DC0;
constexpr uintptr_t editor_camera_offset = 0x1AC00;
constexpr int stock_select_tool = 27;

constexpr uint32_t mouse_button_down = 0x401;
constexpr uint32_t mouse_button_up = 0x402;
constexpr uint8_t left_mouse_button = 1;

struct MouseEvent {
    uint32_t type;
    uint8_t header[20];
    uint8_t button;
};
static_assert(offsetof(MouseEvent, button) == 0x18);

struct NativePoint {
    double x, y, z, unused;
};

struct NativePointList {
    const ImVec2* first;
    size_t count;
    size_t capacity;
};

using NativeButton = bool (*)(const char*, int, bool, float, uintptr_t, int);
using NativePick = bool (*)(uintptr_t, uintptr_t, float, float, float, float, NativePoint*, void*);
using NativeProject = bool (*)(uintptr_t, const NativePoint*, float, float, ImVec2*);
using NativeOutline = void (*)(uintptr_t, uintptr_t, uint64_t, const NativePointList*, ImU32, float, float, bool, float);

struct NativeUi {
    NativeButton button;
    void (*same_line)(float, float);
    void (*set_tool)(uintptr_t, int);
    NativePick pick;
    NativeProject project;
    NativeOutline outline;
    float (*terrain_height)(uintptr_t, float, float, float);
    void (*push_editor_window_style)();
    void (*pop_editor_window_style)();
};

const MLApi* loader;
NativeUi native;
bool enabled;
void* original_begin_session;
void* original_toolbar;
void* original_stock_button;
void* original_mission_help;
void* original_editor_event;

thread_local uintptr_t toolbar_editor;
uintptr_t editor_site;
bool show_parcels = true;
int last_toolbar_frame = -1;
int previous_tool = stock_select_tool;
int previous_card = -1;

template<class T>
bool read(uintptr_t address, T& value) {
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &value, sizeof(value),
                             &copied) && copied == sizeof(value);
}

template<size_t N>
bool matches(const MLApi& api, uintptr_t rva, const std::array<uint8_t, N>& bytes) {
    std::array<uint8_t, N> current{};
    return read(reinterpret_cast<uintptr_t>(api.game) + rva, current) && current == bytes;
}

bool calls(const MLApi& api, uint32_t rva, uint32_t target) {
    std::array<uint8_t, 5> instruction{};
    if (!read(reinterpret_cast<uintptr_t>(api.game) + rva, instruction) || instruction[0] != 0xE8) return false;
    int32_t displacement = 0;
    std::memcpy(&displacement, instruction.data() + 1, sizeof(displacement));
    return static_cast<int64_t>(rva) + 5 + displacement == target;
}

std::optional<Bounds> site_bounds(uintptr_t site) {
    struct CellRect { int x, z, width, depth; };
    CellRect rect{};
    float cell_size = 0;
    if (!read(site + site_rect_offset, rect) || !read(site + cell_size_offset, cell_size) ||
        rect.width <= 0 || rect.depth <= 0 || rect.width > 262144 || rect.depth > 262144 ||
        !std::isfinite(cell_size) || cell_size <= 0.0f || cell_size > 100.0f)
        return std::nullopt;
    const Bounds bounds{{rect.x * static_cast<double>(cell_size), rect.z * static_cast<double>(cell_size)},
                        {(static_cast<double>(rect.x) + rect.width) * cell_size,
                         (static_cast<double>(rect.z) + rect.depth) * cell_size}};
    for (const double coord : {bounds.min.x, bounds.min.z, bounds.max.x, bounds.max.z}) {
        if (std::abs(coord) > 10'000'000.0) return std::nullopt;
    }
    return bounds;
}

fs::path site_path(uintptr_t site) {
    struct NativeString { const void* data; size_t size; };
    NativeString filename{};
    if (!read(site + filename_offset, filename) || !filename.data || filename.size == 0 || filename.size > 32767)
        return {};
    std::string bytes(filename.size, '\0');
    SIZE_T copied = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), filename.data, bytes.data(), bytes.size(), &copied) ||
        copied != bytes.size() || bytes.find('\0') != std::string::npos)
        return {};
    const auto path = fs::u8path(bytes).lexically_normal();
    return path.is_absolute() && _wcsicmp(path.extension().c_str(), L".toml") == 0 ? path : fs::path{};
}

const fs::path& local_sites_root() {
    static const auto root = [] {
        wchar_t buffer[MAX_PATH]{};
        const DWORD size = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
        return size && size < MAX_PATH ? fs::path(buffer) / L"Dirt Town" : fs::path{};
    }();
    return root;
}

uintptr_t image_base() {
    return reinterpret_cast<uintptr_t>(loader->game);
}

ImGuiContext* game_context() {
    return *reinterpret_cast<ImGuiContext**>(image_base() + imgui_context_rva);
}

class GameImGui {
public:
    explicit GameImGui(ImGuiContext* context) : old_context_(ImGui::GetCurrentContext()) {
        const auto base = image_base();
        ImGui::SetAllocatorFunctions(*reinterpret_cast<ImGuiMemAllocFunc*>(base + imgui_alloc_rva),
                                     *reinterpret_cast<ImGuiMemFreeFunc*>(base + imgui_free_rva),
                                     *reinterpret_cast<void**>(base + imgui_allocator_user_rva));
        ImGui::SetCurrentContext(context);
    }

    ~GameImGui() { ImGui::SetCurrentContext(old_context_); }

private:
    ImGuiContext* old_context_;
};

class EditorWindowStyle {
public:
    // The native Site and Mission windows use this font and style pair.
    EditorWindowStyle() { native.push_editor_window_style(); }
    ~EditorWindowStyle() { native.pop_editor_window_style(); }
};

struct Camera {
    uintptr_t site;
    uintptr_t view;
    ImVec2 size;
};

std::optional<Point> pick_ground(void* camera, ImVec2 mouse) {
    auto& view = *static_cast<Camera*>(camera);
    NativePoint hit{};
    if (!native.pick(view.site, view.view, mouse.x, mouse.y, view.size.x, view.size.y, &hit, nullptr) ||
        !std::isfinite(hit.x) || !std::isfinite(hit.z))
        return std::nullopt;
    return Point{hit.x, hit.z};
}

std::optional<ImVec2> project_ground(void* camera, Point point) {
    auto& view = *static_cast<Camera*>(camera);
    const float height = native.terrain_height(view.site, static_cast<float>(point.x),
                                               static_cast<float>(point.z), 0.0f);
    if (!std::isfinite(height)) return std::nullopt;
    const NativePoint position{point.x, height, point.z, 0.0};
    ImVec2 projected;
    if (!native.project(view.view, &position, view.size.x, view.size.y, &projected) ||
        !std::isfinite(projected.x) || !std::isfinite(projected.y))
        return std::nullopt;
    return projected;
}

void draw_world_outline(void* camera, const Boundary& boundary, ImU32 color, bool closed, float spacing) {
    if (boundary.size() < 2) return;
    auto& view = *static_cast<Camera*>(camera);
    uint64_t viewport_size = 0;
    static_assert(sizeof(viewport_size) == sizeof(view.size));
    std::memcpy(&viewport_size, &view.size, sizeof(viewport_size));

    std::array<ImVec2, max_corners> points;
    for (size_t i = 0; i < boundary.size(); ++i)
        points[i] = {static_cast<float>(boundary[i].x), static_cast<float>(boundary[i].z)};
    const NativePointList line{points.data(), boundary.size(), points.size()};
    // This is the terrain-draped overlay also used for native site bounds.
    native.outline(view.site, view.view, viewport_size, &line, color, 2.5f, 0.0f, !closed, spacing);
}

void* begin_session() noexcept {
    if (enabled) {
        reset_parcel_editor();
        editor_site = 0;
        show_parcels = true;
        last_toolbar_frame = -1;
    }
    return reinterpret_cast<void* (*)()>(original_begin_session)();
}

bool process_editor_event(MouseEvent* event) noexcept {
    const auto original = reinterpret_cast<bool (*)(MouseEvent*)>(original_editor_event);
    const bool handled = original(event);
    if (enabled && event && parcel_tool_active() && event->button == left_mouse_button &&
        (event->type == mouse_button_down || event->type == mouse_button_up)) {
        if (const auto* context = game_context(); context && context->FrameCount == last_toolbar_frame) {
            // ImGui has received the click. Keep it out of the editor's stock tool switch.
            event->type = 0;
        }
    }
    return handled;
}

bool draw_stock_button(const char* label, int kind, bool selected, float size, uintptr_t extra, int flags) noexcept {
    const auto original = reinterpret_cast<NativeButton>(original_stock_button);
    const bool parcel_active = enabled && toolbar_editor && parcel_tool_active();
    const bool clicked = original(label, kind, selected && !parcel_active, size, extra, flags);
    if (clicked && parcel_active) stop_parcel_tool();
    return clicked;
}

void restore_stock_tool(uintptr_t editor) {
    stop_parcel_tool();
    native.set_tool(editor, previous_tool);
    *reinterpret_cast<int*>(editor + editor_card_offset) = previous_card;
}

void draw_after_mission(const char* text) noexcept {
    const auto original = reinterpret_cast<void (*)(const char*)>(original_mission_help);
    original(text);
    if (!enabled || !toolbar_editor) return;

    native.same_line(0.0f, ImGui::GetStyle().ItemSpacing.x);
    const bool toggle_tool = native.button("Parcels", 0, parcel_tool_active(), 0.7f, 0, 0);
    native.same_line(0.0f, ImGui::GetStyle().ItemSpacing.x);
    ImGui::Checkbox("Show parcels", &show_parcels);
    ImGui::SetItemTooltip("Keep saved parcel outlines visible when the Parcels tool is closed.");
    if (!toggle_tool) return;

    auto& tool = *reinterpret_cast<int*>(toolbar_editor + editor_tool_offset);
    auto& card = *reinterpret_cast<int*>(toolbar_editor + editor_card_offset);
    try {
        if (parcel_tool_active()) {
            restore_stock_tool(toolbar_editor);
        } else {
            if (tool < 0 || tool > 41) return;
            previous_tool = tool;
            previous_card = card;
            start_parcel_tool();
            native.set_tool(toolbar_editor, stock_select_tool);
            card = -1;
        }
    } catch (const std::exception& error) {
        stop_parcel_tool();
        loader->Log(mod_id, "Could not start the parcel tool: %s", error.what());
    }
}

bool draw_toolbar(uintptr_t site, uintptr_t settings, uintptr_t editor) noexcept {
    const auto original = reinterpret_cast<bool (*)(uintptr_t, uintptr_t, uintptr_t)>(original_toolbar);
    if (!enabled || !site || !editor) return original(site, settings, editor);
    auto* context = game_context();
    const auto bounds = site_bounds(site);
    if (!context || !context->WithinFrameScope || !bounds) return original(site, settings, editor);

    const GameImGui imgui(context);
    try {
        if (editor_site != site) {
            reset_parcel_editor();
            editor_site = site;
        }
        set_parcel_editor_site(site_path(site), local_sites_root());
    } catch (const std::exception&) {
        reset_parcel_editor();
    }
    if (parcel_tool_active() && *reinterpret_cast<int*>(editor + editor_tool_offset) != stock_select_tool)
        stop_parcel_tool();
    toolbar_editor = editor;
    const bool result = original(site, settings, editor);
    toolbar_editor = 0;
    last_toolbar_frame = context->FrameCount;

    if (!result && (parcel_tool_active() || show_parcels)) {
        const auto size = ImGui::GetIO().DisplaySize;
        if (size.x > 0 && size.y > 0) {
            Camera camera{site, editor + editor_camera_offset, size};
            const Viewport viewport{&camera, *bounds, &pick_ground, &project_ground, &draw_world_outline};
            try {
                if (parcel_tool_active()) {
                    const ParcelPanel panel = [&] {
                        const EditorWindowStyle style;
                        return draw_parcel_panel(*bounds);
                    }();
                    if (panel.open) draw_parcel_viewport(viewport, panel.blocks_viewport);
                    else restore_stock_tool(editor);
                }
                if (show_parcels && !parcel_tool_active()) draw_saved_parcel_outlines(viewport);
            } catch (const std::exception& error) {
                loader->Log(mod_id, "Could not draw the parcel tool: %s", error.what());
            }
        }
    }
    return result;
}

struct Hook {
    uint32_t call, target;
    void* replacement;
    void** original;
};

bool install_editor(const MLApi& api) {
    static_assert(IMGUI_VERSION_NUM == 19290);
    static_assert(offsetof(ImGuiContext, FrameCount) == 4 && offsetof(ImGuiContext, IO) == 0x30);
    if (api.version < 3 || !api.game_id || !api.game || !api.HookCall ||
        std::strcmp(api.game_id, target_build) != 0)
        return false;

    // Verify the exact code touching the private camera, event and ImGui layouts.
    if (!matches(api, 0x9F2895, std::array<uint8_t, 7>{0x48, 0x8D, 0x86, 0x00, 0xAC, 0x01, 0x00}) ||
        !matches(api, 0xA53993, std::array<uint8_t, 7>{0x48, 0x8D, 0x8F, 0x20, 0x5D, 0x00, 0x00}) ||
        !matches(api, 0xD1A84C, std::array<uint8_t, 8>{0xC5, 0xFA, 0x10, 0x99, 0x14, 0x5D, 0x00, 0x00}) ||
        !matches(api, 0x18403E0, std::array<uint8_t, 7>{0x48, 0x8B, 0x05, 0x41, 0xA3, 0xA7, 0x00}) ||
        !matches(api, 0x1836BC5, std::array<uint8_t, 16>{0x48, 0x8B, 0x15, 0xD4, 0x3B, 0xA8, 0x00, 0x48,
                                                       0x89, 0xCB, 0xFF, 0x15, 0xA3, 0xEA, 0x4E, 0x00}) ||
        !matches(api, 0x1836D21, std::array<uint8_t, 7>{0x48, 0xFF, 0x25, 0x48, 0xE9, 0x4E, 0x00}) ||
        !matches(api, 0x9F33DA, std::array<uint8_t, 8>{0x80, 0xBC, 0x24, 0x38, 0x05, 0x00, 0x00, 0x01}) ||
        !matches(api, pick_rva, std::array<uint8_t, 8>{0x55, 0x57, 0x56, 0x53, 0x48, 0x81, 0xEC, 0x68}) ||
        !matches(api, project_rva, std::array<uint8_t, 8>{0x57, 0x56, 0x53, 0x48, 0x81, 0xEC, 0x30, 0x01}) ||
        !matches(api, outline_rva, std::array<uint8_t, 8>{0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}) ||
        !matches(api, terrain_height_rva, std::array<uint8_t, 8>{0x48, 0x83, 0xEC, 0x28, 0xC5, 0xFA, 0x10, 0x05}) ||
        !matches(api, push_editor_window_style_rva,
                 std::array<uint8_t, 9>{0x48, 0x83, 0xEC, 0x28, 0xE8, 0xB7, 0xDC, 0x4B, 0x00}) ||
        !matches(api, pop_editor_window_style_rva,
                 std::array<uint8_t, 10>{0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x11, 0x74, 0x24, 0x20}) ||
        !matches(api, set_tool_rva, std::array<uint8_t, 8>{0x56, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89}))
        return false;

    const Hook hooks[] = {
        {begin_session_call, begin_session_target, reinterpret_cast<void*>(&begin_session), &original_begin_session},
        {toolbar_call, toolbar_target, reinterpret_cast<void*>(&draw_toolbar), &original_toolbar},
        {stock_button_call, stock_button_target, reinterpret_cast<void*>(&draw_stock_button), &original_stock_button},
        {mission_help_call, mission_help_target, reinterpret_cast<void*>(&draw_after_mission), &original_mission_help},
        {editor_event_call, editor_event_target, reinterpret_cast<void*>(&process_editor_event), &original_editor_event},
    };
    for (const Hook& hook : hooks) {
        // Editor Vehicles shares the session call. HookCall validates its original target even when chained.
        if (hook.call != begin_session_call && !calls(api, hook.call, hook.target)) return false;
    }

    loader = &api;
    native = {
        reinterpret_cast<NativeButton>(api.game + stock_button_target),
        reinterpret_cast<void (*)(float, float)>(api.game + 0x18493C0),
        reinterpret_cast<void (*)(uintptr_t, int)>(api.game + set_tool_rva),
        reinterpret_cast<NativePick>(api.game + pick_rva),
        reinterpret_cast<NativeProject>(api.game + project_rva),
        reinterpret_cast<NativeOutline>(api.game + outline_rva),
        reinterpret_cast<float (*)(uintptr_t, float, float, float)>(api.game + terrain_height_rva),
        reinterpret_cast<void (*)()>(api.game + push_editor_window_style_rva),
        reinterpret_cast<void (*)()>(api.game + pop_editor_window_style_rva),
    };
    for (const Hook& hook : hooks) {
        if (!api.HookCall(mod_id, hook.call, hook.target, hook.replacement, hook.original)) return false;
    }
    enabled = true;
    return true;
}

}

#ifndef LAND_OWNERSHIP_TEST
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        const auto* api = MLBind();
        if (api) {
            if (install_editor(*api))
                api->Log(mod_id, "Land Ownership native toolbar and viewport hooks installed for %s", target_build);
            else
                api->Log(mod_id, "Land Ownership editor unavailable on this build or the loader declined a hook");
            if (install_market(*api))
                api->Log(mod_id, "Land Ownership 0.1.41 pause map ready for %s. Gameplay requires Save Manager 0.1.9.", target_build);
            else
                api->Log(mod_id, "Land Ownership runtime unavailable on this build or the loader declined a hook");
        }
    }
    return TRUE;
}
#endif
