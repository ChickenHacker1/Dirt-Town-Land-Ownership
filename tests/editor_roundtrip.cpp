#define LAND_OWNERSHIP_TEST
#include "../native_editor.cpp"
#include "../parcel_geometry.hpp"
#include "../../../shared-gui/editor.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace {

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool has_draw_color(const ImGuiWindow& window, ImU32 color) {
    const auto& vertices = window.DrawList->VtxBuffer;
    return std::any_of(vertices.begin(), vertices.end(), [color](const ImDrawVert& vertex) {
        return vertex.col == color;
    });
}

template<class Operation>
void expect_error(Operation operation) {
    try {
        operation();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("Expected the operation to fail.");
}

void write_text(const fs::path& file, const char* text) {
    std::ofstream out(file, std::ios::binary);
    out << text;
    check(static_cast<bool>(out), "Could not write fixture.");
}

struct Fixture {
    fs::path directory;
    fs::path root;
    fs::path site;
    fs::path other_site;

    Fixture() {
        const auto temp = fs::temp_directory_path();
        wchar_t name[MAX_PATH]{};
        check(GetTempFileNameW(temp.c_str(), L"LND", 0, name) != 0, "Could not allocate a test directory.");
        check(DeleteFileW(name) != 0, "Could not prepare the test directory.");
        directory = name;
        check(fs::create_directory(directory), "Test directory already existed.");
        root = directory / L"Dirt Town";
        site = root / L"123" / L"sites" / L"parcel_test" / L"parcel_test.toml";
        other_site = site.parent_path().parent_path() / L"parcel_other" / L"parcel_other.toml";
        fs::create_directories(site.parent_path());
        write_text(site, "[site]\ncells = 128\ncell_size = 1\n");
        check(SetEnvironmentVariableW(L"APPDATA", directory.c_str()) != 0, "Could not redirect the test profile.");
    }

    ~Fixture() {
        std::error_code error;
        for (const auto& filename : {other_site, site}) {
            const auto folder = filename.parent_path();
            for (const auto& entry : fs::directory_iterator(folder, error))
                fs::remove(entry.path(), error);
            fs::remove(folder, error);
        }
        const auto folder = site.parent_path().parent_path();
        for (auto part = folder; part != directory && part.has_parent_path(); part = part.parent_path())
            fs::remove(part, error);
        fs::remove(directory, error);
    }
};

struct MappedImage {
    HANDLE file;
    HANDLE mapping;
    uint8_t* base;

    explicit MappedImage(const wchar_t* name)
        : file(CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)),
          mapping(CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr)),
          base(static_cast<uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0))) {
        check(base, "Could not map the installed game image.");
    }

    ~MappedImage() {
        UnmapViewOfFile(base);
        CloseHandle(mapping);
        CloseHandle(file);
    }

    template<class T>
    void set(uintptr_t rva, const T& value) {
        DWORD previous = 0;
        check(VirtualProtect(base + rva, sizeof(value), PAGE_WRITECOPY, &previous) != 0,
              "Could not make a private copy of the test page.");
        std::memcpy(base + rva, &value, sizeof(T));
    }

    void bind_math_and_memory() {
        // The image is mapped without running the game or resolving its imports.
        set(0x22C5058, &std::free);
        set(0x22C5060, &std::malloc);
        set(0x22C50B0, static_cast<double (*)(double, double)>(&std::hypot));
        set(0x22C5120, static_cast<float (*)(float)>(&std::cos));
        set(0x22C5238, static_cast<float (*)(float)>(&std::sin));
        set(0x22C5260, static_cast<float (*)(float)>(&std::tan));
        set(0x22C52B0, &std::memcpy);
    }
};

void no_physics_hit() {}

struct NativeSite {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x6000);
    std::vector<uint8_t> editor = std::vector<uint8_t>(0x1B000);
    std::string filename;
    std::array<float, 32 * 32> heights{};
    std::array<uintptr_t, 3> empty_chunk{};
    std::array<uintptr_t, 3> query_vtable{};
    uintptr_t query_object = 0;
    std::array<uintptr_t, 38> physics_collection{};
    std::array<uintptr_t, 8> physics{};

    explicit NativeSite(const fs::path& path) {
        open(path);
        put(bytes, site_rect_offset, std::array<int, 4>{0, 0, 128, 128});
        put(bytes, cell_size_offset, 1.0f);
        put(bytes, 0x3A24, 4.0f);
        put(bytes, 0x3978 + 0x9C, 32);
        put(bytes, 0x3978 + 0xA4, 1);
        put(bytes, 0x3978 + 0x120, heights.data());
        put(bytes, 0x3978 + 0x238, empty_chunk.data());

        // An empty collision query lets the native picker fall through to its
        // terrain ray. The mapped picker, projection and outline are real code.
        query_vtable[2] = reinterpret_cast<uintptr_t>(&no_physics_hit);
        query_object = reinterpret_cast<uintptr_t>(query_vtable.data());
        physics_collection[0x128 / 8] = reinterpret_cast<uintptr_t>(&query_object);
        physics[0x38 / 8] = reinterpret_cast<uintptr_t>(physics_collection.data());
        put(bytes, 0x4A40 + 0x28, physics.data());

        put(editor, editor_camera_offset, NativePoint{54, 140, 64, 0});
        put(editor, editor_camera_offset + 0x24, -1.45f);
        put(editor, editor_camera_offset + 0x28, 60.0f);
        put(editor, editor_tool_offset, 0);
        put(editor, editor_card_offset, 2);
    }

    void open(const fs::path& path) {
        filename = path.u8string();
        put(bytes, filename_offset, filename.data());
        put(bytes, filename_offset + 8, filename.size());
    }

    uintptr_t site_ptr() const { return reinterpret_cast<uintptr_t>(bytes.data()); }
    uintptr_t editor_ptr() const { return reinterpret_cast<uintptr_t>(editor.data()); }

    template<class T>
    static void put(std::vector<uint8_t>& storage, size_t offset, const T& value) {
        std::memcpy(storage.data() + offset, &value, sizeof(value));
    }
};

using ToolbarFn = bool (*)(uintptr_t, uintptr_t, uintptr_t);
using TooltipFn = void (*)(const char*);
using EventFn = bool (*)(MouseEvent*);
using BeginFn = void* (*)();

constexpr char panel_name[] = "Parcels###land_ownership_panel";
ToolbarFn toolbar_hook;
NativeButton stock_button_hook;
TooltipFn tooltip_hook;
EventFn event_hook;
BeginFn begin_hook;
ImVec2 parcel_button;
ImVec2 select_button;
ImVec2 sculpt_button;
ImVec2 mission_button;
ImVec2 show_parcels_checkbox;
ImVec2 history_button;
bool history_visible;
bool stock_highlighted;
bool framework_click_seen;
int registered;
uint32_t rejected_hook;
int native_tool_transitions;
NativeOutline real_outline;
NativePick real_pick;
int rendered_native_outlines;
int terrain_picks;

struct OutlineEndpoints {
    ImVec2 first;
    ImVec2 last;
    size_t count;
};

std::optional<OutlineEndpoints> rendered_draft;
std::optional<OutlineEndpoints> rendered_preview;
std::optional<OutlineEndpoints> rendered_selection;
std::vector<ImVec2> rendered_selected_points;
std::vector<std::pair<ImU32, OutlineEndpoints>> rendered_saved_outlines;

bool button_fixture(const char* label, int, bool selected, float, uintptr_t, int) {
    const bool clicked = ImGui::Button(label);
    const auto rect = ImGui::GetCurrentContext()->LastItemData.Rect.GetCenter();
    if (std::strcmp(label, "Parcels") == 0) parcel_button = rect;
    if (std::strcmp(label, "Select") == 0) {
        select_button = rect;
        stock_highlighted = selected;
    }
    if (std::strcmp(label, "Sculpt") == 0) sculpt_button = rect;
    return clicked;
}

bool track_native_pick(uintptr_t site, uintptr_t camera, float x, float y, float width, float height,
                       NativePoint* hit, void* filter) {
    ++terrain_picks;
    return real_pick(site, camera, x, y, width, height, hit, filter);
}

void tool_fixture(uintptr_t editor, int tool) {
    *reinterpret_cast<int*>(editor + editor_tool_offset) = tool;
    ++native_tool_transitions;
}

void track_native_outline(uintptr_t site, uintptr_t camera, uint64_t size, const NativePointList* line,
                          ImU32 color, float thickness, float height, bool open, float spacing) {
    const auto* draw = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
    const int before = draw->VtxBuffer.Size;
    real_outline(site, camera, size, line, color, thickness, height, open, spacing);
    if (draw->VtxBuffer.Size <= before) return;
    ++rendered_native_outlines;
    const OutlineEndpoints endpoints{*line->first, line->first[line->count - 1], line->count};
    if (open) {
        if (endpoints.count == 2) rendered_preview = endpoints;
        else rendered_draft = endpoints;
    } else if (color == IM_COL32(255, 217, 125, 255) || color == IM_COL32(255, 114, 103, 255) ||
               color == IM_COL32(255, 247, 215, 255)) {
        rendered_selection = endpoints;
        rendered_selected_points.assign(line->first, line->first + line->count);
    } else {
        rendered_saved_outlines.emplace_back(color, endpoints);
    }
}

bool toolbar_fixture(uintptr_t site, uintptr_t settings, uintptr_t editor) {
    check(site && editor && settings == 22, "The hook did not forward the native toolbar arguments.");
    ImGui::SetNextWindowPos({0, 800}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({1200, 160}, ImGuiCond_Always);
    ImGui::Begin("edit bar", nullptr, ImGuiWindowFlags_NoTitleBar);
    if (stock_button_hook("Select", 0, true, 0.7f, 0, 0))
        tool_fixture(editor, stock_select_tool);
    ImGui::SameLine();
    if (stock_button_hook("Sculpt", 0, false, 0.7f, 0, 0)) tool_fixture(editor, 2);
    ImGui::SameLine();
    ImGui::Button("Mission");
    tooltip_hook("Native Mission help");
    const auto& item = ImGui::GetCurrentContext()->LastItemData;
    check(item.ID == ImGui::GetID("Show parcels"), "The native toolbar has no Show parcels checkbox.");
    show_parcels_checkbox = item.Rect.GetCenter();
    ImGui::SameLine();
    if (ImGui::Button("History")) history_visible = !history_visible;
    history_button = ImGui::GetCurrentContext()->LastItemData.Rect.GetCenter();
    ImGui::End();
    return false;
}

bool event_fixture(MouseEvent* e) {
    framework_click_seen = e->button == left_mouse_button &&
                           (e->type == mouse_button_down || e->type == mouse_button_up);
    if (e->type == mouse_button_down || e->type == mouse_button_up)
        ImGui::GetIO().AddMouseButtonEvent(e->button == left_mouse_button ? ImGuiMouseButton_Left : ImGuiMouseButton_Right,
                                          e->type == mouse_button_down);
    return framework_click_seen;
}

int test_hook(const char* mod, uint32_t call, uint32_t, void* hook, void** original) {
    check(std::strcmp(mod, "land_ownership") == 0, "Wrong module ID.");
    if (call == rejected_hook) return 0;
    ++registered;
    switch (call) {
    case begin_session_call:
        begin_hook = reinterpret_cast<BeginFn>(hook);
        *original = reinterpret_cast<void*>(+[]() -> void* { return &ImGui::GetIO(); });
        break;
    case toolbar_call:
        toolbar_hook = reinterpret_cast<ToolbarFn>(hook);
        *original = reinterpret_cast<void*>(&toolbar_fixture);
        break;
    case stock_button_call:
        stock_button_hook = reinterpret_cast<NativeButton>(hook);
        *original = reinterpret_cast<void*>(&button_fixture);
        break;
    case mission_help_call:
        tooltip_hook = reinterpret_cast<TooltipFn>(hook);
        *original = reinterpret_cast<void*>(+[](const char*) {});
        break;
    case editor_event_call:
        event_hook = reinterpret_cast<EventFn>(hook);
        *original = reinterpret_cast<void*>(&event_fixture);
        break;
    default:
        return 0;
    }
    return 1;
}

void test_log(const char*, const char* format, ...) {
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
}

uint8_t* diagnostic_image;

LONG CALLBACK report_access_fault(EXCEPTION_POINTERS* fault) {
    if (fault->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        const auto address = fault->ContextRecord->Rip;
        const auto base = reinterpret_cast<uintptr_t>(diagnostic_image);
        if (address >= base && address - base < 0x2300000) {
            fprintf(stderr, "Native fixture fault at dirttown.exe+0x%llx, address 0x%llx\n",
                    address - base, fault->ExceptionRecord->ExceptionInformation[1]);
        } else {
            fprintf(stderr, "Fixture fault at test exe+0x%llx, address 0x%llx\n",
                    address - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)),
                    fault->ExceptionRecord->ExceptionInformation[1]);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

struct Ui {
    NativeSite& site;
    ImGuiContext* context;
    ImGuiStyle editor_style;
    std::optional<ImVec2> mission_position;

    explicit Ui(NativeSite& fixture, MappedImage& game) : site(fixture), context(ImGui::CreateContext()) {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1200, 960};
        io.DeltaTime = 1.0f / 60.0f;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        game.set(imgui_context_rva, context);
        ImGuiMemAllocFunc alloc;
        ImGuiMemFreeFunc free;
        void* user;
        ImGui::GetAllocatorFunctions(&alloc, &free, &user);
        game.set(imgui_alloc_rva, alloc);
        game.set(imgui_free_rva, free);
        game.set(imgui_allocator_user_rva, user);
        // Supply the real native style functions with the style snapshots that
        // the game normally sets up before the editor runs.
        static_assert(sizeof(ImGuiStyle) == 0x558);
        ImGui::StyleColorsDark(&editor_style);
        editor_style.WindowRounding = 6.0f;
        editor_style.Colors[ImGuiCol_WindowBg] = {0.10f, 0.14f, 0.21f, 0.94f};
        editor_style.Colors[ImGuiCol_PopupBg] = {0.12f, 0.17f, 0.25f, 0.96f};
        editor_style.Colors[ImGuiCol_NavCursor] = {0.64f, 0.82f, 1.0f, 1.0f};
        game.set(0x2097300, ImGui::GetStyle());
        game.set(0x2097DC0, editor_style);
        game.set(0x20972F0, static_cast<ImFont*>(nullptr));
        check(begin_hook() == &io, "The entry hook must preserve the editor's ImGui IO.");
    }

    ~Ui() { ImGui::DestroyContext(context); }

    std::string panel_text;
    bool capture_text = false;
    void frame() {
        rendered_draft.reset();
        rendered_preview.reset();
        rendered_selection.reset();
        rendered_selected_points.clear();
        rendered_saved_outlines.clear();
        terrain_picks = 0;
        ImGui::NewFrame();
        const auto stock_style = ImGui::GetStyle();
        const int stock_color_stack = ImGui::GetCurrentContext()->ColorStack.Size;
        const int stock_style_stack = ImGui::GetCurrentContext()->StyleVarStack.Size;
        const int stock_font_stack = ImGui::GetCurrentContext()->FontStack.Size;
        const auto stock_config = ImGui::GetIO().ConfigFlags;
        if (capture_text) ImGui::LogToBuffer(0);
        check(!toolbar_hook(site.site_ptr(), 22, site.editor_ptr()), "The toolbar changed the native return value.");
        if (capture_text) {
            panel_text = context->LogBuffer.c_str();
            ImGui::LogFinish();
        }
        const auto& restored_style = ImGui::GetStyle();
        check(std::memcmp(restored_style.Colors, stock_style.Colors, sizeof stock_style.Colors) == 0 &&
              restored_style.WindowRounding == stock_style.WindowRounding &&
              ImGui::GetCurrentContext()->ColorStack.Size == stock_color_stack &&
              ImGui::GetCurrentContext()->StyleVarStack.Size == stock_style_stack &&
              ImGui::GetCurrentContext()->FontStack.Size == stock_font_stack &&
              ImGui::GetIO().ConfigFlags == stock_config, "The parcel panel changed native editor styling or configuration.");
        if (mission_position) {
            const EditorWindowStyle style;
            ImGui::SetNextWindowPos(*mission_position, ImGuiCond_Always);
            ImGui::SetNextWindowSize({175, 88}, ImGuiCond_Always);
            ImGui::Begin("Mission");
            ImGui::Button("Mission controls");
            mission_button = ImGui::GetCurrentContext()->LastItemData.Rect.GetCenter();
            ImGui::End();
        }
        ImGui::Render();
    }

    void move(ImVec2 point) {
        ImGui::GetIO().AddMousePosEvent(point.x, point.y);
        frame();
    }

    void mouse(bool down, bool expect_consumed, uint8_t button = left_mouse_button) {
        MouseEvent event{down ? mouse_button_down : mouse_button_up, {}, button};
        event_hook(&event);
        check((event.type == 0) == expect_consumed, "The editor did not route mouse input correctly.");
        if (button == left_mouse_button) check(framework_click_seen, "ImGui lost a parcel click.");
        frame();
    }

    void click(ImVec2 point, bool expect_consumed) {
        move(point);
        mouse(true, expect_consumed);
        mouse(false, expect_consumed);
    }

    void press_key(ImGuiKey key, bool ctrl = false) {
        auto& io = ImGui::GetIO();
        if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(key, true);
        frame();
        io.AddKeyEvent(key, false);
        if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, false);
        frame();
    }

    void type(const char* text) {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame();
    }

    ImGuiWindow& panel() const {
        auto* window = ImGui::FindWindowByName(panel_name);
        check(window && window->Active, "The Parcels panel is not open.");
        return *window;
    }

    ImU32 editor_color(ImGuiCol color) const { return ImGui::GetColorU32(editor_style.Colors[color]); }

    ImVec2 controls(float x = 12.0f, int row = 0) const {
        const auto& window = panel();
        const auto& style = ImGui::GetStyle();
        const float height = window.FontRefSize + 2.0f * style.FramePadding.y;
        return {window.DC.CursorStartPos.x + x,
                window.DC.CursorStartPos.y + height * 0.5f + row * (height + style.ItemSpacing.y)};
    }

    void drag_title(ImVec2 delta) {
        const auto& window = panel();
        const ImVec2 title{window.Pos.x + window.Size.x * 0.5f, window.Pos.y + window.TitleBarHeight * 0.5f};
        move(title);
        mouse(true, true);
        move({title.x + delta.x, title.y + delta.y});
        mouse(false, true);
    }

    void close_panel() {
        const auto& window = panel();
        const float inset = ImGui::GetStyle().FramePadding.x + window.FontRefSize * 0.5f;
        click({window.Pos.x + window.Size.x - inset, window.Pos.y + window.TitleBarHeight * 0.5f}, true);
        frame();
    }

    Camera camera() const { return {site.site_ptr(), site.editor_ptr() + editor_camera_offset, ImGui::GetIO().DisplaySize}; }

    ImVec2 pixel(Point world) const {
        auto view = camera();
        const auto screen = project_ground(&view, world);
        if (!screen || screen->x <= 5 || screen->x >= 1195 || screen->y <= 5 || screen->y >= 770) {
            fprintf(stderr, "Fixture point [%.2f, %.2f] projected to [%.2f, %.2f].\n",
                    world.x, world.z, screen ? screen->x : -1.0f, screen ? screen->y : -1.0f);
            throw std::runtime_error("The native camera did not project the test point into the viewport.");
        }
        return *screen;
    }
};

bool same_position(ImVec2 a, ImVec2 b) {
    return a.x == b.x && a.y == b.y;
}

Boundary rect(double min_x, double min_z, double max_x, double max_z) {
    return {{min_x, min_z}, {max_x, min_z}, {max_x, max_z}, {min_x, max_z}};
}

void load_fixture_parcels(Ui& ui, const Fixture& fixture, std::vector<Parcel> entries) {
    auto file = SiteFile::open(fixture.site, fixture.root);
    file.parcels.entries = std::move(entries);
    for (const auto& parcel : file.parcels.entries)
        file.parcels.next_id = std::max(file.parcels.next_id, parcel.id + 1);
    file.save();
    begin_hook();
    ui.frame();
    ui.click(parcel_button, false);
}

void cancel_boundary(Ui& ui, bool reshape = false) {
    const auto& style = ImGui::GetStyle();
    const float x = ImGui::CalcTextSize(reshape ? "Apply boundary" : "Finish parcel").x +
                    ImGui::CalcTextSize(reshape ? "Remove corner" : "Undo corner").x +
                    4.0f * style.FramePadding.x + 2.0f * style.ItemSpacing.x + 10.0f;
    ui.click(ui.controls(x), true);
}

void test_panel_input(Ui& ui) {
    const auto& panel = ui.panel();
    const ImVec2 initial = panel.Pos;
    const ImVec2 initial_size = panel.Size;
    const auto destination = ui.pixel({65, 55});
    ui.drag_title({destination.x - initial.x - 25.0f, destination.y - initial.y - 55.0f});
    const ImVec2 moved = ui.panel().Pos;
    check(std::hypot(moved.x - initial.x, moved.y - initial.y) > 100.0f, "The tool panel did not move.");
    ui.click({moved.x + 25.0f, moved.y + 55.0f}, true);
    check(rendered_draft && rendered_draft->count == 3 && !rendered_preview,
          "Dragging or clicking the Parcels panel reached the terrain.");

    ui.drag_title({initial.x - moved.x, initial.y - moved.y});
    check(std::hypot(ui.panel().Pos.x - initial.x, ui.panel().Pos.y - initial.y) < 3.0f,
          "The panel could not be moved back to the edge.");

    const auto resize = [&](ImVec2 delta) {
        const ImVec2 grip{panel.Pos.x + panel.Size.x - 4.0f, panel.Pos.y + panel.Size.y - 4.0f};
        ui.move(grip);
        ui.mouse(true, true);
        ui.move({grip.x + delta.x, grip.y + delta.y});
        ui.mouse(false, true);
    };
    resize({40.0f, 30.0f});
    check(panel.Size.x > initial_size.x + 20.0f && panel.Size.y > initial_size.y + 20.0f,
          "The host-styled editor panel did not resize.");
    resize({initial_size.x - panel.Size.x, initial_size.y - panel.Size.y});

    const ImVec2 collapse{panel.Pos.x + ui.editor_style.FramePadding.x + panel.FontRefSize * 0.5f,
                          panel.Pos.y + panel.TitleBarHeight * 0.5f};
    ui.click(collapse, true);
    ui.frame();
    check(panel.Collapsed, "The host-styled editor panel did not collapse.");
    ui.click(collapse, true);
    ui.frame();
    check(!panel.Collapsed && rendered_draft && rendered_draft->count == 3,
          "Restoring or resizing the panel changed the draft on the terrain.");

    ui.mission_position = ImVec2{destination.x - 25.0f, destination.y - 40.0f};
    ui.frame();
    ui.click(mission_button, true);
    check(rendered_draft && rendered_draft->count == 3 && !rendered_preview,
          "Clicking the native-window fixture reached the terrain.");
    ui.mission_position.reset();
    ui.frame();
}

void test_simple_paper_panel() {
    using namespace framework::gui;
    auto& io = ImGui::GetIO();
    constexpr char name[] = "Paper test###paper_tool";
    constexpr editor::PanelLayout layout{{3.0f, 6.0f}, {20.0f, 9.0f}, {15.0f, 8.0f}};
    bool open = true;
    ImVec2 field{};
    const auto frame = [&] {
        ImGui::NewFrame();
        {
            const editor::FloatingPanel panel(name, open, layout, editor::PanelAppearance::paper);
            if (panel) {
                ImGui::SetNextItemWidth(160.0f);
                PaperDropdown dropdown("##test_selector", "First");
                if (dropdown) {
                    dropdown.option("First", true);
                    dropdown.option("Second", false);
                } else {
                    field = ImGui::GetCurrentContext()->LastItemData.Rect.GetCenter();
                }
            }
        }
        ImGui::Render();
    };
    frame();
    const auto* window = ImGui::FindWindowByName(name);
    check(window && has_draw_color(*window, paper::sheet) && has_draw_color(*window, paper::dropdown_field),
          "The shared floating panel no longer supports paper styling.");
    io.AddMousePosEvent(field.x, field.y);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    frame();
    const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
    check(!stack.empty() && stack.back().Window && has_draw_color(*stack.back().Window, paper::sheet) &&
          has_draw_color(*stack.back().Window, paper::dropdown_selected) &&
          has_draw_color(*stack.back().Window, paper::red),
          "The shared paper dropdown did not keep its paper palette and selected row treatment.");
}

void test_parcel_metadata(Ui& ui, const Fixture& fixture) {
    const auto read = [&] { return SiteFile::open(fixture.site, fixture.root); };
    const auto original = read();
    const auto& style = ImGui::GetStyle();
    auto value_box = ui.controls(20.0f, 5);
    value_box.y -= 2.0f * style.FramePadding.y; // The Value label is shorter than a framed item.
    const float right = ui.panel().ContentRegionRect.Max.x;
    const float clear_width = ImGui::CalcTextSize("Clear").x + 2.0f * style.FramePadding.x;
    const ImVec2 clear{right - 0.5f * clear_width, value_box.y};
    const float set_width = ImGui::CalcTextSize("Set value").x + 2.0f * style.FramePadding.x;
    const ImVec2 set{right - clear_width - style.ItemSpacing.x - 0.5f * set_width, value_box.y};
    auto combo = ui.controls(20.0f, 7);
    combo.y -= 4.0f * style.FramePadding.y;

    ui.click(value_box, true);
    ui.type("25000");
    check(read().saved_contents == original.saved_contents, "An unfinished value was saved.");
    ui.click(set, true);
    check(read().parcels.entries[0].value == 25000, "Set value did not persist the entered amount.");

    const auto try_invalid = [&](const char* text) {
        const auto before = read();
        ui.click(value_box, true);
        ui.press_key(ImGuiKey_A, true);
        ui.press_key(ImGuiKey_Backspace);
        ui.type(text);
        ui.press_key(ImGuiKey_Enter);
        check(read().saved_contents == before.saved_contents, "Invalid or blank input replaced the saved value.");
    };
    try_invalid("-");
    try_invalid("25000oops");
    try_invalid("9223372036854775808");
    try_invalid("");
    ui.click(value_box, true);
    ui.type("0");
    ui.press_key(ImGuiKey_Enter);
    check(read().parcels.entries[0].value == 0, "A deliberately entered zero did not round-trip.");

    const auto choose_sale = [&](int index, SaleAvailability expected) {
        ui.click(combo, true);
        ui.frame();
        const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
        check(!popups.empty() && popups.back().Window, "Sale availability did not open its choices.");
        const auto& popup = *popups.back().Window;
        ui.click({popup.DC.CursorStartPos.x + 18.0f, popup.DC.CursorStartPos.y + popup.FontRefSize * 0.5f +
                  index * (popup.FontRefSize + style.ItemSpacing.y)}, true);
        const auto parcel = read().parcels.entries[0];
        check(parcel.sale_availability == expected && parcel.value == 0 && parcel.starts_player_owned,
              "A sale choice did not save independently of value and starting ownership.");
    };
    choose_sale(1, SaleAvailability::occasionally);
    choose_sale(0, SaleAvailability::never);
    choose_sale(2, SaleAvailability::always);
    ui.click(clear, true);
    const auto cleared = read();
    const auto& parcel = cleared.parcels.entries[0];
    check(!parcel.value && parcel.sale_availability == SaleAvailability::always && parcel.starts_player_owned,
          "Clear changed the sale mode or ownership, or failed to remove the value.");
    check(parcel.id == original.parcels.entries[0].id && parcel.boundary.size() == original.parcels.entries[0].boundary.size(),
          "Metadata editing changed the parcel identity or corner count.");
    for (size_t i = 0; i < parcel.boundary.size(); ++i) {
        const auto before = original.parcels.entries[0].boundary[i];
        check(parcel.boundary[i].x == before.x && parcel.boundary[i].z == before.z,
              "Metadata editing changed a parcel corner.");
    }

    ui.click(value_box, true);
    ui.type("25000");
    ui.click(set, true);
    check(read().parcels.entries[0].value == 25000, "The cleared value could not be set again.");
}

void test_resale_authoring(Ui& ui, const Fixture& fixture) {
    load_fixture_parcels(ui, fixture, {
        {101, true, rect(45, 43, 58, 61), 0, SaleAvailability::never},
        {102, false, rect(76, 44, 88, 62), 500, SaleAvailability::always},
    });
    const auto read = [&] { return SiteFile::open(fixture.site, fixture.root); };
    const auto initial = read();
    check(!initial.parcels.entries[0].allow_resale.has_value() && !initial.parcels.entries[0].allows_resale() &&
          !initial.parcels.entries[1].allow_resale.has_value() && initial.parcels.entries[1].allows_resale(),
          "Unset resale did not follow starting ownership.");
    const auto toggle_resale = [&] {
        auto checkbox = ui.controls(10.0f, 8);
        checkbox.y -= 4.0f * ImGui::GetStyle().FramePadding.y;
        ui.click(checkbox, true);
    };
    ui.click(ui.pixel({51, 53}), true);
    toggle_resale();
    ui.click(ui.pixel({82, 54}), true);
    toggle_resale();
    auto reopened = read();
    const auto expect_overrides = [&] {
        const auto& starter = reopened.parcels.entries[0];
        const auto& gifted = reopened.parcels.entries[1];
        check(starter.id == 101 && starter.starts_player_owned && starter.allow_resale == true &&
              starter.value == 0 && starter.sale_availability == SaleAvailability::never &&
              gifted.id == 102 && !gifted.starts_player_owned && gifted.allow_resale == false &&
              gifted.value == 500 && gifted.sale_availability == SaleAvailability::always,
              "Resale overrides did not round-trip independently of value, policy, or starting ownership.");
    };
    expect_overrides();
    check(reopened.saved_contents.find("allow_resale = true") != std::string::npos &&
          reopened.saved_contents.find("allow_resale = false") != std::string::npos,
          "The sidecar did not write explicit Boolean resale settings.");

    ui.click(ui.controls(10.0f, 2), true);
    auto changed_start = read().parcels.entries[1];
    check(changed_start.starts_player_owned && changed_start.allow_resale == false,
          "Changing starting ownership discarded the explicit resale setting.");
    ui.click(ui.controls(10.0f, 2), true);
    begin_hook();
    ui.frame();
    ui.click(parcel_button, false);
    reopened = read();
    expect_overrides();
}

void test_parcel_dropdown(Ui& ui, const Fixture& fixture) {
    namespace paper = framework::gui::paper;
    std::vector<Parcel> entries;
    for (int i = 0; i < 20; ++i) {
        const double x = 25.0 + (i % 4) * 18.0;
        const double z = 24.0 + (i / 4) * 16.0;
        entries.push_back({100 + i, false, rect(x, z, x + 8.0, z + 8.0)});
    }
    load_fixture_parcels(ui, fixture, entries);
    const auto original = SiteFile::open(fixture.site, fixture.root).saved_contents;

    const auto selected = [&](size_t index) {
        return !rendered_selected_points.empty() &&
            std::abs(rendered_selected_points.front().x - entries[index].boundary.front().x) < 0.01 &&
            std::abs(rendered_selected_points.front().y - entries[index].boundary.front().z) < 0.01;
    };
    const auto themed = [&](const ImGuiWindow& window, ImGuiCol color) {
        return has_draw_color(window, ui.editor_color(color));
    };
    const auto popup = []() -> const ImGuiWindow& {
        const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
        check(!stack.empty() && stack.back().Window && stack.back().Window->Active,
              "The host editor did not open the parcel dropdown.");
        return *stack.back().Window;
    };
    const auto row = [&](int index) {
        const auto& list = popup();
        return ImVec2{list.DC.CursorStartPos.x + 24.0f,
                      list.DC.CursorStartPos.y + list.FontRefSize * 0.5f +
                      index * (list.FontRefSize + ImGui::GetStyle().ItemSpacing.y)};
    };
    const ImVec2 field = ui.controls(20.0f, 1);
    const auto& panel = ui.panel();
    const auto& style = ImGui::GetStyle();
    const float field_height = panel.FontRefSize + 2.0f * style.FramePadding.y;
    const ImVec2 field_min{panel.DC.CursorStartPos.x, field.y - field_height * 0.5f};
    const float field_width = panel.WorkRect.Max.x - field_min.x;
    check(themed(panel, ImGuiCol_FrameBg) && themed(panel, ImGuiCol_Button) &&
          !themed(panel, ImGuiCol_NavCursor) && !has_draw_color(panel, paper::dropdown_field),
          "The closed dropdown did not use the host frame and arrow colors.");
    const ImVec2 arrow{field_min.x + field_width - field_height * 0.5f, field.y};
    ui.move(arrow);
    check(themed(ui.panel(), ImGuiCol_FrameBgHovered) && themed(ui.panel(), ImGuiCol_ButtonHovered) &&
          !themed(ui.panel(), ImGuiCol_NavCursor),
          "Ordinary pointer hover did not use the host hover colors or drew a keyboard focus frame.");
    ui.click(arrow, true);
    ui.frame();
    const auto& initial = popup();
    check(std::abs(initial.Pos.x - field_min.x) <= 1.0f &&
          std::abs(initial.Pos.y - (field.y + field_height * 0.5f)) <= 1.0f &&
          std::abs(initial.Size.x - field_width) <= 1.0f && initial.ScrollMax.y > 0.0f &&
          themed(initial, ImGuiCol_PopupBg) && !has_draw_color(initial, paper::sheet),
          "The long popup lost its host background, field alignment, or scrollbar.");

    ui.click(row(0), true);
    check(selected(0) && ImGui::GetCurrentContext()->OpenPopupStack.empty(),
          "A parcel row did not select on release and dismiss the popup.");
    ui.click(ui.controls(20.0f, 1), true);
    ui.frame();
    check(themed(popup(), ImGuiCol_Header) && !has_draw_color(popup(), paper::red),
          "The selected parcel row did not use the host selection color.");
    ui.move(row(0));
    check(themed(popup(), ImGuiCol_HeaderHovered) && !has_draw_color(popup(), paper::red),
          "Hovering the selected row did not inherit the host hover color.");
    ui.move(row(1));
    check(themed(popup(), ImGuiCol_Header) && themed(popup(), ImGuiCol_HeaderHovered),
          "Hovering another row hid the selected row's host color.");
    ui.mouse(true, true);
    check(selected(0) && themed(popup(), ImGuiCol_HeaderActive) && themed(popup(), ImGuiCol_Header),
          "Pressing a different row changed selection early or lost the host pressed color.");
    ui.mouse(false, true);
    check(selected(1) && ImGui::GetCurrentContext()->OpenPopupStack.empty(),
          "Releasing the row failed to switch to the clicked parcel.");

    ui.click(ui.controls(20.0f, 1), true);
    ui.frame();
    ui.move(row(1));
    ui.mouse(true, true);
    check(selected(1) && themed(popup(), ImGuiCol_HeaderActive) && !has_draw_color(popup(), paper::red),
          "Pressing the selected row did not use the host pressed color.");
    ui.mouse(false, true);

    ui.click(ui.controls(20.0f, 1), true);
    ui.frame();
    ui.move(row(2));
    ImGui::GetIO().AddMouseWheelEvent(0.0f, -3.0f);
    ui.frame();
    ui.frame();
    check(popup().Scroll.y > 0.0f && selected(1), "Scrolling the parcel list changed selection or failed to advance it.");
    ui.click(ui.pixel({29.0, 28.0}), true);
    check(selected(1) && ImGui::GetCurrentContext()->OpenPopupStack.empty(),
          "Clicking outside the dropdown changed the terrain selection or left the popup open.");

    check((ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) == 0,
          "The keyboard fixture must use the stock editor's configuration.");
    ui.click(ui.controls(20.0f, 1), true);
    ui.frame();
    ui.press_key(ImGuiKey_Escape);
    check(selected(1) && ImGui::GetCurrentContext()->OpenPopupStack.empty(),
          "Escape failed to close the editor dropdown without changing selection.");
    ui.move({20.0f, 20.0f});
    auto& focused_panel = ui.panel();
    const ImGuiID field_id = focused_panel.GetID("##parcels");
    ImGui::FocusWindow(&focused_panel);
    ui.press_key(ImGuiKey_Tab);
    check(ImGui::GetCurrentContext()->NavId == field_id, "Tab did not focus the parcel field.");
    check(ImGui::GetCurrentContext()->OpenPopupStack.empty(), "Tab opened the dropdown.");
    check(themed(ui.panel(), ImGuiCol_NavCursor) && themed(ui.panel(), ImGuiCol_FrameBg) &&
          !has_draw_color(ui.panel(), paper::red), "Keyboard focus did not use the host navigation color.");
    ui.press_key(ImGuiKey_Enter);
    check(popup().Active, "Enter failed to open the focused dropdown.");
    for (int i = 0; i < 14; ++i) ui.press_key(ImGuiKey_DownArrow);
    check(popup().Scroll.y > 0.0f, "Keyboard navigation failed to scroll the parcel list.");
    for (int i = 0; i < 13; ++i) ui.press_key(ImGuiKey_UpArrow);
    ui.press_key(ImGuiKey_Enter);
    check(selected(2) && ImGui::GetCurrentContext()->OpenPopupStack.empty(),
          "Keyboard navigation did not select the next parcel and dismiss the list.");
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == original,
          "Using the parcel dropdown wrote or changed a boundary.");
}

void test_parcel_move(Ui& ui, const Fixture& fixture) {
    const auto original = SiteFile::open(fixture.site, fixture.root);
    const auto& before = original.parcels.entries.front();
    const auto grabbed = ui.pixel({65, 55});
    ui.click(grabbed, true);
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == original.saved_contents,
          "Clicking a parcel changed its saved position.");

    ui.move(grabbed);
    ui.mouse(true, true);
    ui.move(ui.pixel({75, 70}));
    const ImVec2 old_corner(static_cast<float>(before.boundary.front().x), static_cast<float>(before.boundary.front().z));
    check(rendered_selection && !same_position(rendered_selection->first, old_corner),
          "Dragging inside a parcel did not render a translated outline.");
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == original.saved_contents,
          "A parcel drag committed before release.");
    ui.mouse(false, true);

    const auto moved = SiteFile::open(fixture.site, fixture.root);
    const auto& after = moved.parcels.entries.front();
    check(after.id == before.id && after.starts_player_owned && before.starts_player_owned &&
          after.boundary.size() == before.boundary.size() && after.value == before.value &&
          after.sale_availability == before.sale_availability,
          "The move changed the parcel ID, metadata, or corner count.");
    const double dx = after.boundary.front().x - before.boundary.front().x;
    const double dz = after.boundary.front().z - before.boundary.front().z;
    check(std::abs(dx - 10.0) < 1.0 && std::abs(dz - 15.0) < 1.0, "The release did not save the dragged offset.");
    for (size_t i = 0; i < before.boundary.size(); ++i) {
        check(std::abs(after.boundary[i].x - before.boundary[i].x - dx) < 1e-9 &&
              std::abs(after.boundary[i].z - before.boundary[i].z - dz) < 1e-9,
              "The move changed the parcel's shape.");
    }

    ui.move(ui.pixel({75, 70}));
    ui.mouse(true, true);
    ui.move(ui.pixel({113, 70}));
    ui.mouse(false, true);
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == moved.saved_contents,
          "A drag that left some corners outside the site was saved.");

    ui.move(ui.pixel({75, 70}));
    ui.mouse(true, true);
    ui.move(ui.pixel({71, 66}));
    ui.move(ui.controls());
    ui.mouse(false, true);
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == moved.saved_contents,
          "Dropping a parcel on the control panel saved an earlier drag position.");

    ui.move(ui.pixel({75, 70}));
    ui.mouse(true, true);
    ui.move(ui.pixel({71, 66}));
    ui.move({-10.0f, 360.0f});
    ui.mouse(false, true);
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == moved.saved_contents,
          "Dropping a parcel outside the viewport saved an earlier drag position.");
}

ImVec2 move_toward(ImVec2 from, ImVec2 to, float distance) {
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float length = std::hypot(dx, dy);
    return {from.x + dx * distance / length, from.y + dy * distance / length};
}

void test_neighbor_snap(Ui& ui, const Fixture& fixture) {
    const Point a{29, 27};
    const Point b{84, 39};
    auto file = SiteFile::open(fixture.site, fixture.root);
    file.parcels.entries.clear();
    const auto neighbor_id = file.parcels.add({a, b, {84, 76}, {29, 76}});
    file.parcels.entries.front().starts_player_owned = true;
    file.save();
    begin_hook();
    ui.frame();
    ui.click(parcel_button, false);

    ui.click(ui.controls(), true);
    ui.click(ui.pixel({40, 14}), true);
    const auto pixel_a = ui.pixel(a);
    const auto pixel_b = ui.pixel(b);
    const auto midpoint = ui.pixel({56.5, 33});
    const auto edge_cursor = move_toward(midpoint,
        {midpoint.x - (pixel_b.y - pixel_a.y), midpoint.y + (pixel_b.x - pixel_a.x)}, 4.0f);
    ui.move(edge_cursor);
    check(rendered_preview.has_value(), "The edge snap did not render a preview.");
    const auto edge_preview = rendered_preview->last;
    check(std::abs((edge_preview.x - a.x) * (b.z - a.z) - (edge_preview.y - a.z) * (b.x - a.x)) < 0.001,
          "The preview snapped beside the neighboring edge.");
    ui.click(edge_cursor, true);

    NativeSite::put(ui.site.editor, editor_camera_offset + offsetof(NativePoint, y), 160.0);
    const auto corner_cursor = move_toward(ui.pixel(b), ui.pixel(a), 12.0f);
    ui.move(corner_cursor);
    check(rendered_preview && same_position(rendered_preview->last, {static_cast<float>(b.x), static_cast<float>(b.z)}),
          "A close edge won over the neighboring corner's larger capture area.");
    ui.click(corner_cursor, true);
    ui.click(ui.pixel({84, 14}), true);
    NativeSite::put(ui.site.editor, editor_camera_offset + offsetof(NativePoint, y), 190.0);
    ui.click(ui.controls(), true);

    auto saved = SiteFile::open(fixture.site, fixture.root);
    check(saved.parcels.entries.size() == 2, "The snapped parcel was not saved by Finish parcel.");
    const auto& neighbor = saved.parcels.entries.front();
    const auto& snapped = saved.parcels.entries.back().boundary;
    check(neighbor.id == neighbor_id && neighbor.starts_player_owned && neighbor.boundary[1].x == b.x &&
          neighbor.boundary[1].z == b.z, "Snapping modified the neighboring parcel.");
    check(snapped.size() == 4 && static_cast<float>(snapped[1].x) == edge_preview.x &&
          static_cast<float>(snapped[1].z) == edge_preview.y &&
          std::abs((snapped[1].x - a.x) * (b.z - a.z) - (snapped[1].z - a.z) * (b.x - a.x)) < 1e-9 &&
          snapped[2].x == b.x && snapped[2].z == b.z,
          "Clicking saved a different position from the snapped edge or exact corner.");

    ui.click(ui.controls(), true);
    ui.click(move_toward(pixel_a, pixel_b, 12.0f), true); // This starts at the exact saved corner A.
    ui.click(ui.pixel({16, 15}), true);
    ui.click(ui.pixel({26, 11}), true);
    const auto close = move_toward(pixel_a, pixel_b, 12.0f);
    ui.move(close);
    check(rendered_preview && same_position(rendered_preview->last, {static_cast<float>(a.x), static_cast<float>(a.z)}) &&
          ImGui::GetMouseCursor() == ImGuiMouseCursor_Hand,
          "A shared starting corner was not offered as a closing target.");
    ui.click(close, true);
    saved = SiteFile::open(fixture.site, fixture.root);
    check(saved.parcels.entries.size() == 3 && saved.parcels.entries.back().boundary.size() == 3,
          "Closing on a shared corner saved a duplicate or failed to finish the parcel.");
}

void test_click_to_close(Ui& ui, const Fixture& fixture) {
    load_fixture_parcels(ui, fixture, {{8, false, rect(12, 50, 18, 65)}});
    const auto before = SiteFile::open(fixture.site, fixture.root);
    const Point first{39, 41};
    ui.click(ui.controls(), true); // New parcel
    ui.click(ui.pixel(first), true);
    ui.click(ui.pixel({90, 41}), true);
    auto screen_first = ui.pixel(first);
    ui.click({screen_first.x + 6.0f, screen_first.y + 3.0f}, true);
    ui.click(ui.controls(), true); // Finish remains unavailable after two corners.
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
          "A too-early close added a corner or wrote the sidecar.");

    ui.click(ui.pixel({90, 93}), true);
    ui.click(ui.pixel({64, 20}), true); // The last edge crosses the outline.
    ui.click(screen_first, true);
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
          "Closing an invalid draft changed the sidecar.");
    const auto& style = ImGui::GetStyle();
    const float undo_x = ImGui::CalcTextSize("Finish parcel").x + 2.0f * style.FramePadding.x +
                         style.ItemSpacing.x + 10.0f;
    ui.click(ui.controls(undo_x), true);
    ui.click(ui.pixel({39, 93}), true);

    ui.move({screen_first.x + 17.0f, screen_first.y + 3.0f});
    check(rendered_draft && rendered_preview &&
          same_position(rendered_preview->first, rendered_draft->last) &&
          !same_position(rendered_preview->last, rendered_draft->first),
          "Outside the close target, the preview should follow the cursor.");

    // Move the camera farther away. A screen-space target keeps the same reach.
    NativeSite::put(ui.site.editor, editor_camera_offset + offsetof(NativePoint, y), 190.0);
    screen_first = ui.pixel(first);
    const ImVec2 near_first{screen_first.x + 6.0f, screen_first.y + 3.0f};
    ui.move(near_first);
    check(rendered_draft && rendered_preview &&
          same_position(rendered_preview->first, rendered_draft->last) &&
          same_position(rendered_preview->last, rendered_draft->first) &&
          ImGui::GetMouseCursor() == ImGuiMouseCursor_Hand,
          "Hover did not render a closing edge snapped to the exact first corner before clicking.");
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
          "Hovering the close target saved a parcel.");

    const auto preview_start = rendered_preview->last;
    ui.click(near_first, true);
    const auto saved = SiteFile::open(fixture.site, fixture.root);
    check(saved.parcels.entries.size() == before.parcels.entries.size() + 1,
          "Clicking the snapped first corner did not save exactly one new parcel.");
    const auto& parcel = saved.parcels.entries.back();
    check(parcel.id == before.parcels.next_id && !parcel.starts_player_owned && parcel.boundary.size() == 4 &&
          static_cast<float>(parcel.boundary.front().x) == preview_start.x &&
          static_cast<float>(parcel.boundary.front().z) == preview_start.y,
          "The saved parcel changed the first corner or stored a duplicate closing vertex.");
}

void test_collision_editor(Ui& ui, const Fixture& fixture) {
    const Boundary wedge{{32, 42}, {57, 42}, {56, 54.16}, {32, 54.16}};
    const Boundary neighbor = rect(65, 34, 94, 80);
    load_fixture_parcels(ui, fixture, {{51, true, wedge}, {52, false, neighbor}});
    const auto before = SiteFile::open(fixture.site, fixture.root);
    const auto grab = ui.pixel({46, 48});
    const auto first = ui.pixel({71, 46});
    ui.click(ui.controls(), true); // New parcel, completely inside its neighbor.
    ui.click(first, true);
    ui.click(ui.pixel({87, 46}), true);
    ui.click(ui.pixel({87, 64}), true);
    ui.click(ui.pixel({71, 64}), true);
    ui.click(first, true);         // Click-to-close rejects the overlap.
    ui.click(ui.controls(), true); // Finish parcel rejects it too.
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
          "Drawing an overlapping parcel changed the sidecar.");
    cancel_boundary(ui);

    ui.click(grab, true);
    ui.click(ui.controls(10.0f, 3), true); // Edit boundary.
    ui.move(ui.pixel(wedge[1]));
    ui.mouse(true, true);
    ui.move(ui.pixel({75, 44}));
    check(rendered_selected_points.size() == 4 && std::abs(rendered_selected_points[1].x - 65.0f) < 0.01f,
          "The dragged corner preview did not stop at the neighboring parcel.");
    ui.mouse(false, true);
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
          "Dragging a boundary corner changed the sidecar before Apply boundary.");
    cancel_boundary(ui, true);

    ui.move(grab);
    ui.mouse(true, true);
    ui.move(ui.pixel({89, 48})); // A large cursor step through the fixed parcel.
    check(rendered_selected_points.size() == 4 && rendered_selected_points[1].x == 65.0f &&
          rendered_selected_points[2].x == 65.0f && rendered_selected_points[0].x < 42.0f,
          "The selected 4.7 degree wedge did not flatten at first contact.");
    const float start_z = rendered_selected_points[0].y;
    ui.move(ui.pixel({89, 53})); // Slide along the neighbor while still pushing into it.
    check(rendered_selected_points.size() == 4 && rendered_selected_points[1].x == 65.0f &&
          rendered_selected_points[2].x == 65.0f && rendered_selected_points[0].y > start_z + 3.0f,
          "The parcel did not slide along the shared boundary.");
    const auto preview = rendered_selected_points;
    check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
          "The collision preview changed the sidecar during the drag.");
    ui.mouse(false, true);
    const auto saved = SiteFile::open(fixture.site, fixture.root);
    const auto& moving = saved.parcels.entries[0];
    const auto& fixed = saved.parcels.entries[1];
    check(moving.id == 51 && moving.starts_player_owned && fixed.id == 52 && !fixed.starts_player_owned &&
          moving.boundary.size() == 4 && !overlaps_area(moving.boundary, fixed.boundary),
          "The committed snap overlapped or changed parcel identities or flags.");
    for (size_t i = 0; i < preview.size(); ++i) {
        check(same_position(preview[i], {static_cast<float>(moving.boundary[i].x), static_cast<float>(moving.boundary[i].z)}) &&
              fixed.boundary[i].x == neighbor[i].x && fixed.boundary[i].z == neighbor[i].z,
              "The saved footprint differed from its preview or rewrote the neighbor.");
    }
    check(std::abs((moving.boundary[3].x - moving.boundary[0].x) - (wedge[3].x - wedge[0].x)) < 1e-9 &&
          std::abs((moving.boundary[3].z - moving.boundary[0].z) - (wedge[3].z - wedge[0].z)) < 1e-9 &&
          std::abs((moving.boundary[2].z - moving.boundary[1].z) - (wedge[2].z - wedge[1].z)) < 1e-9,
          "The snap changed corners away from the facing edge or rotated the parcel.");
}

void test_corner_drag_snap(Ui& ui, const Fixture& fixture, bool direct) {
    const Boundary edited{{32, 42}, {57, 42}, {56, 54.16}, {32, 54.16}};
    const Boundary neighbor = rect(65, 34, 94, 80);
    load_fixture_parcels(ui, fixture, {{71, true, edited, 53000, SaleAvailability::occasionally},
                                      {72, false, neighbor}});
    const auto before = SiteFile::open(fixture.site, fixture.root);
    const auto select_boundary = [&] {
        ui.click(ui.pixel({46, 48}), true);
        if (!direct) ui.click(ui.controls(10.0f, 3), true);
    };
    const auto check_save = [&](const std::vector<ImVec2>& preview) {
        const auto file = SiteFile::open(fixture.site, fixture.root);
        const auto& parcel = file.parcels.entries[0];
        const auto& fixed = file.parcels.entries[1];
        check(preview.size() == 4 && parcel.boundary.size() == 4 && parcel.id == 71 &&
              parcel.starts_player_owned && parcel.value == 53000 &&
              parcel.sale_availability == SaleAvailability::occasionally && fixed.boundary.size() == 4 && fixed.id == 72 &&
              !fixed.starts_player_owned && !overlaps_area(parcel.boundary, fixed.boundary),
              "Corner snap changed the parcel identity, metadata, or overlap rules.");
        for (size_t i = 0; i < preview.size(); ++i) {
            const Point actual = parcel.boundary[i];
            check(same_position(preview[i], {static_cast<float>(actual.x), static_cast<float>(actual.z)}) &&
                  (i == 1 || (actual.x == edited[i].x && actual.z == edited[i].z)) &&
                  fixed.boundary[i].x == neighbor[i].x && fixed.boundary[i].z == neighbor[i].z,
                  "Saving changed a stationary corner, a neighbor, or the shown preview.");
        }
        return parcel.boundary[1];
    };

    select_boundary();
    const auto original = ui.pixel(edited[1]);
    if (direct) {
        const auto inside_handle = move_toward(original, ui.pixel({46, 48}), 3.0f);
        ui.move(inside_handle);
        check(ImGui::GetMouseCursor() == ImGuiMouseCursor_ResizeAll,
              "A selected corner did not show the drag cursor.");
        ui.mouse(true, true);
        ui.mouse(false, true);
        ui.mouse(true, true);
        ui.move(move_toward(inside_handle, original, 2.0f));
        ui.mouse(false, true);
        check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents &&
              rendered_selected_points.size() == 4 &&
              same_position(rendered_selected_points[1], {57.0f, 42.0f}),
              "A click or small pointer movement shifted the selected corner.");

        const auto start_drag = [&] {
            // Start just inside the polygon, where the corner handle and move targets overlap.
            ui.move(inside_handle);
            ui.mouse(true, true);
            ui.move(ui.pixel({53, 43}));
            check(rendered_selected_points.size() == 4 && rendered_selected_points[1].x < 55.0f &&
                  same_position(rendered_selected_points[0], {32.0f, 42.0f}),
                  "The selected handle did not take precedence over the whole-parcel drag.");
        };
        start_drag();
        ui.move(ui.controls());
        ui.mouse(false, true);
        start_drag();
        ui.move({-10.0f, 360.0f});
        ui.mouse(false, true);
        start_drag();
        ImGui::GetIO().AddFocusEvent(false);
        ui.frame();
        ImGui::GetIO().AddFocusEvent(true);
        ui.frame();
        ui.mouse(false, true);
        start_drag();
        NativeSite::put(ui.site.editor, editor_tool_offset, 0);
        ui.frame();
        check(!parcel_tool_active(), "Switching stock tools did not leave the parcel tool.");
        ui.mouse(false, false);
        ui.click(parcel_button, false);
        select_boundary();
        check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
              "A cancelled direct corner drag saved an earlier preview.");
    }
    ui.move(original);
    ui.mouse(true, true);
    ui.move(move_toward(original, ui.pixel({45, 42}), 12.0f));
    check(rendered_selected_points.size() == 4 && rendered_selected_points[1].x < 56.0f,
          "The dragged corner snapped back to its own saved parcel.");

    ui.move(ui.pixel({75, 44}));
    check(rendered_selected_points.size() == 4 && std::abs(rendered_selected_points[1].x - 65.0f) < 0.01f,
          "The preview crossed into the neighbor.");
    ui.move(ui.pixel({53, 43}));
    check(rendered_selected_points.size() == 4 && std::abs(rendered_selected_points[1].x - 53.0f) < 0.5f,
          "The corner could not move away from the blocking edge.");

    ui.move(ui.pixel({24, 49})); // The raw corner would cross its own closing edge.
    Boundary clamped;
    for (const auto point : rendered_selected_points) clamped.push_back({point.x, point.y});
    check(clamped.size() == 4 && !boundary_error(clamped) && clamped[1].x > 24.5,
          "An invalid corner movement appeared in the viewport.");
    ui.move(ui.pixel({53, 43}));
    const auto before_panel = rendered_selected_points[1];
    ui.move(ui.controls());
    check(rendered_selected_points.size() == 4 && same_position(before_panel, rendered_selected_points[1]),
          "Moving over the panel repositioned the corner underneath it.");

    ui.move(move_toward(ui.pixel({65, 47}), ui.pixel({75, 47}), 4.0f));
    const auto edge_preview = rendered_selected_points;
    check(edge_preview.size() == 4 && edge_preview[1].x == 65.0f &&
          std::abs(edge_preview[1].y - 47.0f) < 0.5f &&
          SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
          "The dragged point did not preview an exact edge snap before saving.");
    ui.mouse(false, true);
    if (!direct) {
        check(SiteFile::open(fixture.site, fixture.root).saved_contents == before.saved_contents,
              "Edit boundary saved a drag before Apply.");
        ui.click(ui.controls(), true);
    }
    const Point edge = check_save(edge_preview);
    check(edge.x == 65.0 && edge.z > 34.0 && edge.z < 80.0, "The saved corner missed the shared edge.");

    begin_hook();
    ui.frame();
    ui.click(parcel_button, false);
    select_boundary();
    check(rendered_selected_points.size() == edge_preview.size() &&
          same_position(rendered_selected_points[1], edge_preview[1]),
          "Reopening the editor did not show the saved edge snap.");
    ui.move(ui.pixel(edge));
    ui.mouse(true, true);
    ui.move(move_toward(ui.pixel(neighbor[0]), ui.pixel({65, 47}), 12.0f));
    const auto corner_preview = rendered_selected_points;
    check(corner_preview.size() == 4 && same_position(corner_preview[1], {65.0f, 34.0f}),
          "The neighbor's nearby corner did not take priority over its edge.");
    ui.mouse(false, true);
    if (!direct) ui.click(ui.controls(), true);
    const Point corner = check_save(corner_preview);
    check(corner.x == neighbor[0].x && corner.z == neighbor[0].z, "The saved corner missed the exact neighbor corner.");
}

void test_corner_drag_crossing(Ui& ui, const Fixture& fixture) {
    const Boundary edited{{55, 30}, {40, 65}, {58, 30}};
    const Boundary neighbor = rect(64, 58, 68, 64);
    load_fixture_parcels(ui, fixture, {{75, true, edited}, {76, false, neighbor}});
    auto far_outline = edited;
    far_outline[1] = {86, 65};
    check(!overlaps_area(edited, neighbor) && !overlaps_area(far_outline, neighbor),
          "The corner crossing fixture does not have two clear endpoints.");
    ui.click(ui.pixel({51, 42}), true);
    ui.click(ui.controls(10.0f, 3), true);
    ui.move(ui.pixel(edited[1]));
    ui.mouse(true, true);
    ui.move(ui.pixel(far_outline[1]));
    check(rendered_selected_points.size() == 3 && rendered_selected_points[1].x < 66.0f,
          "A fast corner drag jumped across a narrow parcel to another valid position.");
    ui.mouse(false, true);
    cancel_boundary(ui, true);
}

void test_legacy_corner_repair(Ui& ui, const Fixture& fixture, bool direct) {
    const Boundary old{{32, 42}, {73, 42}, {56, 54.16}, {32, 54.16}};
    const Boundary neighbor = rect(65, 34, 94, 80);
    load_fixture_parcels(ui, fixture, {{81, true, old}, {82, false, neighbor}});
    const auto loaded = SiteFile::open(fixture.site, fixture.root);
    check(overlaps_area(loaded.parcels.entries[0].boundary, loaded.parcels.entries[1].boundary),
          "Opening the legacy file changed its overlap.");
    ui.click(ui.pixel({46, 48}), true);
    if (!direct) ui.click(ui.controls(10.0f, 3), true);
    ui.move(ui.pixel(old[1]));
    ui.mouse(true, true);
    ui.move(ui.pixel({52, 42}));
    const auto preview = rendered_selected_points;
    check(preview.size() == 4 && std::abs(preview[1].x - 52.0f) < 0.5f,
          "An existing overlap prevented dragging the corner out to a valid position.");
    ui.mouse(false, true);
    if (!direct) ui.click(ui.controls(), true);
    const auto repaired = SiteFile::open(fixture.site, fixture.root);
    const auto& parcel = repaired.parcels.entries[0];
    check(parcel.id == 81 && parcel.starts_player_owned && !overlaps_area(parcel.boundary, neighbor) &&
          same_position(preview[1], {static_cast<float>(parcel.boundary[1].x), static_cast<float>(parcel.boundary[1].z)}),
          "Saving did not repair the legacy overlap as previewed.");
}

void test_legacy_overlaps(Ui& ui, const Fixture& fixture) {
    load_fixture_parcels(ui, fixture, {
        {61, false, rect(43, 40, 72, 66)},
        {62, true, rect(49, 47, 63, 60)},
        {63, false, rect(22, 40, 33, 62)}
    });
    const auto loaded = SiteFile::open(fixture.site, fixture.root);
    check(loaded.parcels.entries.size() == 3 &&
          overlaps_area(loaded.parcels.entries[0].boundary, loaded.parcels.entries[1].boundary),
          "Loading a legacy sidecar dropped or repaired an existing overlap.");
    ui.click(ui.pixel({28, 51}), true);
    ui.click(ui.controls(10.0f, 2), true);
    const auto changed = SiteFile::open(fixture.site, fixture.root);
    check(changed.parcels.entries[2].starts_player_owned &&
          overlaps_area(changed.parcels.entries[0].boundary, changed.parcels.entries[1].boundary),
          "A legacy overlap blocked an unrelated edit or changed on resave.");

    const auto& style = ImGui::GetStyle();
    const float delete_x = ImGui::CalcTextSize("Edit boundary").x + 2.0f * style.FramePadding.x +
                           style.ItemSpacing.x + 10.0f;
    ui.click(ui.controls(delete_x, 3), true);
    ui.frame();
    const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
    check(!popups.empty() && popups.back().Window, "The parcel delete confirmation did not open.");
    const auto& popup = *popups.back().Window;
    check(has_draw_color(popup, ui.editor_color(ImGuiCol_PopupBg)) &&
          has_draw_color(popup, ui.editor_color(ImGuiCol_Text)) &&
          has_draw_color(popup, ui.editor_color(ImGuiCol_Button)) &&
          !has_draw_color(popup, framework::gui::paper::sheet),
          "The delete confirmation did not inherit the host editor style.");
    ui.click({popup.DC.CursorStartPos.x + 12.0f, popup.DC.CursorStartPos.y + popup.FontRefSize +
              style.ItemSpacing.y + (popup.FontRefSize + 2.0f * style.FramePadding.y) * 0.5f}, true);
    const auto deleted = SiteFile::open(fixture.site, fixture.root);
    check(deleted.parcels.entries.size() == 2 &&
          overlaps_area(deleted.parcels.entries[0].boundary, deleted.parcels.entries[1].boundary),
          "A legacy overlap blocked an unrelated deletion or changed on resave.");

    ui.move(ui.pixel({57, 54}));
    ui.mouse(true, true);
    ui.move(ui.pixel({87, 54}));
    ui.mouse(false, true);
    const auto repaired = SiteFile::open(fixture.site, fixture.root);
    check(repaired.parcels.entries[1].id == 62 && repaired.parcels.entries[1].starts_player_owned &&
          !overlaps_area(repaired.parcels.entries[0].boundary, repaired.parcels.entries[1].boundary),
          "The author could not move a contained legacy parcel out of its neighbor.");
}

void test_passive_parcel_overlay(Ui& ui, const Fixture& fixture) {
    auto saved = SiteFile::open(fixture.site, fixture.root);
    saved.parcels.entries = {{201, false, rect(55, 45, 70, 62)}};
    saved.parcels.next_id = 202;
    saved.save();
    fs::create_directories(fixture.other_site.parent_path());
    write_text(fixture.other_site, "[site]\ncells = 128\ncell_size = 1\n");
    auto other = SiteFile::open(fixture.other_site, fixture.root);
    other.parcels.entries = {{1, true, rect(78, 45, 91, 62)}};
    other.parcels.next_id = 2;
    other.save();
    const auto modified = fs::last_write_time(saved.sidecar);

    const auto passive_at = [](ImVec2 first, ImU32 color) {
        return !parcel_tool_active() && !rendered_draft && !rendered_preview && !rendered_selection &&
               terrain_picks == 0 && rendered_saved_outlines.size() == 1 &&
               rendered_saved_outlines[0].first == color &&
               same_position(rendered_saved_outlines[0].second.first, first);
    };
    const auto hidden = [] {
        return !parcel_tool_active() && rendered_saved_outlines.empty() && !rendered_selection &&
               !rendered_draft && !rendered_preview && terrain_picks == 0;
    };
    constexpr auto blue = IM_COL32(141, 194, 251, 255);
    constexpr auto green = IM_COL32(105, 219, 167, 255);
    const ImVec2 first{55.0f, 45.0f};
    const auto inside = ui.pixel({64, 54});

    begin_hook();
    ui.frame();
    check(show_parcels && passive_at(first, blue) && parcel_button.x < show_parcels_checkbox.x &&
          show_parcels_checkbox.x < history_button.x, "Saved outlines or the adjacent checkbox were missing on entry.");
    ui.click(sculpt_button, false);
    check(*reinterpret_cast<const int*>(ui.site.editor_ptr() + editor_tool_offset) == 2 && passive_at(first, blue),
          "Switching to a stock terrain tool lost the passive outline or activated Parcels.");
    ui.move(inside);
    check(!ImGui::GetIO().WantCaptureMouse, "The passive outline captured the terrain.");
    ui.mouse(true, false);
    ui.move(ui.pixel({73, 57}));
    ui.mouse(false, false);
    check(passive_at(first, blue), "A passive parcel reacted to a stock tool drag.");

    ui.move(show_parcels_checkbox);
    check(ImGui::GetIO().WantCaptureMouse, "The Show parcels checkbox was outside the native toolbar's input capture.");
    ui.click(show_parcels_checkbox, false);
    check(!show_parcels && hidden(), "The checkbox did not hide passive outlines while the tool was closed.");
    const bool previous_history = history_visible;
    ui.click(history_button, false);
    check(history_visible != previous_history && hidden(), "A stock overlay toggle changed parcel visibility.");

    ui.click(parcel_button, false);
    ui.click(inside, true);
    check(parcel_tool_active() && !show_parcels && rendered_selection && rendered_selected_points.size() == 4,
          "Hiding passive outlines disabled the active selection and corner handles.");
    ui.click(show_parcels_checkbox, true);
    check(parcel_tool_active() && show_parcels && rendered_selection, "Showing the overlay deselected the active parcel.");
    ui.click(show_parcels_checkbox, true);
    check(parcel_tool_active() && !show_parcels && rendered_selection,
          "Hiding the overlay closed the editor tool or removed its active outline.");
    ui.click(ui.controls(), true);
    ui.click(ui.pixel({80, 74}), true);
    ui.click(ui.pixel({100, 74}), true);
    ui.click(ui.pixel({92, 92}), true);
    check(rendered_draft && rendered_draft->count == 3, "Hiding passive outlines disabled the active draft.");
    ui.close_panel();
    check(!show_parcels && hidden(), "Closing Parcels showed a draft or reset the overlay preference.");
    ui.click(show_parcels_checkbox, false);
    check(show_parcels && passive_at(first, blue) &&
          SiteFile::open(fixture.site, fixture.root).saved_contents == saved.saved_contents &&
          fs::last_write_time(saved.sidecar) == modified,
          "Re-enabling the passive overlay reopened the tool or wrote authored data.");

    ui.click(parcel_button, false);
    ui.click(inside, true);
    HANDLE lock = CreateFileW(saved.sidecar.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(lock != INVALID_HANDLE_VALUE, "Could not block the test sidecar replacement.");
    ui.click(ui.controls(10.0f, 2), true);
    CloseHandle(lock);
    ui.close_panel();
    check(passive_at(first, blue) && SiteFile::open(fixture.site, fixture.root).saved_contents == saved.saved_contents,
          "The passive overlay showed an unsaved ownership change after its sidecar write failed.");

    ui.click(show_parcels_checkbox, false);
    ui.site.open(fixture.other_site);
    ui.frame();
    check(!show_parcels && hidden(), "Changing sites reset the toolbar preference.");
    ui.click(show_parcels_checkbox, false);
    check(passive_at({78, 45}, green), "A different site reused the previous site's saved outline.");
    other.parcels.entries[0].boundary = rect(81, 48, 94, 65);
    other.save();
    begin_hook();
    ui.frame();
    check(show_parcels && passive_at({81, 48}, green), "Reloading the same site reused stale parcel geometry.");
    ui.site.open(fixture.site);
    ui.frame();
    check(passive_at(first, blue), "Returning to the original site did not restore its saved outline.");
}

void test_penalty_preview(Ui& ui, const Fixture& fixture) {
    const auto read = [&] { return SiteFile::open(fixture.site, fixture.root); };
    const auto original = read().parcels;
    const auto shows = [&](const char* text) { return ui.panel_text.find(text) != std::string::npos; };
    const auto configure = [&](WorkPolicy policy, FineRates rates = {}) {
        auto file = read();
        file.parcels.entries.clear();
        file.parcels.work_policy = policy;
        file.parcels.fine_rates = rates;
        file.save();
        begin_hook();
        ui.frame();
        ui.click(parcel_button, false);
        auto& panel = ui.panel();
        panel.StateStorage.SetInt(panel.GetID("Unauthorized work (map)"), 1);
        ImGui::SetWindowSize(&panel, {340, 640});
        ui.frame();
        ui.frame();
    };
    ui.capture_text = true;
    for (auto policy : {WorkPolicy::allow, WorkPolicy::block}) {
        configure(policy);
        check(shows("Work policy") && !shows("Penalty preview"), "Preview appeared outside Fine mode.");
        ui.close_panel();
    }
    configure(WorkPolicy::fine);
    const auto saved = read().saved_contents;
    check(shows("Penalty preview") && shows("$0") && shows("$500") && shows("$1,581") &&
          shows("$5,000") && shows("$50,000") && shows("$15,811"),
          "The default penalty examples or test volume are incorrect.");
    ui.click(ui.controls(20, 5), true); // Base fine
    ui.type("750");
    check(shows("$7,500") && !shows("$5,000") && read().saved_contents == saved,
          "A live rate edit saved early or did not update the preview.");
    ui.press_key(ImGuiKey_Escape);
    check(shows("$5,000") && read().saved_contents == saved, "Escape did not restore the original preview.");
    ui.click(ui.controls(20, 6), true); // Volume for tenfold fine
    ui.type("0");
    check(shows("Enter valid fine settings") && !shows("$5,000"), "Invalid rates left stale examples.");
    ui.press_key(ImGuiKey_Escape);
    ui.click(ui.controls(20, 6), true);
    ui.press_key(ImGuiKey_Tab);
    ui.frame();
    ui.type("8");
    check(!shows("$15,811") && shows("Test fine $5,000") && read().saved_contents == saved,
          "Test volume did not update or modified the sidecar.");
    ui.press_key(ImGuiKey_A, true);
    ui.type("-1");
    check(shows("Enter a volume of zero or more") && !shows("Test fine"), "Negative test volume was accepted.");
    ui.press_key(ImGuiKey_A, true);
    ui.type("100");
    check(shows("Test fine $100,000") && read().saved_contents == saved, "Preview cap or isolation failed.");
    ui.click(ui.controls(20, 4), true); // Tolerance
    ui.type("1.5");
    check(shows("2.5 m\u00b3 $500") && read().saved_contents == saved, "Tolerance edit did not update the examples.");
    ui.press_key(ImGuiKey_Enter);
    check(read().parcels.fine_rates.tolerance == 1.5 && shows("2.5 m\u00b3 $500"),
          "Committed fine settings and the preview disagree.");
    ui.close_panel();
    configure(WorkPolicy::fine, {0.5, 750.0, 2.0});
    check(shows("0.5 m\u00b3") && shows("3.5 m\u00b3") && shows("$7,500") && shows("$75,000"),
          "The preview ignored saved fractional tolerance or custom rates.");
    auto& panel = ui.panel();
    ImGui::SetWindowSize(&panel, {20 * panel.FontRefSize, 15 * panel.FontRefSize});
    ui.frame();
    ui.frame();
    ui.frame(); // Account for the newly visible vertical scrollbar.
    check(panel.ScrollMax.y > 0 && panel.ContentSize.x <= panel.WorkRect.GetWidth() + 1,
          "The compact preview does not fit the scrollable panel.");
    ui.capture_text = false;
    ui.close_panel();
    auto restore = read();
    restore.parcels = original;
    restore.save();
}

void test_toolbar_and_viewport(NativeSite& site, const Fixture& fixture, MappedImage& image) {
    Ui ui(site, image);
    auto view = ui.camera();
    const Point center{64, 64};
    const auto hit = pick_ground(&view, ui.pixel(center));
    check(hit && std::hypot(hit->x - center.x, hit->z - center.z) < 0.4,
          "Real terrain picking and projection did not agree on the fixture.");
    ui.frame();
    check(!ImGui::FindWindowByName(panel_name), "The Parcels panel appeared before activating its toolbar button.");
    ui.click(parcel_button, false);
    check(parcel_tool_active() && native_tool_transitions == 1 &&
          *reinterpret_cast<int*>(site.editor_ptr() + editor_tool_offset) == stock_select_tool,
          "The native toolbar button did not select Parcels.");
    check(ui.panel().WindowRounding == 6.0f && ImGui::GetStyle().WindowRounding != 6.0f,
          "The panel did not use and restore the native editor-window style.");
    check(has_draw_color(ui.panel(), ui.editor_color(ImGuiCol_WindowBg)) &&
          has_draw_color(ui.panel(), ui.editor_color(ImGuiCol_TitleBgActive)) &&
          has_draw_color(ui.panel(), ui.editor_color(ImGuiCol_Text)) &&
          has_draw_color(ui.panel(), ui.editor_color(ImGuiCol_Button)) &&
          !has_draw_color(ui.panel(), framework::gui::paper::sheet),
          "The Parcels window and action button did not inherit the host editor style.");

    ui.move(ui.pixel(center));
    check(!stock_highlighted, "A stock tool was highlighted while Parcels was active.");
    ui.mouse(true, false, 3);
    ui.mouse(false, false, 3);
    MouseEvent wheel{0x403, {}, 0};
    event_hook(&wheel);
    check(wheel.type == 0x403, "The native camera lost the wheel event.");

    ui.click(ui.controls(), true); // New parcel
    ui.click(ui.pixel({31, 31}), true);
    ui.click(ui.pixel({95, 33}), true);
    ui.click(ui.pixel({65, 91}), true);
    test_panel_input(ui);
    ui.move(ui.pixel({70, 68}));
    check(rendered_native_outlines > 0, "The installed game's outline routine did not draw the draft.");
    ui.click(ui.controls(), true); // Finish parcel

    auto saved = SiteFile::open(fixture.site, fixture.root);
    check(saved.parcels.entries.size() == 1 && saved.parcels.entries[0].id == 1 &&
          saved.parcels.entries[0].boundary.size() == 3 &&
          !saved.parcels.entries[0].starts_player_owned && !saved.parcels.entries[0].value &&
          saved.parcels.entries[0].sale_availability == SaleAvailability::never,
          "A newly drawn parcel did not receive the expected defaults.");
    const auto first = saved.parcels.entries[0].boundary[0];

    const auto& style = ImGui::GetStyle();
    ui.click(ui.controls(10.0f, 2), true);
    check(SiteFile::open(fixture.site, fixture.root).parcels.entries[0].starts_player_owned,
          "The starting ownership checkbox did not save its value.");
    ui.click(ui.controls(10.0f, 3), true);
    ui.move(ui.pixel(first));
    ui.mouse(true, true);
    ui.move(ui.pixel({43, 26}));
    ui.mouse(false, true);
    ui.click(ui.pixel({67, 29.5}), true); // Insert a corner along the edited edge.
    ui.click(ui.controls(), true); // Apply boundary

    saved = SiteFile::open(fixture.site, fixture.root);
    check(saved.parcels.entries.size() == 1 && saved.parcels.entries[0].id == 1 &&
          saved.parcels.entries[0].starts_player_owned && saved.parcels.entries[0].boundary.size() == 4 &&
          saved.parcels.entries[0].boundary[0].x > first.x + 5,
          "Boundary drag did not save the edited point with its existing ID and starting flag.");

    test_parcel_metadata(ui, fixture);
    test_parcel_move(ui, fixture);
    ui.click(ui.controls(), true); // New parcel.
    ui.click(ui.pixel({28, 77}), true);
    const float cancel_x = ImGui::CalcTextSize("Finish parcel").x + ImGui::CalcTextSize("Undo corner").x +
                           4.0f * style.FramePadding.x + 2.0f * style.ItemSpacing.x + 10.0f;
    ui.click(ui.controls(cancel_x), true);
    check(SiteFile::open(fixture.site, fixture.root).parcels.entries.size() == 1,
          "Cancel wrote an unfinished parcel.");

    ui.click(select_button, true);
    check(!parcel_tool_active(), "Clicking the stock Select tool did not exit Parcels.");
    ui.click(ui.pixel(center), false);
    begin_hook();
    ui.frame();
    ui.click(parcel_button, false);
    ui.click(ui.pixel({65, 55}), true);
    ui.click(ui.controls(10.0f, 2), true);
    saved = SiteFile::open(fixture.site, fixture.root);
    check(saved.parcels.entries[0].id == 1 && !saved.parcels.entries[0].starts_player_owned &&
          saved.parcels.entries[0].value == 25000 &&
          saved.parcels.entries[0].sale_availability == SaleAvailability::always &&
          saved.parcels.entries[0].boundary.size() == 4 && saved.parcels.entries[0].boundary[0].x > first.x + 5,
          "The reopened editor did not preserve the parcel's boundary, ID, and metadata.");

    test_click_to_close(ui, fixture);
    test_neighbor_snap(ui, fixture);
    test_collision_editor(ui, fixture);
    test_legacy_overlaps(ui, fixture);
    test_corner_drag_snap(ui, fixture, false);
    test_corner_drag_snap(ui, fixture, true);
    test_corner_drag_crossing(ui, fixture);
    test_legacy_corner_repair(ui, fixture, false);
    test_legacy_corner_repair(ui, fixture, true);
    test_resale_authoring(ui, fixture);
    test_parcel_dropdown(ui, fixture);
    ui.click(parcel_button, true);
    check(!parcel_tool_active(), "Clicking Parcels again did not exit the tool.");
    NativeSite::put(site.editor, editor_tool_offset, 0);
    NativeSite::put(site.editor, editor_card_offset, 2);
    ui.click(parcel_button, false);
    ui.close_panel();
    check(!parcel_tool_active() && !ImGui::FindWindowByName(panel_name)->Active &&
          *reinterpret_cast<int*>(site.editor_ptr() + editor_tool_offset) == 0 &&
          *reinterpret_cast<int*>(site.editor_ptr() + editor_card_offset) == 2,
          "Closing the panel did not restore the previous native tool.");
    ui.click(ui.pixel(center), false);
    test_passive_parcel_overlay(ui, fixture);
    test_simple_paper_panel();
    test_penalty_preview(ui, fixture);
}

void test_persistence(const Fixture& fixture) {
    const Boundary concave{{-2, 1}, {6, 1}, {6, 6}, {3, 3}, {-2, 6}};
    check(!boundary_error(concave) && contains(concave, {1, 2}) && contains(concave, {6, 2}) &&
          !contains(concave, {3, 5}), "Polygon containment or edge handling is incorrect.");
    check(boundary_error({{0, 0}, {4, 4}, {0, 4}, {4, 0}}), "Crossing polygon was accepted.");
    check(boundary_error({{0, 0}, {4, 0}, {2, 0}, {2, 2}}), "Doubled-back edge was accepted.");
    check(boundary_error({{0, 0}, {6, 0}, {7, 0}}), "Zero area was accepted.");

    auto first = SiteFile::open(fixture.site, fixture.root);
    auto stale = SiteFile::open(fixture.site, fixture.root);
    const auto next_id = first.parcels.next_id;
    first.parcels.entries.clear();
    first.save();
    expect_error([&] { stale.save(); });
    first = SiteFile::open(fixture.site, fixture.root);
    check(first.parcels.entries.empty() && first.parcels.add(concave) == next_id,
          "A deleted parcel ID was reused after reopening.");

    // Read a file with the fields and layout written by the 0.1.0 package.
    write_text(first.sidecar, "format = 1\nnext_id = 9\n[[parcels]]\nid = 8\n"
                             "starts_player_owned = true\nboundary = [[1, 1], [20, 1], [20, 20]]\n");
    auto existing = SiteFile::open(fixture.site, fixture.root);
    check(existing.parcels.entries[0].id == 8 && existing.parcels.entries[0].starts_player_owned &&
          !existing.parcels.entries[0].value && existing.parcels.entries[0].sale_availability == SaleAvailability::never &&
          !existing.parcels.entries[0].allow_resale.has_value() && !existing.parcels.entries[0].allows_resale(),
          "The existing v1 sidecar could not be read.");
    existing.save();
    const auto legacy = SiteFile::open(fixture.site, fixture.root);
    check(legacy.parcels.entries[0].boundary[2].z == 20 &&
          legacy.saved_contents.find("\nvalue =") == std::string::npos &&
          legacy.saved_contents.find("\nsale_availability =") == std::string::npos &&
          legacy.saved_contents.find("\nallow_resale =") == std::string::npos,
          "Resaving a legacy parcel changed its boundary or explicitly set metadata.");
    for (const char* invalid : {"value = -1\n", "value = 0.5\n", "value = \"8\"\n",
                                "sale_availability = \"unknown\"\n", "sale_availability = true\n",
                                "allow_resale = 0\n", "allow_resale = \"true\"\n"}) {
        write_text(existing.sidecar, (legacy.saved_contents + invalid).c_str());
        expect_error([&] { SiteFile::open(fixture.site, fixture.root); });
    }
    write_text(existing.sidecar, "format = 2\nnext_id = 1\nparcels = []\n");
    expect_error([&] { SiteFile::open(fixture.site, fixture.root); });
}

void test_collision_geometry() {
    const auto square = rect(0, 0, 4, 4);
    auto reversed = square;
    std::reverse(reversed.begin(), reversed.end());
    check(overlaps_area(square, reversed) && overlaps_area(square, rect(1, 1, 3, 3)),
          "Identical or contained polygons did not count as area overlaps.");
    check(overlaps_area(square, rect(-1, 1, 5, 3)) && overlaps_area(square, rect(2, 0, 6, 4)),
          "Crossing edges or same-side collinear edges missed an area overlap.");
    check(!overlaps_area(square, rect(4, 0, 8, 4)) && !overlaps_area(square, rect(4, 1, 8, 3)) &&
          !overlaps_area(square, rect(4, 4, 8, 8)),
          "A full edge, partial edge, or corner contact counted as area overlap.");
    check(!overlaps_area({{0, 0}, {4, 0}, {0, 4}}, {{4, 0}, {4, 4}, {0, 4}}),
          "A shared diagonal counted as area overlap.");
    const Boundary elbow{{0, 0}, {8, 0}, {8, 2}, {2, 2}, {2, 8}, {0, 8}};
    check(!overlaps_area(elbow, rect(2, 2, 6, 6)) && overlaps_area(elbow, rect(1, 1, 6, 6)),
          "The concave notch was treated like its convex hull, or the elbow missed an actual overlap.");

    Parcels parcels;
    const auto moving_id = parcels.add(square);
    parcels.add(rect(8, -4, 14, 12));
    expect_error([&] { parcels.add(rect(1, 1, 3, 3)); });
    const ParcelTranslation movement(parcels.entries.front(), parcels);
    const Point contact = movement.resolve({}, {30, 2});
    const Point slide = movement.resolve(contact, {30, 5});
    const Point away = movement.resolve(slide, {-2, 5});
    check(moving_id == 1 && std::abs(contact.x - 4.0) < 1e-8 && std::abs(contact.z - 2.0) < 1e-8 &&
          std::abs(slide.x - 4.0) < 1e-8 && std::abs(slide.z - 5.0) < 1e-8 &&
          std::abs(away.x + 2.0) < 1e-8 && !movement.overlaps_at(contact) && !movement.overlaps_at(slide),
          "Continuous parcel motion tunneled, failed to slide, or stuck when moved away.");

    Parcels wedge_site;
    wedge_site.add({{32, 42}, {57, 42}, {56, 54.16}, {32, 54.16}});
    wedge_site.add(rect(65, 34, 94, 80));
    wedge_site.add(rect(64.5, 53.5, 65, 55)); // This fits inside the remaining wedge gap.
    const ParcelTranslation blocked(wedge_site.entries.front(), wedge_site);
    const Point stopped = blocked.resolve({}, {20, 0});
    const auto rigid = translate_boundary(wedge_site.entries.front().boundary, stopped);
    check(std::abs(stopped.x - 8.0) < 1e-8 && !blocked.overlaps_at(stopped) &&
          !blocked.align_edge(rigid, {20, 0}, {{0, 0}, {128, 128}}, false),
          "Edge alignment would have covered a third parcel instead of keeping the safe contact.");
}

}

int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    try {
        check(argc == 2, "Pass the installed dirttown.exe path.");
        Fixture fixture;
        NativeSite site(fixture.site);
        MappedImage image(argv[1]);
        diagnostic_image = image.base;
        AddVectoredExceptionHandler(1, &report_access_fault);
        MLApi api{};
        api.version = 4;
        api.game = image.base;
        api.Log = &test_log;
        api.HookCall = &test_hook;
        api.game_id = "different";
        check(!install_editor(api) && registered == 0, "Hook attempted for an unsupported build.");
        api.game_id = target_build;
        check(calls(api, begin_session_call, begin_session_target), "Unexpected editor session call target.");
        rejected_hook = editor_event_call;
        check(!install_editor(api) && !enabled, "A partial hook installation enabled the parcel tool.");
        rejected_hook = 0;
        registered = 0;
        check(install_editor(api) && registered == 5, "The installed image failed its native call or ABI checks.");
        native.button = &button_fixture;
        native.same_line = &ImGui::SameLine;
        native.set_tool = &tool_fixture;
        real_outline = native.outline;
        native.outline = &track_native_outline;
        real_pick = native.pick;
        native.pick = &track_native_pick;
        image.bind_math_and_memory();
        check(site_path(site.site_ptr()) == fixture.site.lexically_normal() &&
              site_bounds(site.site_ptr())->max.x == 128, "The editor bridge did not read its site fixture.");

        test_collision_geometry();
        test_toolbar_and_viewport(site, fixture, image);
        test_persistence(fixture);
        puts("PASS: live penalty preview, passive parcel overlay, native editor input, geometry, and resale metadata round-trip");
        return 0;
    } catch (const std::exception& error) {
        fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}

