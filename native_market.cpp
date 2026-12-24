#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "modloader.h"
#include "market_map.hpp"
#include "native_economy.hpp"
#include "native_market.hpp"
#include "native_work.hpp"
#include "runtime_save.hpp"
#include "../save-manager/package/save_manager/save_manager_api.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <mutex>
#include <utility>

namespace land_ownership {
namespace {

constexpr char mod_id[] = "land_ownership";
constexpr char game_id[] = "8bc760ee0dcf";
constexpr uintptr_t online_offset = 0x163B8;
constexpr uintptr_t balance_offset = 0x114D0;
constexpr uintptr_t tick_offset = 0x174BC;
constexpr uintptr_t filename_offset = 0x5D20;
constexpr uintptr_t site_rect_offset = 0x2C20;
constexpr uintptr_t map_cell_size_offset = 0x3A24;
constexpr uintptr_t loaded_strings_offset = 0x3A8;
constexpr uintptr_t collected_strings_offset = 0x3C8;
constexpr uintptr_t reserve_strings_rva = 0x1AA6580;
constexpr uintptr_t construct_string_rva = 0x1CB3CE0;
constexpr uintptr_t terrain_height_rva = 0xB43CC0;
constexpr uint32_t pause_paint_call = 0x12B8150;
constexpr uint32_t pause_paint_rva = 0x12ED490;
constexpr size_t max_native_strings = 65'536;
constexpr size_t max_record_size = 65'536;
constexpr uintptr_t save_succeeded_offset = 0x508;
constexpr uint32_t save_writer_rva = 0x515A70;

// The outer single-player run owns the Site object on its stack. Binding its
// lifetime here keeps the API available throughout the native gameplay loop.
using Run = int (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                    uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                    uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
using VisitSite = void (*)(uintptr_t);
using FinishProfile = void* (*)(void*, int, size_t);
using Apply = void (*)(uintptr_t, uintptr_t, uintptr_t, float, uintptr_t);
using Collect = bool (*)(uintptr_t, uintptr_t, uintptr_t);
using SaveWriter = void (*)(uintptr_t, uintptr_t);
using Pause = int (*)(uintptr_t, unsigned, uintptr_t, bool, unsigned, unsigned,
                      uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, bool,
                      uintptr_t, uintptr_t, unsigned, uintptr_t);
// Win64 passes the stock map painter's two ImVec2 values as packed 8-byte arguments.
using PausePaint = int (*)(ImDrawList*, uintptr_t, uintptr_t, uint64_t, uint64_t, uintptr_t);

struct MapCache { ImTextureID texture; int width, height; };
static_assert(sizeof(MapCache) == 16 && offsetof(MapCache, width) == 8);

struct NativeRange { uintptr_t first; size_t count, capacity; };
struct NativeString { const char* data; size_t size; char local[16]; };
static_assert(sizeof(NativeString) == 0x20);
using ReserveStrings = void (*)(NativeRange*, size_t);
using ConstructString = void (*)(NativeString*, const char*, size_t);

struct PauseState {
    MarketMap map;
    RuntimeSite view_only;
    uintptr_t site = 0;
    int last_frame = -1;
    unsigned diagnostics = 0;
};

struct Session {
    RuntimeSite active;
    work::Site work_rules;
    SavedOwnership ownership;
    SavedOwnership resale;
    std::optional<SaveIdentity> identity;
    std::optional<economy::ProfileSnapshot> read_only_profile;
    bool durable_id = false;
#ifndef LAND_LEGACY_FIXTURE
    std::string session_id, playthrough;
    uint64_t revision = 0;
    uint64_t purchase_revision = 0;
    bool purchases_pending = false;
    bool blocked = false;
    bool imported = false;
    std::optional<RuntimeScope> runtime_scope;
    std::optional<work::Scope> work_scope;
#else
    bool legacy_checked = false;
    bool legacy_failed = false;
    bool awaiting_legacy_checkpoint = false;
    std::vector<std::string> loaded_records;
    std::string restore_error;
    uintptr_t loaded_site = 0;
#endif
    bool prepared = false;
    bool records_prepared = false;
#ifdef LAND_LEGACY_FIXTURE
    bool profile_loaded = false;
#endif
    PauseState pause;
};

const MLApi* api;
bool installed = false;
#ifdef LAND_LEGACY_FIXTURE
bool profile_available = false;
#endif
thread_local Session* session;
thread_local PauseState untracked_pause;
using framework::gui::Rect;
thread_local std::optional<Rect>* pause_map_anchor;
MarketMap::Height native_height;
ReserveStrings reserve_strings;
ConstructString construct_string;
void* original_run;
void* original_load;
void* original_tick;
#ifdef LAND_LEGACY_FIXTURE
void* original_finish_profile;
void* original_apply;
void* original_collect_now;
void* original_collect_async;
std::array<void*, 2> original_save_writers{};
bool save_observer_available = false;
std::mutex save_completion_mutex;
std::string watched_save_id;
bool watched_save_written = false;
#endif
void* original_pause;
void* original_pause_paint;
bool stock_cache_available = false;

bool copy_from(uintptr_t source, void* destination, size_t count) {
    SIZE_T used = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(source), destination, count, &used) &&
           used == count;
}

template<class T>
bool read_native(uintptr_t source, T& value) {
    return copy_from(source, &value, sizeof(T));
}

template<size_t N>
bool signature(const MLApi& loader, uintptr_t address, const std::array<uint8_t, N>& expected) {
    std::array<uint8_t, N> observed{};
    return read_native(reinterpret_cast<uintptr_t>(loader.game) + address, observed) && observed == expected;
}

uint64_t pack_vec(ImVec2 point) {
    uint64_t packed;
    static_assert(sizeof packed == sizeof point);
    std::memcpy(&packed, &point, sizeof packed);
    return packed;
}

ImVec2 unpack_vec(uint64_t packed) {
    std::array<float, 2> components;
    std::memcpy(components.data(), &packed, sizeof packed);
    return {components[0], components[1]};
}

int capture_pause_map(ImDrawList* draw, uintptr_t site, uintptr_t cache,
                      uint64_t origin_arg, uint64_t size_arg, uintptr_t markers) {
    if (pause_map_anchor) {
        const auto origin = unpack_vec(origin_arg);
        const auto size = unpack_vec(size_arg);
        if (std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(size.x) &&
            std::isfinite(size.y) && size.x > 0.0f && size.y > 0.0f)
            *pause_map_anchor = Rect{origin, {origin.x + size.x, origin.y + size.y}};
    }
    return reinterpret_cast<PausePaint>(original_pause_paint)(draw, site, cache, origin_arg, size_arg, markers);
}

void draw_stock_map(ImDrawList& draw, uintptr_t site, const StockMap& stock, ImVec2 min, ImVec2 max) {
    // The follow-up native hover/legend handler belongs to the small Escape map.
    reinterpret_cast<PausePaint>(original_pause_paint)(&draw, site, stock.cache, pack_vec(min),
                                                       pack_vec({max.x - min.x, max.y - min.y}), stock.markers);
}

std::optional<StockMap> stock_map(uintptr_t cache, uintptr_t markers, Bounds site) {
    MapCache native{};
    if (!stock_cache_available || !cache || !read_native(cache, native) || native.texture == ImTextureID_Invalid ||
        native.width <= 0 || native.height <= 0 || native.width > 16384 || native.height > 16384 ||
        site.max.x <= site.min.x || site.max.z <= site.min.z) return {};

    // Stock starts at min X/Z and samples both axes at the larger metres/pixel
    // ratio. Integer texture sizes can leave subpixel padding on one far edge.
    const double meters_per_pixel = std::max((site.max.x - site.min.x) / native.width,
                                             (site.max.z - site.min.z) / native.height);
    const Bounds raster{site.min, {site.min.x + meters_per_pixel * native.width,
                                  site.min.z + meters_per_pixel * native.height}};
    std::array<uintptr_t, 2> marker_range{};
    const bool use_painter = original_pause_paint && markers && read_native(markers, marker_range) &&
        (marker_range[1] == 0 || marker_range[0] != 0);
    return StockMap{raster, native.texture, cache, markers, use_painter ? &draw_stock_map : nullptr};
}

bool single_player(uintptr_t site) {
    uint8_t online = 1;
    return site && read_native(site + online_offset, online) && online == 0;
}

std::filesystem::path local_root() {
    wchar_t directory[MAX_PATH]{};
    const auto size = GetEnvironmentVariableW(L"APPDATA", directory, MAX_PATH);
    return size && size < MAX_PATH ? std::filesystem::path(directory) / L"Dirt Town" : std::filesystem::path{};
}

std::filesystem::path site_filename(uintptr_t site) {
    NativeString value{};
    if (!read_native(site + filename_offset, value) || !value.data || !value.size || value.size > 32767) return {};
    std::string bytes(value.size, '\0');
    if (!copy_from(reinterpret_cast<uintptr_t>(value.data), bytes.data(), bytes.size()) ||
        bytes.find('\0') != bytes.npos) return {};
    return std::filesystem::u8path(bytes).lexically_normal();
}

std::optional<Bounds> map_bounds(uintptr_t site) {
    struct CellRect { int x, z, width, depth; };
    CellRect rect{};
    float cell = 0.0f;
    if (!read_native(site + site_rect_offset, rect) || !read_native(site + map_cell_size_offset, cell) ||
        !std::isfinite(cell) || cell <= 0.0f || cell > 100.0f || rect.width <= 0 || rect.depth <= 0 ||
        rect.width > 262144 || rect.depth > 262144) return std::nullopt;
    const Bounds bounds{{rect.x * double(cell), rect.z * double(cell)},
        {(double(rect.x) + rect.width) * cell, (double(rect.z) + rect.depth) * cell}};
    for (double meters : {bounds.min.x, bounds.min.z, bounds.max.x, bounds.max.z}) {
        if (std::abs(meters) > 10'000'000.0) return std::nullopt;
    }
    return bounds;
}

std::filesystem::path player_directory() {
    return session->active.filename.parent_path().parent_path().parent_path() / L"player";
}

#ifdef LAND_LEGACY_FIXTURE
#include "tests/legacy_market.inl"
#else
#include "managed_land.inl"
#endif
void load_site(uintptr_t site) {
    if (installed) prepare_site(site);
    reinterpret_cast<VisitSite>(original_load)(site);
}

void tick_site(uintptr_t site) {
    if (installed) prepare_site(site);
    reinterpret_cast<VisitSite>(original_tick)(site);
    if (!installed || !session || session->active.site != site || !session->records_prepared ||
        session->work_rules.policy != WorkPolicy::fine || session->work_rules.window.id.empty()) return;
    auto& work = session->work_rules;
    uint32_t tick = 0;
    if (!read_native(site + tick_offset, tick) || !work.window.due(tick) ||
        (work.attempted_fine_at && tick - *work.attempted_fine_at < 5 * 60)) return;
    work.attempted_fine_at = tick;
    try {
        const double amount = work.window.assess(work.rates);
        if (amount == 0) {
            work.window = {};
            return;
        }
#ifdef LAND_LEGACY_FIXTURE
        if (!session->identity || !session->profile_loaded) return;
        const auto result = economy::charge_work_fine(site, session->identity->id, work.window.id,
                                                      amount, player_directory());
#else
        const auto result = charge_fine(site, work.window.id, amount);
#endif
        if (result != LO_OK && result != LO_ALREADY_SET) return;
        work.window = {};
        if (result == LO_OK && api->Toast) {
            const auto text = "Unauthorized land work fine: $" + std::to_string(static_cast<int>(amount));
            api->Toast(text.c_str());
        }
    } catch (const std::exception& error) {
        api->Log(mod_id, "Could not assess a land work fine: %s", error.what());
    }
}

#ifdef LAND_LEGACY_FIXTURE
#include "tests/legacy_checkpoint.inl"
#else
#endif
enum PauseDiagnostic : unsigned {
    pause_arrived = 1u, no_imgui_frame = 2u, no_map_bounds = 4u, minimap_anchor = 8u,
    paper_anchor = 16u, viewport_anchor = 32u, stock_left_pause = 64u, entered_map = 128u,
    pause_map_corner = 256u, native_map_painter = 512u, native_map_texture = 1024u, relief_map = 2048u,
};

bool first_pause_diagnostic(PauseState& pause, PauseDiagnostic condition) {
    if (pause.diagnostics & condition) return false;
    pause.diagnostics |= condition;
    return true;
}

RuntimeSite& prepare_pause_site(PauseState& pause, int frame) {
    if (pause.last_frame >= 0 && (frame > pause.last_frame + 1 || frame < pause.last_frame)) {
        pause.map.close();
        pause.view_only = {};
    }
    pause.last_frame = frame;
    if (session) {
        prepare_site(pause.site);
        return session->active;
    }

    // Some native views run outside the tracked single-player save loop. An
    // Escape callback can show geometry without creating a transaction scope.
    auto& preview = pause.view_only;
    if (!preview.site) {
        preview.site = pause.site;
        preview.problem = "This pause view has read-only parcel access.";
        if (const auto bounds = map_bounds(pause.site)) {
            preview.bounds = *bounds;
            try {
                const auto authored = SiteFile::open(site_filename(pause.site), local_root());
                preview.parcels = authored.parcels;
            } catch (const std::exception& error) {
                preview.problem = error.what();
            }
        } else {
            preview.problem = "The current site map could not be read.";
        }
    }
    return preview;
}

const ImGuiWindow* recent_window(const char* name, int oldest_frame, const ImGuiViewport& viewport) {
    const auto* window = ImGui::FindWindowByName(name);
    if (!window || window->LastFrameActive < oldest_frame || window->Hidden ||
        !std::isfinite(window->Pos.x) || !std::isfinite(window->Pos.y) ||
        window->Size.x < 1.0f || window->Size.y < 1.0f) return nullptr;
    const ImVec2 end{window->Pos.x + window->Size.x, window->Pos.y + window->Size.y};
    if (end.x <= viewport.WorkPos.x || end.y <= viewport.WorkPos.y ||
        window->Pos.x >= viewport.WorkPos.x + viewport.WorkSize.x ||
        window->Pos.y >= viewport.WorkPos.y + viewport.WorkSize.y) return nullptr;
    return window;
}

void show_map_button(PauseState& pause, RuntimeSite& site, const std::optional<Rect>& stock_anchor,
                     framework::gui::PaperTypography type) {
    namespace ui = framework::gui;
    const ui::PaperStyle theme(type);
    const auto& viewport = *ImGui::GetMainViewport();
    const int frame = ImGui::GetFrameCount();
    const auto* minimap = recent_window("minimap", frame - 1, viewport);
    const auto* paper = recent_window("esc card", frame, viewport);
    const auto text = ImGui::CalcTextSize("Parcels");
    const float scale = ui::paper_scale(type);
    const ImVec2 size{std::max(80.0f * scale, text.x + 24.0f * scale), ImGui::GetFrameHeight()};
    const float inset = 8.0f * scale;
    const float right = viewport.WorkPos.x + viewport.WorkSize.x - size.x - inset;
    const float bottom = viewport.WorkPos.y + viewport.WorkSize.y - size.y - inset;
    if (right < viewport.WorkPos.x || bottom < viewport.WorkPos.y) return;
    ImVec2 position{right, viewport.WorkPos.y + inset};
    auto anchor = viewport_anchor;
    if (stock_anchor && stock_anchor->max.x >= viewport.WorkPos.x && stock_anchor->min.x <= right &&
        stock_anchor->max.y >= viewport.WorkPos.y && stock_anchor->min.y <= bottom) {
        position = {stock_anchor->min.x + inset, stock_anchor->min.y + inset};
        anchor = pause_map_corner;
    } else if (minimap) {
        position = {minimap->Pos.x + inset, minimap->Pos.y + inset};
        anchor = minimap_anchor;
    } else if (paper) {
        position = {paper->Pos.x + paper->Size.x - size.x - inset, paper->Pos.y + inset};
        anchor = paper_anchor;
    }
    position.x = std::clamp(position.x, viewport.WorkPos.x, right);
    position.y = std::clamp(position.y, viewport.WorkPos.y, bottom);
    if (first_pause_diagnostic(pause, anchor))
        api->Log(mod_id, "Parcels pause control: anchor=%s x=%.0f y=%.0f",
                 anchor == pause_map_corner ? "native Escape map" : anchor == minimap_anchor ? "native minimap" :
                 anchor == paper_anchor ? "Escape card" : "viewport edge",
                 position.x, position.y);

    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing;
    const float ring = ui::paper_button_outset();
    ImGui::SetNextWindowPos({position.x - ring, position.y - ring});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ring, ring));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.0f);
    bool clicked = false;
    if (ImGui::Begin("##land_ownership_minimap_button", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        clicked = ui::paper_button("Parcels", size);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    if (clicked) {
        pause.map.open(site, native_height);
        if (first_pause_diagnostic(pause, entered_map))
            api->Log(mod_id, "Parcels pause control opened the map.");
    }
}

void draw_expanded_map(PauseState& pause, RuntimeSite& current, uintptr_t cache, uintptr_t markers,
                       framework::gui::PaperTypography type) {
    const auto stock = stock_map(cache, markers, current.bounds);
    const auto source = stock ? (stock->paint ? native_map_painter : native_map_texture) : relief_map;
    if (first_pause_diagnostic(pause, source))
        api->Log(mod_id, "Expanded Parcels map: background=%s",
                 source == native_map_painter ? "native Escape map and annotations" :
                 source == native_map_texture ? "native Escape map texture" : "fallback terrain relief");
    pause.map.draw(current, stock ? &*stock : nullptr, type);
}

int draw_pause(uintptr_t site, unsigned a, uintptr_t b, bool c, unsigned d, unsigned e,
               uintptr_t f, uintptr_t g, uintptr_t h, uintptr_t i, uintptr_t j, bool k,
               uintptr_t l, uintptr_t m, unsigned n, uintptr_t o) {
    std::optional<Rect> stock_anchor;
    const auto stock = [&] {
        struct CaptureScope {
            explicit CaptureScope(std::optional<Rect>& anchor) : previous(std::exchange(pause_map_anchor, &anchor)) {}
            ~CaptureScope() { pause_map_anchor = previous; }
            std::optional<Rect>* previous;
        } capture(stock_anchor);
        return reinterpret_cast<Pause>(original_pause)(site, a, b, c, d, e, f, g, h, i, j, k, l, m, n, o);
    };
    if (!installed) return stock();
    auto& pause = session ? session->pause : untracked_pause;
    if (pause.site != site) {
        pause = {};
        pause.site = site;
    }
    const bool offline = single_player(site);
    if (first_pause_diagnostic(pause, pause_arrived))
        api->Log(mod_id, "Escape menu hook reached: site=%s session=%s single-player=%s",
                 site ? "available" : "missing", session ? "tracked" : "absent", offline ? "yes" : "no");
    if (!offline) {
        pause.map.close();
        return stock();
    }
    if (pause.map.visible()) {
        const auto frame = framework::gui::capture(*api);
        const framework::gui::FrameScope scope(frame);
        if (scope) {
            auto& current = prepare_pause_site(pause, ImGui::GetFrameCount());
            if (pause.map.visible()) {
                draw_expanded_map(pause, current, f, h, framework::gui::paper_typography(frame));
                return 0; // The stock pause caller leaves the game paused for result zero.
            }
        }
    }
    const int result = stock();
    if (result != 0) {
        if (first_pause_diagnostic(pause, stock_left_pause))
            api->Log(mod_id, "Escape menu returned native action %d before drawing the Parcels control.", result);
        pause.map.close();
        return result;
    }
    const auto frame = framework::gui::capture(*api);
    const framework::gui::FrameScope scope(frame);
    if (!scope) {
        if (first_pause_diagnostic(pause, no_imgui_frame))
            api->Log(mod_id, "Escape menu reached but the shared ImGui frame was unavailable.");
        return result;
    }
    try {
        auto& current = prepare_pause_site(pause, ImGui::GetFrameCount());
        if (pause.map.visible()) {
            // On paths exposing ImGui only after the stock menu, cover it in
            // the same frame instead of dropping an already-open parcel map.
            draw_expanded_map(pause, current, f, h, framework::gui::paper_typography(frame));
            return result;
        }
        if (current.bounds.max.x <= current.bounds.min.x && first_pause_diagnostic(pause, no_map_bounds))
            api->Log(mod_id, "Escape menu has no valid terrain bounds. The Parcels control remains available.");
        show_map_button(pause, current, stock_anchor, framework::gui::paper_typography(frame));
    } catch (const std::exception& error) {
        pause.map.close();
        api->Log(mod_id, "Could not open the parcel map: %s", error.what());
    }
    return result;
}

}

#ifndef LAND_LEGACY_FIXTURE
extern "C" __declspec(dllexport) const SMProvider* SMGetProvider(const SMApi* runtime) {
    if (!installed || !runtime || runtime->version != SM_API_VERSION ||
        runtime->size < sizeof(SMApiWithSite) || !runtime->context || !runtime->read ||
        !runtime->commit || !runtime->generate_id) return nullptr;
    const auto* extended = reinterpret_cast<const SMApiWithSite*>(runtime);
    if (!extended->launch.launch_info || !extended->fail_site) return nullptr;
    manager = &extended->launch;
    report_failure = extended->fail_site;
    return &land_provider.base;
}
#endif

bool install_market(const MLApi& loader) {
    static_assert(IMGUI_VERSION_NUM == 19290);
    if (loader.version < 3 || !loader.game || !loader.game_id || !loader.HookCall ||
        std::strcmp(loader.game_id, game_id) != 0) return false;
    if (!signature(loader, construct_string_rva, std::array<uint8_t, 12>{
            0x56,0x53,0x48,0x83,0xEC,0x38,0x48,0x89,0xCE,0x4C,0x89,0xC3}) ||
        !signature(loader, reserve_strings_rva, std::array<uint8_t, 16>{
            0x41,0x54,0x55,0x57,0x56,0x53,0x48,0x83,0xEC,0x20,0x48,0x89,0xD0,0x48,0x89,0xCE}) ||
        !signature(loader, 0x10DB1EE, std::array<uint8_t, 16>{
            0x8B,0x85,0xBC,0x74,0x01,0x00,0x48,0x8B,0x95,0xC0,0x31,0x00,0x00,0x89,0x47,0x48}) ||
        !signature(loader, 0x10DDC1A, std::array<uint8_t, 14>{
            0x4C,0x8B,0xAD,0x88,0x14,0x01,0x00,0x48,0x8D,0x9D,0x78,0x14,0x01,0x00}) ||
        !signature(loader, 0x10E5B23, std::array<uint8_t, 14>{
            0x49,0x8B,0x86,0xB0,0x03,0x00,0x00,0x49,0x8B,0x9E,0xA8,0x03,0x00,0x00}) ||
        !signature(loader, terrain_height_rva, std::array<uint8_t, 12>{
            0x48,0x83,0xEC,0x28,0xC5,0xFA,0x10,0x05,0xF4,0xB4,0x2B,0x01}) ||
        !signature(loader, 0xB85282, std::array<uint8_t, 8>{
            0xC5,0xFA,0x10,0xBE,0x24,0x3A,0x00,0x00}) ||
        !signature(loader, 0x96A4A2, std::array<uint8_t, 9>{
            0xC4,0xC1,0x7B,0x11,0x86,0xD0,0x14,0x01,0x00})) return false;

    api = &loader;
    native_height = reinterpret_cast<MarketMap::Height>(loader.game + terrain_height_rva);
#ifdef LAND_LEGACY_FIXTURE
    reserve_strings = reinterpret_cast<ReserveStrings>(loader.game + reserve_strings_rva);
    construct_string = reinterpret_cast<ConstructString>(loader.game + construct_string_rva);
#endif
    const struct Hook { uint32_t call, target; void* replacement; void** original; } hooks[]{
#ifdef LAND_LEGACY_FIXTURE
        {0x99206C, 0x969D30, reinterpret_cast<void*>(&run_site), &original_run},
        {0xFD1281, 0x10E3150, reinterpret_cast<void*>(&apply_save), &original_apply},
#endif
        {0xFCF1CD, 0xE97740, reinterpret_cast<void*>(&load_site), &original_load},
        {0x11B0B16, 0xE97740, reinterpret_cast<void*>(&tick_site), &original_tick},
#ifdef LAND_LEGACY_FIXTURE
        {0x96A4AB, 0x19CFCF8, reinterpret_cast<void*>(&finish_profile), &original_finish_profile},
        {0x10E0365, 0x10DB020, reinterpret_cast<void*>(&collect_now), &original_collect_now},
        {0x10E0A73, 0x10DB020, reinterpret_cast<void*>(&collect_async), &original_collect_async},
#endif
        {0x12BA003, 0x12B2A30, reinterpret_cast<void*>(&draw_pause), &original_pause},
    };
    for (const auto& hook : hooks) {
        if (!loader.HookCall(mod_id, hook.call, hook.target, hook.replacement, hook.original)) return false;
    }
    stock_cache_available = signature(loader, 0x12B8105, std::array<uint8_t, 16>{
        0x48,0x8B,0xB4,0x24,0x60,0x06,0x00,0x00,0x4C,0x8B,0x84,0x24,0x50,0x06,0x00,0x00}) &&
        signature(loader, 0xB876A0, std::array<uint8_t, 6>{0x89,0x7B,0x08,0x89,0x6B,0x0C}) &&
        signature(loader, 0xB85460, std::array<uint8_t, 21>{
            0xC5,0xFA,0x5E,0xC1,0xC4,0xC1,0xCA,0x2A,0xCE,0xC5,0xF2,0x59,0xCF,0xC5,0xF2,0x5E,0xCA,
            0xC5,0xFA,0x5F,0xF9});
    if (stock_cache_available && signature(loader, pause_paint_rva, std::array<uint8_t, 12>{
            0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x55,0x57,0x56,0x53}) &&
        !loader.HookCall(mod_id, pause_paint_call, pause_paint_rva, reinterpret_cast<void*>(&capture_pause_map),
                         &original_pause_paint)) original_pause_paint = nullptr;
#ifdef LAND_LEGACY_FIXTURE
    profile_available = economy::install(loader);
#endif
    if (!work::install(loader) && loader.Log)
        loader.Log(mod_id, "Terrain work enforcement is unavailable for this game session.");
#ifdef LAND_LEGACY_FIXTURE
    const bool sync_writer = signature(loader, 0x515E03, std::array<uint8_t, 17>{
        0x48,0x89,0xAB,0x28,0x05,0x00,0x00,0xC5,0xF9,0x14,0xC1,0x88,0x83,0x08,0x05,0x00,0x00});
    if (profile_available && sync_writer) {
        const bool sync = loader.HookCall(mod_id, 0x10E03A8, save_writer_rva,
            reinterpret_cast<void*>(&write_checkpoint<0>), &original_save_writers[0]) != 0;
        const bool async = loader.HookCall(mod_id, 0x10BF964, save_writer_rva,
            reinterpret_cast<void*>(&write_checkpoint<1>), &original_save_writers[1]) != 0;
        save_observer_available = sync || async;
    }
#endif
    installed = true;
    return true;
}

}
