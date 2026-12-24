#define LAND_LEGACY_FIXTURE
#include "../native_market.cpp"
#include "../native_economy.cpp"
#include "../native_work.cpp"
#include "../parcel_geometry.hpp"

#include <cstdio>
#include <fstream>
#include <functional>
#include <thread>

extern "C" const LO_Api* LO_GetApi(uint32_t version);

using namespace land_ownership;
namespace fs = std::filesystem;

namespace {

uintptr_t mapped_test_base = 0;

LONG WINAPI report_fault(EXCEPTION_POINTERS* fault) {
    const auto& info = *fault->ExceptionRecord;
    const auto address = reinterpret_cast<uintptr_t>(info.ExceptionAddress);
    fprintf(stderr, "Native fixture fault 0x%08lx, ip=0x%llx (image base 0x%llx), access=0x%llx\n",
            info.ExceptionCode, static_cast<unsigned long long>(address),
            static_cast<unsigned long long>(mapped_test_base),
            static_cast<unsigned long long>(info.NumberParameters >= 2 ? info.ExceptionInformation[1] : 0));
    return EXCEPTION_EXECUTE_HANDLER;
}

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

bool draw_color(const ImGuiWindow& window, ImU32 color) {
    return std::any_of(window.DrawList->VtxBuffer.begin(), window.DrawList->VtxBuffer.end(),
                       [color](const ImDrawVert& vertex) { return vertex.col == color; });
}

struct StyleSnapshot {
    const int colors = ImGui::GetCurrentContext()->ColorStack.Size;
    const int vars = ImGui::GetCurrentContext()->StyleVarStack.Size;
    const int fonts = ImGui::GetCurrentContext()->FontStack.Size;
    const ImVec2 padding = ImGui::GetStyle().WindowPadding;
    const ImU32 background = ImGui::GetColorU32(ImGuiCol_WindowBg);
    const ImU32 button = ImGui::GetColorU32(ImGuiCol_Button);

    void verify() const {
        const auto& context = *ImGui::GetCurrentContext();
        check(colors == context.ColorStack.Size && vars == context.StyleVarStack.Size && fonts == context.FontStack.Size &&
              padding.x == ImGui::GetStyle().WindowPadding.x && padding.y == ImGui::GetStyle().WindowPadding.y &&
              background == ImGui::GetColorU32(ImGuiCol_WindowBg) && button == ImGui::GetColorU32(ImGuiCol_Button),
              "A paper surface leaked styling into the host frame.");
    }
};

void test_paper_buttons() {
    namespace ui = framework::gui;
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {500.0f, 250.0f};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    struct Button {
        ImVec2 min, max;
        bool clicked, hovered;
        std::vector<ImDrawVert> shape, hover_ring;
    };
    const auto frame = [&](bool disable_dark = false, int focus_item = -1) {
        ImGui::NewFrame();
        const StyleSnapshot style;
        ImGui::SetNextWindowPos({56.0f, 40.0f}, ImGuiCond_Always);
        ImGui::SetNextWindowSize({376.0f, 160.0f}, ImGuiCond_Always);
        std::array<Button, 3> result{};
        {
            const ui::PaperWindow window("Buttons###paper_states", ImGuiWindowFlags_NoDecoration |
                                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
            for (int i = 0; i < 3; ++i) {
                auto& button = result[i];
                auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
                const int first = vertices.Size;
                if (i == focus_item) ImGui::SetKeyboardFocusHere();
                ImGui::BeginDisabled(i == 1 && disable_dark);
                button.clicked = i == 2 ? ui::paper_close(26.0f) :
                    ui::paper_button(i == 0 ? "Ordinary" : "Emphasized", {142, 34},
                                     i == 0 ? ui::PaperAction::normal : ui::PaperAction::primary);
                button.min = ImGui::GetItemRectMin();
                button.max = ImGui::GetItemRectMax();
                button.hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_NoNavOverride);
                ImGui::EndDisabled();
                for (int j = first; j < vertices.Size; ++j) {
                    const auto& v = vertices[j];
                    constexpr ImU32 rgb = ~IM_COL32_A_MASK;
                    const bool red = (v.col & rgb) == (ui::paper::red & rgb);
                    (red ? button.hover_ring : button.shape).push_back(v);
                }
                if (!i) ImGui::SameLine(0.0f, 28.0f);
            }
        }
        style.verify();
        ImGui::Render();
        return result;
    };
    const auto point = [](const Button& button) { return ImVec2{button.min.x + 20, button.min.y + 10}; };
    const auto move = [&](ImVec2 target) { io.AddMousePosEvent(target.x, target.y); };
    const auto has_face = [](const Button& button, ImU32 color) {
        const auto starts_at_origin = [&](const ImDrawVert& v) {
            return v.col == color && v.pos.x == button.min.x && v.pos.y == button.min.y;
        };
        return std::any_of(button.shape.begin(), button.shape.end(), starts_at_origin) ||
               std::any_of(button.hover_ring.begin(), button.hover_ring.end(), starts_at_origin);
    };
    const auto color_present = [](const std::vector<ImDrawVert>& vertices, ImU32 color) {
        return std::any_of(vertices.begin(), vertices.end(), [color](const ImDrawVert& v) { return v.col == color; });
    };
    const auto same_vertex = [](const ImDrawVert& a, const ImDrawVert& b) {
        return a.pos.x == b.pos.x && a.pos.y == b.pos.y && a.uv.x == b.uv.x && a.uv.y == b.uv.y && a.col == b.col;
    };
    const auto idle = frame();
    const auto check_hover = [&](const Button& button, int i) {
        check(button.hovered && color_present(button.hover_ring, ui::paper::red) &&
              std::equal(idle[i].shape.begin(), idle[i].shape.end(), button.shape.begin(), button.shape.end(), same_vertex),
              "Hover changed the paper button face, label, or inner frame.");
        for (const auto& v : button.hover_ring)
            check(v.pos.x < button.min.x || v.pos.x > button.max.x || v.pos.y < button.min.y || v.pos.y > button.max.y,
                  "The red hover frame crossed into the original button.");
    };
    check(!has_face(idle[0], ui::paper::ink) && !color_present(idle[0].shape, ui::paper::button) &&
          color_present(idle[0].shape, ui::paper::ink) && has_face(idle[1], ui::paper::ink) &&
          color_present(idle[1].shape, ui::paper::sheet), "Idle paper buttons lost their transparent/dark face and label colors.");
    for (int i = 0; i < 2; ++i) {
        check(color_present(idle[i].shape, ui::paper::button_border) && idle[i].hover_ring.empty(),
              "An idle paper button lacks the dark frame or has a red hover ring.");
        move(point(idle[i]));
        const auto hot = frame();
        check_hover(hot[i], i);
        check(hot[1 - i].hover_ring.empty(), "Hover highlighted a second button.");

        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        const auto held = frame()[i];
        const auto has_red = [&](const auto& matches) {
            return std::any_of(held.hover_ring.begin(), held.hover_ring.end(), [&](const ImDrawVert& vertex) {
                return vertex.col == ui::paper::red && matches(vertex.pos);
            });
        };
        const auto& hover_frame = hot[i].hover_ring;
        const bool outer = held.hover_ring.size() >= hover_frame.size() &&
            std::equal(hover_frame.begin(), hover_frame.end(), held.hover_ring.end() - hover_frame.size(), same_vertex);
        const auto near_corner = [&](ImVec2 p) {
            return p.x >= held.min.x && p.x <= held.min.x + 2.0f && p.y >= held.min.y && p.y <= held.min.y + 2.0f;
        };
        const bool inner_red = has_red([&](ImVec2 p) { return near_corner(p) && p.x > held.min.x && p.y > held.min.y; });
        const bool keyline = std::any_of(held.shape.begin(), held.shape.end(), [&](const ImDrawVert& v) {
            return v.col == ui::paper::sheet && near_corner(v.pos);
        });
        const bool red_label = has_red([&](ImVec2 p) {
            return p.x > held.min.x + 8.0f && p.x < held.max.x - 8.0f &&
                   p.y > held.min.y + 7.0f && p.y < held.max.y - 7.0f;
        });
        check(!held.clicked && outer && (i == 0 ? inner_red : keyline) && !color_present(held.shape, ui::paper::button_border) &&
              !has_face(held, ui::paper::ink) && has_face(held, ui::paper::red) == (i == 1) && red_label == (i == 0) &&
              color_present(held.shape, ui::paper::sheet) == (i == 1),
              "A pressed paper button lost its face, outer ring, inner border or keyline, or label contrast.");
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        const auto released = frame()[i];
        check(released.clicked, "The paper button did not activate on pointer release.");
        check_hover(released, i);
    }
    const auto disabled = frame(true);
    check(!disabled[1].hovered && disabled[1].hover_ring.empty(), "A disabled button showed the actionable hover treatment.");

    move({idle[0].min.x - 2.0f, point(idle[0]).y});
    check(!frame()[0].hovered, "The decorative hover ring enlarged the pointer hit area.");

    const auto icon_width = [](const Button& button) {
        float min = FLT_MAX, max = -FLT_MAX;
        for (const auto& v : button.hover_ring) {
            min = std::min(min, v.pos.x);
            max = std::max(max, v.pos.x);
        }
        return max - min;
    };
    check(idle[2].shape.empty() && icon_width(idle[2]) > 0.0f,
          "The close X did not render as a separate icon on bare paper.");
    move(point(idle[2]));
    const auto hot_icon = frame()[2];
    check(hot_icon.hovered && hot_icon.shape.empty() && icon_width(hot_icon) > icon_width(idle[2]),
          "Close hover did not simply thicken the red X.");
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    const auto held_icon = frame()[2];
    check(!held_icon.clicked && held_icon.shape.empty() &&
          std::equal(hot_icon.hover_ring.begin(), hot_icon.hover_ring.end(),
                     held_icon.hover_ring.begin(), held_icon.hover_ring.end(), same_vertex),
          "Holding the close X changed its hover appearance or fired early.");
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    check(frame()[2].clicked, "The close X did not activate on release.");

    move({20, 20});
    for (const int item : {1, 2}) {
        frame(false, item);
        frame();
        ImGui::SetNavCursorVisible(true);
        io.AddKeyEvent(ImGuiKey_Space, true);
        const auto key_down = frame();
        io.AddKeyEvent(ImGuiKey_Space, false);
        const auto key_up = frame();
        check(key_down[item].clicked || key_up[item].clicked, "A paper control lost keyboard activation.");
        if (item == 1) check(key_up[item].hover_ring.empty(), "The button stayed pressed after keyboard release.");
        else check(key_up[item].shape.empty() && icon_width(key_up[item]) > icon_width(idle[item]),
                   "Keyboard focus added a frame around the close X or failed to emphasize its stroke.");
    }
    ImGui::DestroyContext();
}

struct GameImage {
    HANDLE file;
    HANDLE mapping;
    uint8_t* base;
    explicit GameImage(const wchar_t* filename) {
        file = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        check(file != INVALID_HANDLE_VALUE, "The game image could not be opened.");
        mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr);
        check(mapping, "The game image could not be mapped.");
        base = static_cast<uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        check(base, "The game image view could not be created.");
    }
    ~GameImage() {
        UnmapViewOfFile(base);
        CloseHandle(mapping);
        CloseHandle(file);
    }

    template<class T>
    void write(uintptr_t rva, T value) const {
        DWORD before = 0;
        check(VirtualProtect(base + rva, sizeof(value), PAGE_EXECUTE_WRITECOPY, &before),
              "Could not bind a test image import.");
        std::memcpy(base + rva, &value, sizeof(value));
        DWORD ignored = 0;
        VirtualProtect(base + rva, sizeof(value), before, &ignored);
    }

    void bind_file_and_crt_imports() const {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        const auto& relocations = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        const auto preferred = pe->OptionalHeader.ImageBase;
        const auto actual = reinterpret_cast<uintptr_t>(base);
        for (size_t offset = 0; actual != preferred && offset < relocations.Size;) {
            const auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(base + relocations.VirtualAddress + offset);
            if (!block->SizeOfBlock) break;
            const auto* entries = reinterpret_cast<const WORD*>(block + 1);
            for (size_t i = 0; i < (block->SizeOfBlock - sizeof(*block)) / sizeof(WORD); ++i) {
                if (entries[i] >> 12 != IMAGE_REL_BASED_DIR64) continue;
                const auto rva = block->VirtualAddress + (entries[i] & 0xfff);
                const auto old = *reinterpret_cast<const uintptr_t*>(base + rva);
                if (old >= preferred && old < preferred + pe->OptionalHeader.SizeOfImage)
                    write(rva, actual + (old - preferred));
            }
            offset += block->SizeOfBlock;
        }
        const auto& directory = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        auto* imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
        for (; imports->Name; ++imports) {
            const char* name = reinterpret_cast<const char*>(base + imports->Name);
            if (std::strncmp(name, "api-ms-win-crt-", 15) != 0 && _stricmp(name, "KERNEL32.dll") != 0) continue;
            const auto module = GetModuleHandleA(name) ? GetModuleHandleA(name) : LoadLibraryA(name);
            check(module, "Could not resolve a Windows CRT or file import.");
            auto* thunk = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + imports->OriginalFirstThunk);
            auto slot = imports->FirstThunk;
            for (; thunk->u1.AddressOfData; ++thunk, slot += sizeof(IMAGE_THUNK_DATA64)) {
                const auto* by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + thunk->u1.AddressOfData);
                const auto symbol = IMAGE_SNAP_BY_ORDINAL64(thunk->u1.Ordinal)
                    ? GetProcAddress(module, MAKEINTRESOURCEA(IMAGE_ORDINAL64(thunk->u1.Ordinal)))
                    : GetProcAddress(module, by_name->Name);
                if (symbol) write(slot, symbol);
            }
        }
        // The executable's logging sink depends on the running game loop.
        // Private negative-path fixtures can discard those diagnostics.
        write<uint8_t>(0x1AFF790, 0xC3);
    }

    void route_profile_write() const {
        // The private image's logging sink already returns at its entry point.
        // Put an absolute jump in its unused body so the native rel32 call can reach the fixture hook.
        constexpr uintptr_t relay = 0x1AFF7A0;
        constexpr uintptr_t call = 0xB6EA59;
        std::array<uint8_t, 12> jump{0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
        const auto target = reinterpret_cast<uintptr_t>(&economy::write_profile);
        std::memcpy(jump.data() + 2, &target, sizeof target);
        write(relay, jump);
        write(call + 1, static_cast<int32_t>(relay - (call + 5)));
        check(FlushInstructionCache(GetCurrentProcess(), nullptr, 0), "Could not flush the private image edits.");
    }

    void set_player_directory(const std::string& directory) const {
        // Prime the actual native getter's initialized string in the private image.
        write(0x20956C0, economy::String{directory.c_str(), directory.size(), {}});
        write<uint8_t>(0x20956A0, 1);
    }
};

Boundary square(double x, double z) {
    return {{x, z}, {x + 18, z}, {x + 18, z + 18}, {x, z + 18}};
}

struct TestSite {
    fs::path filename;
    std::string native_path;
    std::vector<uint8_t> memory;

    TestSite(const fs::path& root, const wchar_t* name, const wchar_t* profile = L"123") : memory(0x27000, 0) {
        filename = root / profile / L"sites" / name / (std::wstring(name) + L".toml");
        fs::create_directories(filename.parent_path());
        std::ofstream(filename) << "[site]\ncells = 128\n";
        auto sidecar = SiteFile::open(filename, root);
        sidecar.parcels = {5, {
            {1, true, square(10, 10), 0, SaleAvailability::never},
            {2, false, square(35, 30), 0, SaleAvailability::always},
            {3, false, square(60, 50), 250, SaleAvailability::always},
            {4, false, square(90, 82), 0, SaleAvailability::occasionally},
        }};
        sidecar.save();
        native_path = filename.u8string();
        put(filename_offset, NativeString{native_path.c_str(), native_path.size(), {}});
        put(site_rect_offset, std::array<int, 4>{0, 0, 128, 128});
        put(map_cell_size_offset, 1.0f);
        put(balance_offset, 1000.0);
        put(tick_offset, uint32_t{10000});
        reset_tree();
    }

    template<class T>
    void put(size_t offset, const T& value) { std::memcpy(memory.data() + offset, &value, sizeof(value)); }
    uintptr_t address() const { return reinterpret_cast<uintptr_t>(memory.data()); }
    uintptr_t class_tree() const { return address() + 0x11470; }

    void reset_tree() {
        put(0x11470, std::array<uintptr_t, 6>{0, 0, 0, class_tree() + 8, class_tree() + 8, 0});
    }
};

struct Scratch {
    fs::path directory;
    Scratch() {
        wchar_t base[MAX_PATH]{};
        wchar_t unique[MAX_PATH]{};
        check(GetTempPathW(MAX_PATH, base) > 0 && GetTempFileNameW(base, L"LOR", 0, unique) &&
              DeleteFileW(unique), "Could not create a temporary profile.");
        directory = unique;
        check(fs::create_directory(directory) && SetEnvironmentVariableW(L"APPDATA", directory.c_str()),
              "Could not redirect the test profile.");
    }
    ~Scratch() {
        std::error_code error;
        for (const auto profile : {L"123", L"124"}) {
            const auto account = directory / L"Dirt Town" / profile;
            for (const std::wstring site : {L"market_a", L"market_b"}) {
                const auto folder = account / L"sites" / site;
                fs::remove(folder / (site + L".toml"), error);
                fs::remove(folder / (site + L".land-ownership.toml"), error);
                fs::remove(folder, error);
            }
            fs::remove(account / L"sites", error);
            fs::remove(account / L"player" / L"owned.toml", error);
            fs::remove(account / L"player", error);
            fs::remove(account, error);
        }
        fs::remove(directory / L"Dirt Town", error);
        fs::remove(directory, error);
    }
};

std::function<void()> run_fixture;
std::vector<std::string> save_output;
std::vector<std::string> stock_applied;
int stock_pause_calls = 0;
int last_stock_pause_frame = -1;
bool stock_minimap = true;
bool capture_after_stock = false;
int hook_count = 0;
uint32_t reject_call = 0;
constexpr ImTextureID stock_texture = 0xCAFE;
constexpr ImVec2 stock_map_origin{733, 214};
constexpr ImVec2 stock_map_size{332, 292};
int stock_map_draws = 0;
int height_samples = 0;
work::Column tool_column{};
unsigned tool_edits = 0;
uint8_t* fill_flags_fixture = nullptr;
uint32_t settle_cell_fixture = 0;

const work::Column* column_mock(uintptr_t, uint32_t) { return &tool_column; }

void edit_mock(uintptr_t, uint32_t, const work::Column* column) {
    tool_column = *column;
    ++tool_edits;
}

void fill_mock(uintptr_t terrain, const work::FillCell* cell, const work::Column* column) {
    edit_mock(terrain, cell->index, column);
}

void layers_mock(uintptr_t, uint32_t, work::Range<work::Column>* layers) { layers->count = 0; }
bool grain_test_mock(uintptr_t, uint32_t) { return false; }

void settle_mock(uintptr_t site) {
    check(work::check_grain_placement<0>(site + work::terrain_offset, settle_cell_fixture) &&
          work::check_grain_placement<1>(site + work::terrain_offset, settle_cell_fixture) &&
          fill_flags_fixture[settle_cell_fixture] == 0,
          "Block mode did not exclude the unauthorized cell from native settlement.");
}

void log_fixture(const char*, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
}

int run_mock(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
             uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t q) {
    check(q == 91, "The outer gameplay wrapper lost a native argument.");
    run_fixture();
    return 7;
}

void visit_mock(uintptr_t) {}
void* finish_profile_mock(void* buffer, int value, size_t size) { return std::memset(buffer, value, size); }

void complete_profile_load() {
    uint8_t scratch = 1;
    check(finish_profile(&scratch, 0, sizeof scratch) == &scratch && scratch == 0,
          "Profile hook did not forward the native buffer clear.");
}

void apply_mock(uintptr_t, uintptr_t address, uintptr_t, float, uintptr_t) {
    NativeRange range{};
    check(read_native(address + loaded_strings_offset, range), "The apply hook lost the native save range.");
    stock_applied.clear();
    for (size_t i = 0; i < range.count; ++i) {
        const auto& value = reinterpret_cast<const NativeString*>(range.first)[i];
        stock_applied.emplace_back(value.data, value.size);
    }
}

bool collect_mock(uintptr_t, uintptr_t, uintptr_t data) {
    append_native_string(data + collected_strings_offset, "stock_vehicle");
    append_native_string(data + collected_strings_offset, "dynamic_missions:1:fixture:0:accepted");
    return true;
}

bool collect_fixture(uintptr_t site, bool async = false) {
    std::array<uintptr_t, 180> state{};
    const auto data = reinterpret_cast<uintptr_t>(state.data());
    const bool result = (async ? collect_async : collect_now)(site, 0, data);
    const auto& range = *reinterpret_cast<const NativeRange*>(data + collected_strings_offset);
    check(valid_strings(range), "Native save collection produced an invalid range.");
    save_output.clear();
    auto* rows = reinterpret_cast<NativeString*>(range.first);
    for (size_t i = 0; i < range.count; ++i) {
        save_output.emplace_back(rows[i].data, rows[i].size);
        economy::native.release_string(reinterpret_cast<uintptr_t>(&rows[i]));
    }
    reinterpret_cast<void (*)(uintptr_t)>(api->game + 0x1CFA970)(range.first);
    return result;
}

void draw_minimap_fixture() {
    ImGui::SetNextWindowPos({840, 140}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({280, 250}, ImGuiCond_Always);
    ImGui::Begin("minimap", nullptr, ImGuiWindowFlags_NoInputs);
    ImGui::End();
}

int paint_map_mock(ImDrawList* draw, uintptr_t, uintptr_t cache, uint64_t origin_arg, uint64_t size_arg, uintptr_t) {
    ++stock_map_draws;
    const auto origin = unpack_vec(origin_arg);
    const auto size = unpack_vec(size_arg);
    const auto& map = *reinterpret_cast<const MapCache*>(cache);
    draw->AddImage(map.texture, origin, {origin.x + size.x, origin.y + size.y});
    return -1;
}

int pause_mock(uintptr_t site, unsigned, uintptr_t, bool, unsigned, unsigned, uintptr_t cache, uintptr_t,
               uintptr_t markers, uintptr_t,
               uintptr_t, bool, uintptr_t, uintptr_t, unsigned, uintptr_t) {
    ++stock_pause_calls;
    last_stock_pause_frame = ImGui::GetFrameCount();
    ImGui::SetNextWindowPos({180, 90}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({920, 670}, ImGuiCond_Always);
    ImGui::Begin("esc card");
    ImGui::TextUnformatted("JOBS");
    if (cache && reinterpret_cast<const MapCache*>(cache)->texture != ImTextureID_Invalid)
        capture_pause_map(ImGui::GetWindowDrawList(), site, cache, pack_vec(stock_map_origin),
                          pack_vec(stock_map_size), markers);
    ImGui::End();
    if (stock_minimap) draw_minimap_fixture();
    return 0;
}

bool checkpoint_write_success = true;

void checkpoint_writer_mock(uintptr_t data, uintptr_t) {
    *reinterpret_cast<uint8_t*>(data + save_succeeded_offset) = checkpoint_write_success ? 1 : 0;
}

int find_hook(const char* mod, uint32_t call, uint32_t target, void*, void** original) {
    check(std::strcmp(mod, "land_ownership") == 0, "Unexpected mod ID.");
    const auto at = api->game + call;
    int32_t displacement = 0;
    std::memcpy(&displacement, at + 1, sizeof displacement);
    check(at[0] == 0xE8 && static_cast<int64_t>(call) + displacement + 5 == target,
          "A guarded runtime RVA changed on the installed image.");
    if (call == reject_call) return 0;
    ++hook_count;
    switch (target) {
    case 0x969D30: *original = reinterpret_cast<void*>(&run_mock); break;
    case 0xE97740: *original = reinterpret_cast<void*>(&visit_mock); break;
    case 0x10E3150: *original = reinterpret_cast<void*>(&apply_mock); break;
    case 0x10DB020: *original = reinterpret_cast<void*>(&collect_mock); break;
    case 0x12B2A30: *original = reinterpret_cast<void*>(&pause_mock); break;
    case 0x12ED490: *original = reinterpret_cast<void*>(&paint_map_mock); break;
    case save_writer_rva: *original = reinterpret_cast<void*>(&checkpoint_writer_mock); break;
    case 0x19CFCF8: *original = reinterpret_cast<void*>(&finish_profile_mock); break;
    case 0x8AD9A0: *original = reinterpret_cast<void*>(api->game + target); break;
    case work::cut_layers: *original = reinterpret_cast<void*>(&layers_mock); break;
    case work::cut_edit: *original = reinterpret_cast<void*>(&edit_mock); break;
    case work::fill_edit: *original = reinterpret_cast<void*>(&fill_mock); break;
    case work::grain_placement_test: *original = reinterpret_cast<void*>(&grain_test_mock); break;
    case work::settle_grains: *original = reinterpret_cast<void*>(&settle_mock); break;
    default: throw std::runtime_error("Unexpected runtime hook target.");
    }
    return 1;
}

int capture_mock(MLImGui* gui) {
    if (!ImGui::GetCurrentContext()) return 0;
    if (capture_after_stock && last_stock_pause_frame != ImGui::GetFrameCount()) return 0;
    *gui = {};
    gui->context = ImGui::GetCurrentContext();
    ImGui::GetAllocatorFunctions(&gui->alloc, &gui->free, &gui->user);
    gui->scale = 1.0f;
    return 1;
}

void test_borrowed_paper_wrap() {
    wchar_t executable[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    check(length && length < MAX_PATH, "Could not locate the isolated paper wrap fixture.");
    const auto filename = fs::path(executable).parent_path() / L"paper-wrap-fixture.dll";
    const auto module = LoadLibraryW(filename.c_str());
    check(module != nullptr, "Could not load the isolated paper wrap fixture DLL.");
    using Probe = const char* (*)(const MLImGui*, int);
    const auto probe = reinterpret_cast<Probe>(GetProcAddress(module, "PaperWrapFixture"));
    check(probe != nullptr, "The paper wrap fixture did not export its probe.");

    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.DisplaySize = {1040, 720};
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetStyle().FontSizeBase = 16.0f;
    ImGui::GetStyle().FontScaleMain = 1.35f;
    for (int phase = 0; phase < 3; ++phase) {
        ImGui::NewFrame();
        const StyleSnapshot style;
        MLImGui frame{};
        check(capture_mock(&frame) == 1, "Could not capture the host ImGui frame.");
        frame.font_regular = ImGui::GetFont();
        frame.font_bold = frame.font_regular;
        frame.scale = 1.35f;
        const char* failure = probe(&frame, phase);
        check(!failure, failure);
        style.verify();
        ImGui::Render();
    }
    ImGui::DestroyContext();
    FreeLibrary(module);
    puts("PASS: borrowed ImGui atlas wrapping reproduces the old split and renders whole words in the scaled paper card and dialog");
}

float sample_height(uintptr_t, float x, float z, float) {
    ++height_samples;
    return x * 0.1f + z * 0.2f;
}

std::string profile_filename;
int counted_profile_writes = 0;

bool count_profile_write(const economy::String* path, const char* contents, size_t size) {
    ++counted_profile_writes;
    return reinterpret_cast<economy::WriteProfile>(api->game + 0x8AD9A0)(path, contents, size);
}

void insert_class(uintptr_t set, const std::string& key) {
    const economy::String row{key.c_str(), key.size(), {}};
    economy::native.insert(set, &row);
}

void clear_classes(TestSite& site) {
    const auto set = site.class_tree();
    while (const auto node = *reinterpret_cast<const uintptr_t*>(set + 0x10))
        economy::erase_new_node(set, node);
}

void reload_profile(TestSite& site) {
    clear_classes(site);
    std::ifstream file(fs::u8path(profile_filename), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)), {});
    check(!text.empty(), "The native profile reader fixture is missing its serialized input.");
    const economy::String contents{text.c_str(), text.size(), {}};
    using LoadClasses = void (*)(uintptr_t, const economy::String*);
    using LoadBalance = double (*)(const economy::String*);
    reinterpret_cast<LoadClasses>(api->game + 0xDE950)(site.class_tree(), &contents);
    site.put(balance_offset, reinterpret_cast<LoadBalance>(api->game + 0xDE630)(&contents));
}

void gameplay(const std::function<void()>& action) {
    run_fixture = action;
    check(run_site(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 91) == 7,
          "The gameplay wrapper changed the native result.");
    run_fixture = {};
}

void load_records(uintptr_t address, const std::vector<std::string>& records) {
    std::vector<NativeString> values;
    for (const auto& text : records) values.push_back({text.c_str(), text.size(), {}});
    std::array<uintptr_t, 150> state{};
    const auto data = reinterpret_cast<uintptr_t>(state.data());
    const auto first = reinterpret_cast<uintptr_t>(values.data());
    const NativeRange range{first, values.size(), values.size()};
    std::memcpy(reinterpret_cast<void*>(data + loaded_strings_offset), &range, sizeof range);
    apply_save(address, data, 0, 1.0f, 0);
    NativeRange restored{};
    check(read_native(data + loaded_strings_offset, restored) && restored.first == range.first &&
          restored.count == range.count && restored.capacity == range.capacity, "The apply hook left a borrowed native range behind.");
    load_site(address);
}

void complete_checkpoint(uintptr_t site, const std::vector<std::string>& records, bool async, bool success = true) {
    std::vector<NativeString> rows;
    for (const auto& record : records) rows.push_back({record.c_str(), record.size(), {}});
    std::array<uintptr_t, 180> state{};
    const auto data = reinterpret_cast<uintptr_t>(state.data());
    const auto first = reinterpret_cast<uintptr_t>(rows.data());
    const NativeRange range{first, rows.size(), rows.size()};
    std::memcpy(reinterpret_cast<void*>(data + collected_strings_offset), &range, sizeof range);
    checkpoint_write_success = success;
    if (async) {
        std::thread worker([&] { write_checkpoint<1>(data, 0); });
        worker.join();
    } else {
        write_checkpoint<0>(data, 0);
    }
    tick_site(site);
}

void copy_parcel(const LO_Parcel* parcel, void* output) { *static_cast<LO_Parcel*>(output) = *parcel; }

void set_map_work_rules(const TestSite& map, WorkPolicy policy, FineRates rates = {}) {
    auto authored = SiteFile::open(map.filename, local_root());
    authored.parcels.work_policy = policy;
    authored.parcels.fine_rates = rates;
    authored.save();
}

void test_terrain_layout() {
    std::array<uintptr_t, 300> terrain{};
    const auto base = reinterpret_cast<uintptr_t>(terrain.data());
    const auto put = [&](size_t offset, auto value) {
        std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof value);
    };
    std::array<uint32_t, 2> versions{};
    std::array<work::Column, 2048> ground{};
    std::array<work::Column, 1024> sheet{};
    uint32_t index = 0;
    work::Range<uint32_t> blocks[2]{{}, {&index, 1, 1}};
    put(0x9C, 64u);
    put(0xA4, 2u);
    put(0xF0, ground.data());
    put(0x238, blocks);
    put(0x270, sheet.data());
    for (auto offset : {0x748, 0x858, 0x870}) put(offset, versions.data());
    check(work::fill_column(base, {99, -1, 0}) == &ground[99], "Native ground lookup changed.");
    check(work::fill_column(base, {99, 0, 35}) == &sheet[35] &&
          !work::fill_column(base, {99, 1, 35}), "Sheet lookup did not respect the native count.");
    sheet[35].base = 7;
    sheet[35].layers[0] = 2;
    work::Column scratch{};
    work::Range<work::Column> layers{&scratch, 0, 1};
    reinterpret_cast<work::CutLayers>(api->game + work::cut_layers)(base, 99, &layers);
    check(layers.count == 1 && layers.begin == &scratch && work::surface(&scratch) == 9,
          "The native digging check returned an unexpected layer layout.");
}

void test_work_violations(TestSite& map) {
    const FineRates rates;
    check(rates.assess(2) == 0 && rates.assess(3) == 0 && rates.assess(4) == 500 &&
          rates.assess(8) == 5000, "The fine does not follow the tolerance or exponential curve.");
    const auto site = map.address();
    const auto terrain = site + work::terrain_offset;
    const uint32_t denied_cell = 128 * 32 + 36;
    const uint32_t owned_cell = 128 * 10 + 10;
    const uint32_t common_cell = 0;
    const work::Column cut{0, {}, {6}};
    const work::Column fill{0, {}, {8}};
    const work::FillCell deposit{denied_cell, -1, 0};
    map.put(work::terrain_offset + 0x9C, uint32_t{128});
    map.put(work::terrain_offset + 0xA0, uint32_t{128});
    std::vector<uint8_t> fill_flags(128 * 128, 1);
    map.put(work::grain_placement_flags_offset, fill_flags.data());
    fill_flags_fixture = fill_flags.data();
    settle_cell_fixture = denied_cell;
    work::read_column = column_mock;
    set_map_work_rules(map, WorkPolicy::block);
    gameplay([&] {
        load_site(site);
        work::Column storage{};
        work::Range<work::Column> layers{&storage, 0, 1};
        work::check_cut_layers<0>(terrain, denied_cell, &layers);
        check(layers.count == 1, "Denied digging did not take the native preflight rejection path.");
        work::apply_cut<0>(terrain, denied_cell, &cut);
        work::apply_fill<0>(terrain, &deposit, &fill);
        work::update_settlement(site);
        check(tool_edits == 0 && fill_flags[denied_cell] == 1,
              "Block mode reached a terrain edit or retained the temporary native restriction.");
        work::apply_cut<0>(terrain, owned_cell, &cut);
        work::apply_cut<0>(terrain, common_cell, &cut);
        const auto& access = *reinterpret_cast<const LO_ApiV5*>(LO_GetApi(LO_API_VERSION_5));
        check(access.set_access(site, "mission", 2, LO_ACCESS_GRANTED) == LO_OK, "Could not grant job access.");
        map.put(tick_offset, uint32_t{10001});
        work::apply_fill<0>(terrain, &deposit, &fill);
        check(tool_edits == 3, "Owned, unmarked, or job-authorized ground did not reach a terrain edit.");
    });
    set_map_work_rules(map, WorkPolicy::fine);
    gameplay([&] {
        load_site(site);
        tool_column = {0, {}, {10}};
        work::apply_cut<0>(terrain, denied_cell, &cut);
        check(session->work_rules.window.assess(rates) == 500 &&
              !session->work_rules.window.due(10000 + fine_window_ticks) &&
              session->work_rules.window.due(10001 + fine_window_ticks),
              "Fine mode did not start the countdown with the first observed cut.");
        check(collect_fixture(site), "Could not save a pending work violation.");
        const auto saved = save_output;
        load_records(site, saved);
        check(session->work_rules.window.assess(rates) == 500, "A reload lost the measured unauthorized cut.");
        work::apply_fill<0>(terrain, &deposit, &fill);
        check(session->work_rules.window.assess(rates) == 0, "Refilling the cut did not cancel the fine.");
        map.put(tick_offset, 10001 + fine_window_ticks);
        tick_site(site);
        check(session->work_rules.window.id.empty(), "A finished tolerance window remained active.");
    });
    set_map_work_rules(map, WorkPolicy::allow);
    gameplay([&] {
        load_site(site);
        work::apply_cut<0>(terrain, denied_cell, &cut);
        check(tool_edits == 6 && session->work_rules.window.id.empty(),
              "Allow mode changed work or recorded a violation.");
    });
    set_map_work_rules(map, WorkPolicy::fine, {2.5, 750, 2});
    gameplay([&] {
        load_site(site);
        session->work_rules.window.record(10000, denied_cell, 2, -5.5, true);
        check(session->work_rules.policy == WorkPolicy::fine &&
              session->work_rules.window.assess(session->work_rules.rates) == 7500,
              "The live five-minute assessment did not use the author's map rates.");
    });
    set_map_work_rules(map, WorkPolicy::allow);
    map.put(tick_offset, uint32_t{10000});
    map.put(work::grain_placement_flags_offset, uintptr_t{0});
    fill_flags_fixture = nullptr;
}

LO_Parcel lookup(uintptr_t site, int id) {
    LO_Parcel result{};
    check(runtime_api().find_by_id(site, id, copy_parcel, &result) == LO_OK, "A parcel could not be looked up.");
    return result;
}

void test_temporary_ownership(const TestSite& map, const TestSite& other) {
    const auto* table = LO_GetApi(LO_API_VERSION_4);
    check(table && table->version == LO_API_VERSION_4 && table->size == sizeof(LO_ApiV4),
          "The temporary ownership API could not be negotiated.");
    const auto& land = *reinterpret_cast<const LO_ApiV4*>(table);
    std::vector<int32_t> authored;
    const auto visit = [](const LO_Parcel* parcel, void* user) {
        static_cast<std::vector<int32_t>*>(user)->push_back(parcel->id);
    };
    const auto root = local_root();
    check(land.enumerate_map_parcels(map.filename.c_str(), root.c_str(), visit, &authored) == LO_OK &&
          authored == std::vector<int32_t>({1, 2, 3, 4}), "The editor API missed authored parcels.");

    const auto site = map.address();
    const auto& permanent = land.base.base.base;
    uint8_t owned = 0;
    const int32_t grants[]{2, 3, 999};
    check(land.replace_temporary_ownership(site, grants, 3) == LO_UNAVAILABLE,
          "Temporary ownership could be changed outside gameplay.");
    gameplay([&] {
        load_site(site);
        check(collect_fixture(site), "Could not collect the initial land state.");
        const auto baseline = save_output;
        check(land.replace_temporary_ownership(site, grants, 3) == LO_OK &&
              land.get_temporary_ownership(site, 2, &owned) == LO_OK && owned &&
              land.get_temporary_ownership(site, 999, &owned) == LO_NOT_FOUND,
              "The active site did not filter and apply the temporary parcels.");
        check(!lookup(site, 2).player_owned && permanent.sell(site, 2) == LO_NOT_OWNED &&
              land.get_temporary_ownership(other.address(), 2, &owned) == LO_UNAVAILABLE,
              "Temporary ownership changed permanent ownership, resale, or another site.");
        check(collect_fixture(site) && save_output == baseline, "Temporary ownership leaked into the terrain save.");
        load_records(site, baseline);
        check(land.get_temporary_ownership(site, 2, &owned) == LO_OK && !owned,
              "A new terrain load retained temporary ownership.");
        check(land.replace_temporary_ownership(site, grants, 3) == LO_OK &&
              permanent.buy(site, 2) == LO_OK &&
              land.replace_temporary_ownership(site, nullptr, 0) == LO_OK &&
              land.get_temporary_ownership(site, 2, &owned) == LO_OK && !owned &&
              lookup(site, 2).player_owned, "Ending temporary ownership erased a permanent purchase.");
    });
}

void test_work_access(const TestSite& map, const TestSite& other) {
    const auto* table = LO_GetApi(LO_API_VERSION_5);
    check(table && table->version == LO_API_VERSION_5 && table->size == sizeof(LO_ApiV5),
          "The parcel access API could not be negotiated.");
    const auto& land = *reinterpret_cast<const LO_ApiV5*>(table);
    const auto site = map.address();
    const LO_WorkArea areas[]{{LO_WORK_RECTANGLE, {30, 40}, 22, 4, 0},
                              {LO_WORK_CIRCLE, {58, 49}, 3, 0, 0}};
    const auto access = [&](int32_t id) {
        LO_AccessStatus status{};
        check(land.get_access(site, id, &status) == LO_OK, "Parcel access query failed.");
        return status;
    };
    gameplay([&] {
        load_site(site);
        check(collect_fixture(site), "Could not collect the initial parcel state.");
        const auto baseline = save_output;
        check(access(1) == LO_ACCESS_GRANTED && access(2) == LO_ACCESS_DENIED,
              "Access did not follow permanent ownership by default.");
        check(land.replace_work_access(site, "missions", areas, 2) == LO_OK &&
              access(2) == LO_ACCESS_GRANTED && access(3) == LO_ACCESS_GRANTED && access(4) == LO_ACCESS_DENIED,
              "Work areas did not grant access only to intersecting parcels.");
        check(!lookup(site, 2).player_owned && collect_fixture(site) && baseline == save_output,
              "Work access changed permanent ownership or wrote to the terrain save.");
        check(land.set_access(site, "other_mod", 2, LO_ACCESS_GRANTED) == LO_OK &&
              land.replace_work_access(site, "missions", nullptr, 0) == LO_OK &&
              access(2) == LO_ACCESS_GRANTED && access(3) == LO_ACCESS_DENIED,
              "Clearing a job grant revoked another source's grant or left stale access.");
        check(land.set_access(site, "other_mod", 2, LO_ACCESS_DENIED) == LO_OK && access(2) == LO_ACCESS_DENIED,
              "Revoking the last source did not deny access.");
        check(land.replace_work_access(site, "missions", areas, 2) == LO_OK &&
              land.replace_work_access(other.address(), "missions", nullptr, 0) == LO_UNAVAILABLE,
              "Work access crossed sites.");
        load_records(site, baseline);
        check(access(2) == LO_ACCESS_DENIED && access(3) == LO_ACCESS_DENIED,
              "A reload restored a derived grant before its source was reapplied.");
    });
    const auto rotated = work_rectangle({35, 20}, 30, 2, 0.7853981633974483);
    check(!overlaps_area(square(35, 30), rotated), "A rotated job granted access from its bounding box alone.");
    check(intersects_circle(square(35, 30), {36, 31}, 0) &&
          !intersects_circle(square(35, 30), {34, 32}, 1), "Footprint point or circle contact is incorrect.");
}

void test_job_inspections(TestSite& map) {
    const LO_JobRepair example{2, {}, {}, 5.0, 0.0};
    check(legacy_job_penalty(&example, 1, 1.0, nullptr) == 1000,
          "The legacy submission formula changed.");
    JobSiteChanges grading;
    // A broad shallow cut cannot cancel fill elsewhere on the parcel.
    grading.record(1, {2, 0, {36, 32}, 3, 0.15});
    grading.record(2, {2, 0, {39, 32}, 3, -0.2});
    const auto separate = grading.inspect({2});
    check(separate.size() == 1 && separate[0].remove_m3 == 0 && separate[0].refill_m3 > 1.0,
          "Inspection did not apply separate volume allowances to cut and fill.");
    grading.cells.clear();
    grading.record(1, {2, 0, {36, 32}, 1, -0.35});
    check(!grading.inspect({2}).empty(), "A concentrated gouge passed on volume alone.");
    grading.record(1, {2, 0, {36, 32}, 1, 0.2});
    check(grading.inspect({2}).empty(), "Repairing the gouge within the remaining volume allowance did not pass.");

    const auto* table = LO_GetApi(LO_API_VERSION_6);
    check(table && table->version == LO_API_VERSION_6 && table->size == sizeof(LO_ApiV6),
          "Job inspection API unavailable.");
    const auto& jobs = *reinterpret_cast<const LO_ApiV6*>(table);
    const auto site = map.address();
    const auto* mode_api = reinterpret_cast<const LO_ApiV9*>(LO_GetApi(LO_API_VERSION_9));
    check(mode_api, "Job site mode API unavailable.");
    LO_JobSiteMode mode{};
    check(mode_api->job_site_mode(site, &mode) == LO_OK && mode == LO_JOB_SITE_READ_ONLY,
          "A site outside the tracked run was treated as writable.");
    {
        RuntimeSite empty;
        empty.site = site;
        empty.job_monitoring = true;
        const RuntimeScope scope(&empty);
        check(mode_api->job_site_mode(site, &mode) == LO_OK && mode == LO_JOB_SITE_NO_PARCELS,
              "A local site without parcels was treated as a blocked inspection.");
        empty.parcels.entries.push_back(Parcel{});
        check(mode_api->job_site_mode(site, &mode) == LO_UNAVAILABLE,
              "A tracked site without ownership data silently became exempt from inspections.");
    }
    const auto terrain = site + work::terrain_offset;
    const work::FillCell spill{128 * 32 + 36, -1, 0};
    const work::FillCell adjacent_job{128 * 32 + 39, -1, 0};
    const LO_JobArea areas[]{{10, {LO_WORK_RECTANGLE, {38.5, 32.5}, 2, 4, 0}, 1},
                            {11, {LO_WORK_RECTANGLE, {39.5, 32.5}, 2, 4, 0}, 1}};
    std::vector<LO_JobRepair> repairs;
    const auto inspect = [&](int id) {
        repairs.clear();
        return jobs.inspect_job(site, id, [](const LO_JobRepair* patch, void* user) {
            static_cast<std::vector<LO_JobRepair>*>(user)->push_back(*patch);
        }, &repairs);
    };
    set_map_work_rules(map, WorkPolicy::fine);
    gameplay([&] {
        load_site(site);
        uint8_t required = 0;
        check(mode_api->job_site_mode(site, &mode) == LO_OK && mode == LO_JOB_SITE_TRACKED,
              "Normal gameplay did not expose writable inspection state.");
        check(jobs.replace_job_work(site, areas, 2) == LO_OK &&
              jobs.needs_job_inspection(site, 10, &required) == LO_OK && required,
              "Job access did not establish inspection rules on unowned land.");
        tool_column = {0, {}, {10}};
        const work::Column work_done{0, {}, {15}};
        work::apply_fill<0>(terrain, &adjacent_job, &work_done);
        check(session->active.job_changes.cells.empty(), "Terrain in an overlapping job was flagged.");
        tool_column = {0, {}, {10}};
        const work::Column dust{0, {}, {10.04f}};
        work::apply_fill<0>(terrain, &spill, &dust);
        check(inspect(10) == LO_OK, "Small settled spill failed inspection.");
        work::apply_fill<0>(terrain, &spill, &work_done);
        check(session->active.job_reports.empty() && session->work_rules.window.id.empty(),
              "Job-site damage triggered an automatic inspection or a five-minute fine.");
        map.put(tick_offset, uint32_t{10000 + fine_window_ticks});
        tick_site(site);
        check(session->work_rules.window.id.empty(), "Job-site damage was moved into the fine window.");
        check(inspect(10) == LO_CONFLICT && repairs.size() == 1 && repairs[0].parcel == 2 &&
              repairs[0].remove_m3 > 4.0 && repairs[0].refill_m3 == 0.0,
              "Submission did not report the remaining fill and parcel.");
        check(collect_fixture(site), "Could not save an outstanding job repair.");
        const auto saved = save_output;
        load_records(site, saved);
        check(jobs.replace_job_work(site, areas, 2) == LO_OK && inspect(11) == LO_CONFLICT,
              "A saved repair was dropped or counted independently by jobs on the same parcel.");
        tool_column = {0, {}, {15}};
        const work::Column repaired{0, {}, {10.03f}};
        work::apply_cut<0>(terrain, spill.index, &repaired);
        check(inspect(10) == LO_OK && inspect(11) == LO_OK && session->work_rules.window.id.empty(),
              "Restoration within tolerance did not clear the issue for both jobs.");
    });
    set_map_work_rules(map, WorkPolicy::allow);
    map.put(tick_offset, uint32_t{10000});
}

struct Changes { int count = 0; LO_OwnershipChange latest{}; };

void changed(const LO_OwnershipChange* change, void* cookie) {
    auto& result = *static_cast<Changes*>(cookie);
    ++result.count;
    result.latest = *change;
    check(lookup(change->site, change->id).player_owned == static_cast<uint8_t>(change->player_owned),
          "A listener saw ownership from before the change.");
    check(runtime_api().set_owned(change->site, change->id, !change->player_owned) == LO_UNAVAILABLE,
          "A listener was able to re-enter the transaction.");
}

void test_native_save(TestSite& map, const TestSite& other) {
    const auto address = map.address();
    const auto& land = runtime_api();
    const auto snapshot = [&](bool async) {
        check(collect_fixture(address, async), "Native collect failed.");
        check(save_output.size() == 4 && save_output.back().find("land_ownership:1:") == 0,
              "The native save lacked its parcel state.");
        return save_output;
    };
    Changes changes;
    const uint64_t sub = land.subscribe(changed, &changes);
    check(sub != 0, "Could not subscribe to ownership changes.");
    std::vector<std::string> older;
    std::vector<std::string> newer;
    bool occasional = false;
    gameplay([&] {
        // The stock gameplay hook runs with no ImGui context and no pause menu.
        load_site(address);
        check(!session->pause.map.visible() && lookup(address, 1).player_owned && !lookup(address, 2).player_owned,
              "Authored initial ownership or ordinary gameplay API context is wrong.");
        LO_Parcel at{};
        check(land.find_at(address, {40, 37}, copy_parcel, &at) == LO_OK && at.id == 2 && at.corner_count == 4,
              "The API location query missed the authored outline.");
        unsigned total = 0;
        check(land.enumerate(address, [](const LO_Parcel*, void* n) { ++*static_cast<unsigned*>(n); }, &total) == LO_OK
              && total == 4, "Parcel enumeration is incomplete.");
        check(land.find_by_id(other.address(), 1, copy_parcel, &at) == LO_UNAVAILABLE,
              "The API accepted another site's handle.");
        LO_Result worker = LO_OK;
        std::thread thread([&] { worker = land.buy(address, 2); });
        thread.join();
        check(worker == LO_UNAVAILABLE, "A worker thread was able to mutate the running game.");
        older = snapshot(false);
        occasional = lookup(address, 4).listed;
        LO_Quote quote{};
        check(land.quote(address, 2, LO_BUY, &quote) == LO_OK &&
              quote.current_balance == 1000.0 && quote.resulting_balance == 1000.0,
              "Zero-value purchases did not quote the unchanged native balance.");
        check(land.buy(address, 3) == LO_CASH_UNAVAILABLE && land.quote(address, 3, LO_BUY, &quote) == LO_CASH_UNAVAILABLE &&
              !lookup(address, 3).player_owned, "An unverified cash transaction altered ownership.");
        check(land.buy(address, 2) == LO_OK && land.buy(address, 2) == LO_ALREADY_OWNED,
              "Zero-value buy or the duplicate guard failed.");
        check(land.quote(address, 1, LO_SELL, &quote) == LO_RESALE_DISABLED &&
              land.sell(address, 1) == LO_RESALE_DISABLED && lookup(address, 1).player_owned && changes.count == 1,
              "A legacy zero-value starter could be sold or emitted an event.");
        check(land.set_owned(address, 1, 0) == LO_OK && land.buy(address, 1) == LO_NOT_LISTED,
              "An admin could not revoke a protected starter while preserving its purchase policy.");
        check(land.set_owned(address, 3, 1) == LO_OK && land.set_owned(address, 3, 1) == LO_ALREADY_SET,
              "The direct grant or its duplicate guard failed.");
        check(land.set_owned(address, 3, 0) == LO_OK && changes.count == 4 && changes.latest.action == LO_REVOKE,
              "The change subscription or direct revocation failed.");
        double balance = 0;
        check(read_native(address + balance_offset, balance) && balance == 1000.0,
              "A cash-disabled native transaction changed the balance.");
        newer = snapshot(true);
    });
    check(land.buy(address, 2) == LO_UNAVAILABLE, "The exited run left its native handle active.");

    gameplay([&] {
        load_records(address, newer);
        check(stock_applied == std::vector<std::string>({"stock_vehicle", "dynamic_missions:1:fixture:0:accepted"}),
              "The ownership record leaked into the game's global purchase merge.");
        check(!lookup(address, 1).player_owned && lookup(address, 2).player_owned &&
              static_cast<bool>(lookup(address, 4).listed) == occasional,
              "The newer native save did not restore ownership and availability.");
    });
    gameplay([&] {
        load_records(address, older);
        check(lookup(address, 1).player_owned && !lookup(address, 2).player_owned,
              "Loading an older native save did not roll ownership back.");
    });
    gameplay([&] {
        load_records(other.address(), newer);
        LO_Parcel unused{};
        check(land.find_by_id(other.address(), 1, copy_parcel, &unused) == LO_UNAVAILABLE,
              "An ownership record for a different site was applied.");
    });
    check(changes.count == 4, "Reloading emitted duplicate ownership changes.");
    land.unsubscribe(sub);
}

bool fixture_owner = false;
double fixture_balance = 0.0;
unsigned cash_commits = 0;
std::optional<MarketState> read_fixture(uintptr_t, const Parcel&, uint64_t) {
    return MarketState{fixture_owner, fixture_balance, 0};
}
LO_Result commit_fixture(uintptr_t, const Parcel&, uint64_t, MarketState before, LO_Action action, double cash) {
    if (before.owned != fixture_owner || before.balance != fixture_balance) return LO_CONFLICT;
    fixture_owner = resulting_owner(action);
    fixture_balance = cash;
    ++cash_commits;
    return LO_OK;
}

void test_rules_and_projection() {
    const RuntimeStorage wallet{read_fixture, commit_fixture, true};
    RuntimeSite site;
    site.site = 1;
    site.storage = &wallet;
    site.parcels.entries = {{1, false, square(10, 10), 800, SaleAvailability::always}};
    const RuntimeScope scope(&site);
    const auto& land = runtime_api();
    fixture_balance = 799.0;
    check(land.buy(1, 1) == LO_INSUFFICIENT_FUNDS && cash_commits == 0, "An unaffordable buy mutated the fixture.");
    fixture_balance = 1000.50;
    LO_Quote quote{};
    check(land.quote(1, 1, LO_BUY, &quote) == LO_OK && quote.resulting_balance == 200.50,
          "The balance preview lost the actual cents.");
    fixture_balance += 50.0;
    check(site.transact(1, LO_BUY, &quote) == LO_CONFLICT && cash_commits == 0,
          "A stale confirmation changed the wallet.");
    check(land.buy(1, 1) == LO_OK && land.buy(1, 1) == LO_ALREADY_OWNED &&
          fixture_balance == 250.50 && cash_commits == 1, "The wallet was debited more than once.");
    check(land.sell(1, 1) == LO_OK && land.sell(1, 1) == LO_NOT_OWNED &&
          fixture_balance == 1050.50 && cash_commits == 2, "The wallet was credited more than once.");
    site.parcels.entries[0].value.reset();
    check(land.buy(1, 1) == LO_NO_VALUE && cash_commits == 2, "An unset parcel value was treated as free.");

    Parcel occasional{3, false, square(0, 0), 0, SaleAvailability::occasionally};
    bool saw_offer = false;
    bool saw_unlisted = false;
    for (uint32_t tick = 0; tick < 36'000 * 50; tick += 36'000) {
        const auto open = listed(occasional, {false, 0, tick}, 50);
        check(open == static_cast<bool>(listed(occasional, {false, 0, tick + 35'999}, 50)),
              "An occasional listing changed inside one saved tick period.");
        saw_offer |= open;
        saw_unlisted |= !open;
    }
    check(saw_offer && saw_unlisted, "The occasional policy did not alternate availability.");

    MapView map;
    const Bounds bounds{{0, 0}, {128, 96}};
    const framework::gui::Rect canvas{{25, 40}, {850, 700}};
    map.fit(bounds);
    const Point point{41.5, 27.0};
    const auto screen = map.project(point, bounds, canvas);
    map.zoom_at(3, screen, bounds, canvas);
    const auto anchor = map.unproject(screen, bounds, canvas);
    check(std::hypot(point.x - anchor.x, point.z - anchor.z) < 0.001, "Zoom moved the selected ground point.");
    map.pan({28.0f, -11.0f}, bounds, canvas);
    const auto moved = map.project(point, bounds, canvas);
    check(std::hypot(moved.x - screen.x - 28.0f, moved.y - screen.y + 11.0f) < 0.001,
          "Map pan and hit testing use different coordinates.");
}

void test_resale_transactions() {
    static_assert(LO_PROFILE_SAVE_FAILED == 12 && LO_RESALE_DISABLED == 13, "API v1 results must remain stable.");
    const RuntimeStorage wallet{read_fixture, commit_fixture, true};
    RuntimeSite site;
    site.site = 1;
    site.storage = &wallet;
    site.parcels.entries = {{1, true, square(10, 10), 800, SaleAvailability::never}};
    auto& parcel = site.parcels.entries.front();
    const RuntimeScope scope(&site);
    const auto& land = runtime_api();
    fixture_balance = 1000.0;
    fixture_owner = true;
    cash_commits = 0;

    LO_Quote quote{123, 456, 789};
    check(land.quote(1, 1, LO_SELL, &quote) == LO_RESALE_DISABLED && quote.resulting_balance == 789 &&
          land.sell(1, 1) == LO_RESALE_DISABLED && fixture_owner && fixture_balance == 1000 && cash_commits == 0,
          "A valued starter with no override reached the wallet or returned an eligible quote.");
    parcel.allow_resale = true;
    check(land.quote(1, 1, LO_SELL, &quote) == LO_OK && quote.resulting_balance == 1800 &&
          land.sell(1, 1) == LO_OK && !fixture_owner && fixture_balance == 1800 && cash_commits == 1,
          "A starter with resale explicitly enabled could not be sold manually.");

    parcel.starts_player_owned = false;
    parcel.allow_resale = false;
    parcel.sale_availability = SaleAvailability::always;
    check(land.sell(1, 1) == LO_NOT_OWNED && land.quote(1, 1, LO_BUY, &quote) == LO_OK &&
          quote.resulting_balance == 1000 && land.buy(1, 1) == LO_OK && fixture_balance == 1000,
          "A resale restriction interfered with ordinary ownership checks or purchasing.");
    check(land.sell(1, 1) == LO_RESALE_DISABLED && fixture_owner && cash_commits == 2 &&
          land.set_owned(1, 1, 0) == LO_OK && land.set_owned(1, 1, 1) == LO_OK && fixture_balance == 1000,
          "Protected purchases could be sold, or the resale policy blocked a direct ownership change.");
    parcel.value = 0;
    check(land.quote(1, 1, LO_SELL, &quote) == LO_RESALE_DISABLED && land.sell(1, 1) == LO_RESALE_DISABLED &&
          fixture_owner && fixture_balance == 1000 && cash_commits == 4 &&
          land.set_owned(1, 1, 0) == LO_OK && !fixture_owner && fixture_balance == 1000,
          "A zero-value gift reached the wallet, or a direct revoke could not remove it.");
}

const LO_ApiV2& sale_api() {
    const auto* base = LO_GetApi(LO_API_VERSION_2);
    check(base && base->version == LO_API_VERSION_2 && base->size == sizeof(LO_ApiV2),
          "The v2 accessor did not expose the extended API.");
    const auto& extended = *reinterpret_cast<const LO_ApiV2*>(base);
    check(extended.quote_sale && extended.sell_with_flags, "The v2 sale functions are missing.");
    return extended;
}

void test_force_resale_api() {
    static_assert(sizeof(LO_Api) == 80 && offsetof(LO_Api, unsubscribe) == 72 &&
                  offsetof(LO_ApiV2, base) == 0 && offsetof(LO_ApiV2, quote_sale) == sizeof(LO_Api));
    static_assert(LO_API_VERSION == 1u && LO_RESALE_DISABLED == 13 && LO_INVALID_FLAGS == 14);
    const auto* legacy = LO_GetApi(1);
    const auto& extended = sale_api();
    check(legacy && legacy->version == 1 && legacy->size == sizeof(LO_Api) &&
              !LO_GetApi(0) && !LO_GetApi(12) && legacy->quote == extended.base.quote &&
          legacy->sell == extended.base.sell && legacy->buy == extended.base.buy,
          "Version negotiation changed the v1 table or its default trade functions.");

    LO_Quote quote{};
    constexpr auto force = LO_SALE_FORCE_RESALE;
    check(extended.quote_sale(1, 1, force, &quote) == LO_UNAVAILABLE &&
          extended.sell_with_flags(1, 1, force) == LO_UNAVAILABLE,
          "Forced resale was available outside a gameplay session.");
    const RuntimeStorage wallet{read_fixture, commit_fixture, true};
    const RuntimeStorage no_cash{read_fixture, commit_fixture, false};
    RuntimeSite site;
    site.site = 1;
    site.storage = &wallet;
    site.parcels.entries = {{1, false, square(10, 10), 425, SaleAvailability::never, false}};
    auto& parcel = site.parcels.entries.front();
    const RuntimeScope scope(&site);
    fixture_owner = false;
    fixture_balance = 1000.0;
    cash_commits = 0;
    check(extended.sell_with_flags(1, 1, force) == LO_NOT_OWNED &&
          extended.quote_sale(1, 1, force, &quote) == LO_NOT_OWNED &&
          extended.base.buy(1, 1) == LO_NOT_LISTED && cash_commits == 0 &&
          extended.base.set_owned(1, 1, 1) == LO_OK, "The force path ignored ownership or changed purchase eligibility.");
    check(legacy->sell(1, 1) == LO_RESALE_DISABLED && extended.base.sell(1, 1) == LO_RESALE_DISABLED &&
          extended.quote_sale(1, 1, 0, &quote) == LO_RESALE_DISABLED &&
          extended.sell_with_flags(1, 1, 0) == LO_RESALE_DISABLED, "A default sale bypassed resale protection.");
    constexpr auto unknown = force | 0x80000000u;
    check(extended.quote_sale(1, 1, unknown, &quote) == LO_INVALID_FLAGS &&
          extended.sell_with_flags(1, 1, unknown) == LO_INVALID_FLAGS && fixture_owner && cash_commits == 1,
          "Unknown flags were ignored or mutated ownership.");

    site.storage = &no_cash;
    check(extended.quote_sale(1, 1, force, &quote) == LO_CASH_UNAVAILABLE &&
          extended.sell_with_flags(1, 1, force) == LO_CASH_UNAVAILABLE && cash_commits == 1,
          "Force allowed a cash sale without the profile writer.");
    parcel.value.reset();
    check(extended.quote_sale(1, 1, force, &quote) == LO_NO_VALUE &&
          extended.sell_with_flags(1, 1, force) == LO_NO_VALUE && cash_commits == 1,
          "Force sold a parcel without an authored value.");
    parcel.value = 0;
    check(extended.quote_sale(1, 1, force, &quote) == LO_OK && quote.value == 0 &&
          quote.current_balance == 1000 && quote.resulting_balance == 1000 &&
          extended.sell_with_flags(1, 1, force) == LO_OK && !fixture_owner &&
          fixture_balance == 1000 && cash_commits == 2 && parcel.allow_resale == false,
          "An explicit zero-price forced sale failed or changed the authored policy.");

    site.storage = &wallet;
    parcel.allow_resale.reset();
    parcel.value = 425;
    check(extended.base.set_owned(1, 1, 1) == LO_OK &&
          extended.quote_sale(1, 1, 0, &quote) == LO_OK && quote.resulting_balance == 1425 &&
          extended.sell_with_flags(1, 1, 0) == LO_OK && fixture_balance == 1425 && cash_commits == 4,
          "The v2 default sale changed the normal sale price or path.");
}

void test_forced_profile_sale(TestSite& site, const fs::path& profile, const std::vector<std::string>& earlier) {
    auto authored = SiteFile::open(site.filename, local_root());
    authored.parcels.entries[0].value = 125;
    authored.save();
    const auto address = site.address();
    const auto& extended = sale_api();
    constexpr auto force = LO_SALE_FORCE_RESALE;
    Changes events;
    const auto subscription = extended.base.subscribe(changed, &events);
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        const auto before = economy::read_profile(profile.parent_path()).contents;
        LO_Quote quote{};
        check(lookup(address, 1).player_owned && extended.base.sell(address, 1) == LO_RESALE_DISABLED &&
              extended.quote_sale(address, 1, force, &quote) == LO_OK &&
              quote.value == 125 && quote.current_balance == 0 && quote.resulting_balance == 125,
              "The owned starter did not expose a protected native profile sale quote.");
        const auto lock = CreateFileW(profile.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "Could not block the forced profile write.");
        const auto failed = extended.sell_with_flags(address, 1, force);
        CloseHandle(lock);
        check(failed == LO_PROFILE_SAVE_FAILED && events.count == 0 && lookup(address, 1).player_owned &&
              extended.quote_sale(address, 1, force, &quote) == LO_OK && quote.current_balance == 0 &&
              economy::read_profile(profile.parent_path()).contents == before,
              "The failed forced sale changed cash, ownership, or events.");
        check(extended.sell_with_flags(address, 1, force) == LO_OK &&
              extended.sell_with_flags(address, 1, force) == LO_NOT_OWNED &&
              events.count == 1 && events.latest.id == 1 && events.latest.action == LO_SELL &&
              !events.latest.player_owned,
              "The forced sale could not retry once or send a normal ownership event.");
    });
    reload_profile(site);
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        double balance = 0;
        check(!lookup(address, 1).player_owned && read_native(address + balance_offset, balance) &&
              balance == 125 && events.count == 1,
              "Reloading earlier terrain changed the forced sale's ownership or balance, or emitted another event.");
    });
    extended.base.unsubscribe(subscription);
}

void test_profile_resale(TestSite& site, TestSite& other, const fs::path& profile,
                         std::vector<std::string> earlier) {
    static_assert(offsetof(LO_ApiV3, base) == 0 && offsetof(LO_ApiV3, get_resale_permission) == sizeof(LO_ApiV2));
    const auto* table = LO_GetApi(LO_API_VERSION_3);
    check(table && table->version == 3 && table->size == sizeof(LO_ApiV3), "The v3 table could not be negotiated.");
    const auto& permissions = *reinterpret_cast<const LO_ApiV3*>(table);
    const auto& v1 = *LO_GetApi(LO_API_VERSION);
    const auto& v2 = sale_api();
    const auto address = site.address();
    const auto player = profile.parent_path();
    const auto authored = SiteFile::open(site.filename, local_root());
    const auto key = market_seed(authored.sidecar.lexically_relative(fs::canonical(local_root())));
    const auto before = economy::read_profile(player);
    const auto get = [&](uintptr_t active, ParcelId id, bool allowed, bool overridden) {
        LO_ResalePermission permission{};
        return permissions.get_resale_permission(active, id, &permission) == LO_OK &&
               permission.allowed == static_cast<uint8_t>(allowed) &&
               permission.has_override == static_cast<uint8_t>(overridden);
    };
    check(permissions.set_resale_permission(address, 2, 1) == LO_UNAVAILABLE,
          "The resale permission writer accepted a call outside gameplay.");
    Changes events;
    const auto subscription = v1.subscribe(changed, &events);
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        LO_ResalePermission missing{};
        check(get(address, 1, false, false) && get(address, 2, true, false) && get(address, 3, true, false) &&
              !lookup(address, 2).player_owned && lookup(address, 3).player_owned &&
              permissions.clear_resale_permission(address, 2) == LO_ALREADY_SET &&
              permissions.get_resale_permission(address, 999, &missing) == LO_NOT_FOUND &&
              permissions.set_resale_permission(address, 999, 1) == LO_NOT_FOUND &&
              permissions.set_resale_permission(address, 2, 2) == LO_INVALID_ARGUMENT,
              "The v3 API missed legacy defaults, allowed an invalid request, or misreported an unowned parcel.");
        check(permissions.set_resale_permission(address, 2, 1) == LO_OK && get(address, 2, true, true) &&
              permissions.set_resale_permission(address, 2, 0) == LO_OK && get(address, 2, false, true) &&
              permissions.set_resale_permission(address, 2, 0) == LO_ALREADY_SET &&
              permissions.set_resale_permission(address, 3, 0) == LO_OK && get(address, 3, false, true),
              "The v3 API missed an explicit same-as-default override, replacement, or idempotent set.");
        LO_Quote quote{};
        check(!lookup(address, 2).player_owned && lookup(address, 2).listed &&
              v1.quote(address, 2, LO_BUY, &quote) == LO_OK &&
              v1.sell(address, 3) == LO_RESALE_DISABLED && v2.quote_sale(address, 3, 0, &quote) == LO_RESALE_DISABLED &&
              v2.sell_with_flags(address, 3, 0) == LO_RESALE_DISABLED &&
              v2.quote_sale(address, 3, LO_SALE_FORCE_RESALE, &quote) == LO_OK && events.count == 0,
              "An override changed listing or ownership events, or the API sale paths disagreed.");
        const auto after = economy::read_profile(player);
        check(after.balance == before.balance &&
              std::all_of(before.classes.begin(), before.classes.end(),
                          [&after](const std::string& name) { return after.classes.count(name) != 0; }),
              "Saving a resale override changed credits or an unrelated profile record.");
        const auto lock = CreateFileW(profile.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "Could not block the resale permission profile write.");
        const auto failed_set = permissions.set_resale_permission(address, 3, 1);
        const auto failed_clear = permissions.clear_resale_permission(address, 2);
        CloseHandle(lock);
        check(failed_set == LO_PROFILE_SAVE_FAILED && failed_clear == LO_PROFILE_SAVE_FAILED &&
              get(address, 2, false, true) && get(address, 3, false, true) &&
              economy::read_profile(player).contents == after.contents && events.count == 0,
              "A failed set or clear changed live resale state, profile contents, or events.");
    });

    earlier.push_back(economy::resale_token(key, 3, economy::ResaleOverride::allowed));
    reload_profile(site);
    reload_profile(other);
    gameplay([&] {
        load_site(other.address());
        complete_profile_load();
        check(get(other.address(), 2, true, false) && get(other.address(), 3, true, false),
              "A resale override leaked into a different site.");
    });
    TestSite foreign(local_root(), L"market_a", L"124");
    const auto foreign_player = local_root() / L"124" / L"player";
    fs::create_directory(foreign_player);
    gameplay([&] {
        load_site(foreign.address());
        complete_profile_load();
        check(collect_fixture(foreign.address()), "Could not collect the separate profile checkpoint.");
        complete_checkpoint(foreign.address(), save_output, false);
        const auto current_profile = economy::read_profile(player).contents;
        check(get(foreign.address(), 2, true, false) &&
              permissions.set_resale_permission(foreign.address(), 2, 0) == LO_PROFILE_SAVE_FAILED &&
              get(foreign.address(), 2, true, false) && !fs::exists(foreign_player / L"owned.toml") &&
              economy::read_profile(player).contents == current_profile,
              "Resale permissions crossed profiles or wrote to another profile's native destination.");
    });
    profile_available = false;
    gameplay([&] {
        load_records(address, earlier);
        check(get(address, 2, false, true) && permissions.set_resale_permission(address, 2, 1) == LO_UNAVAILABLE &&
              permissions.clear_resale_permission(address, 2) == LO_UNAVAILABLE,
              "The read-only fallback ignored a saved override or claimed to persist a change.");
    });
    profile_available = true;
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        check(get(address, 3, false, true) && std::find(stock_applied.begin(), stock_applied.end(), earlier.back()) ==
              stock_applied.end(), "Older terrain reintroduced a stale profile permission.");
        check(permissions.clear_resale_permission(address, 3) == LO_OK && get(address, 3, true, false) &&
              permissions.clear_resale_permission(address, 3) == LO_ALREADY_SET &&
              permissions.clear_resale_permission(address, 2) == LO_OK && get(address, 2, true, false),
              "Clearing did not restore authored defaults or keep empty clears idempotent.");
    });
    reload_profile(site);
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        LO_Quote quote{};
        check(get(address, 2, true, false) && get(address, 3, true, false) &&
              v1.quote(address, 3, LO_SELL, &quote) == LO_OK && quote.current_balance == before.balance &&
              events.count == 0 && SiteFile::open(site.filename, local_root()).saved_contents == authored.saved_contents,
              "Cleared permissions did not survive reload or changed balance, ownership events, or authored data.");
        check(v1.set_owned(address, 2, 1) == LO_OK && permissions.set_resale_permission(address, 2, 0) == LO_OK &&
              v1.sell(address, 2) == LO_RESALE_DISABLED &&
              v2.sell_with_flags(address, 2, LO_SALE_FORCE_RESALE) == LO_OK && get(address, 2, false, true) &&
              !lookup(address, 2).player_owned && economy::read_profile(player).balance == before.balance &&
              events.count == 2 && events.latest.action == LO_SELL,
              "The v2 force flag failed to bypass a runtime denial or changed the recorded permission.");
    });
    v1.unsubscribe(subscription);
}

void test_save_scope(TestSite& site, const fs::path& profile, const std::vector<std::string>& earlier) {
    const auto address = site.address();
    const auto& land = runtime_api();
    const auto& permissions = *reinterpret_cast<const LO_ApiV3*>(LO_GetApi(LO_API_VERSION_3));
    const auto key = market_seed(SiteFile::open(site.filename, local_root()).sidecar.lexically_relative(fs::canonical(local_root())));
    const auto before = economy::read_profile(profile.parent_path());
    const auto first_id = decode_save_identity(key, earlier[2]).id;
    std::vector<std::string> second;
    gameplay([&] {
        load_site(address);
        complete_profile_load();
        LO_ResalePermission policy{};
        check(lookup(address, 1).player_owned && !lookup(address, 3).player_owned &&
              permissions.get_resale_permission(address, 2, &policy) == LO_OK && !policy.has_override,
              "A fresh save inherited titles or resale overrides from another save on the same map.");
        check(collect_fixture(address), "Could not collect the second save.");
        second = save_output;
        check(first_id != decode_save_identity(key, second[2]).id, "New reused the earlier save's land ID.");
        complete_checkpoint(address, second, false);
        check(land.set_owned(address, 3, 1) == LO_OK && lookup(address, 3).player_owned &&
              !lookup(address, 2).player_owned && economy::read_profile(profile.parent_path()).balance == before.balance,
              "A grant in the second save changed cash, or New tried to liquidate the first save.");
    });
    reload_profile(site);
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        LO_ResalePermission policy{};
        check(!lookup(address, 1).player_owned && lookup(address, 3).player_owned &&
              permissions.get_resale_permission(address, 2, &policy) == LO_OK && policy.has_override && !policy.allowed,
              "Loading the first save lost its separate titles or resale override.");
    });

    insert_class(site.class_tree(), economy::token(key, 4, true));
    insert_class(site.class_tree(), economy::resale_token(key, 4, economy::ResaleOverride::denied));
    economy::native.save(site.class_tree(), before.balance);
    std::vector<std::string> migrated;
    const std::vector<std::string> old_checkpoint{encode_ownership(key, {{2, true}})};
    gameplay([&] {
        load_records(address, old_checkpoint);
        complete_profile_load();
        check(land.buy(address, 3) == LO_UNAVAILABLE, "Legacy holdings could change before their save ID was durable.");
        check(collect_fixture(address), "Could not collect the legacy save's upgraded checkpoint.");
        migrated = save_output;
        complete_checkpoint(address, migrated, true);
        LO_ResalePermission policy{};
        check(lookup(address, 2).player_owned && lookup(address, 4).player_owned &&
              permissions.get_resale_permission(address, 4, &policy) == LO_OK && !policy.allowed && policy.has_override,
              "The upgraded save lost its terrain title, legacy title, or resale override.");
        check(permissions.clear_resale_permission(address, 4) == LO_OK &&
              land.set_owned(address, 4, 0) == LO_OK, "The migrated save could not supersede a legacy title or override.");
        check(economy::read_profile(profile.parent_path()).balance == before.balance,
              "Migrating titles or changing a resale override altered cash.");
    });
    reload_profile(site);
    gameplay([&] {
        load_records(address, migrated);
        complete_profile_load();
        LO_ResalePermission policy{};
        check(!lookup(address, 4).player_owned && permissions.get_resale_permission(address, 4, &policy) == LO_OK &&
              policy.allowed && !policy.has_override, "Reloading reactivated a superseded legacy title or override.");
    });
    gameplay([&] {
        load_records(address, old_checkpoint);
        complete_profile_load();
        check(!lookup(address, 4).player_owned, "A second upgraded save could sell a copy of the legacy holding.");
    });
    gameplay([&] {
        load_records(address, second);
        complete_profile_load();
        check(lookup(address, 3).player_owned && !lookup(address, 4).player_owned, "A migration altered a different save.");
    });
}

void test_profile_economy(const GameImage& image, TestSite& site, TestSite& other) {
    profile_available = true;
    const auto account = local_root() / L"123";
    const auto player = account / L"player";
    check(fs::create_directory(player), "Could not create the native player directory fixture.");
    const auto native_player = player.u8string();
    const auto incorrect_destination = account.u8string();
    image.set_player_directory(native_player);
    image.route_profile_write();
    const auto profile = player / L"owned.toml";
    profile_filename = profile.u8string();
    const auto address = site.address();
    const auto& land = runtime_api();
    insert_class(site.class_tree(), "dozer");
    insert_class(site.class_tree(), "paid_vehicles:1:wheel_loader");
    economy::native.save(site.class_tree(), 1000.0);
    check(fs::is_regular_file(profile) && !fs::exists(account / L"owned.toml"),
          "The native save entry point did not route to the player subfolder.");
    Changes events;
    const auto subscription = land.subscribe(changed, &events);
    std::vector<std::string> earlier;
    std::vector<std::string> old_owned_terrain;
    gameplay([&] {
        load_site(address);
        complete_profile_load();
        check(!session->pause.map.visible(),
              "The profile economy did not attach to ordinary gameplay.");
        check(collect_fixture(address), "The initial terrain save could not be captured.");
        earlier = save_output;
        LO_Quote quote{};
        complete_checkpoint(address, earlier, false, false);
        check(land.buy(address, 3) == LO_CASH_UNAVAILABLE, "A failed checkpoint enabled a cash purchase.");
        complete_checkpoint(address, earlier, true);
        check(land.quote(address, 3, LO_BUY, &quote) == LO_OK && quote.current_balance == 1000 && quote.resulting_balance == 750,
              "The profile writer did not expose a payable quote.");
        image.set_player_directory(incorrect_destination);
        const auto wrong_profile = land.buy(address, 3);
        image.set_player_directory(native_player);
        check(wrong_profile == LO_PROFILE_SAVE_FAILED && !fs::exists(account / L"owned.toml") &&
              !lookup(address, 3).player_owned && events.count == 0 &&
              land.quote(address, 3, LO_BUY, &quote) == LO_OK && quote.current_balance == 1000,
              "A write to the wrong profile was not blocked and rolled back.");
        check(land.buy(address, 3) == LO_OK && land.buy(address, 3) == LO_ALREADY_OWNED,
              "Native profile cash purchase failed or could be duplicated.");
        check(lookup(address, 3).player_owned && fs::is_regular_file(profile),
              "A confirmed order did not persist a native profile file.");

        HANDLE lock = CreateFileW(profile.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "Could not lock the fixture profile before a failing rename.");
        const auto failed = land.sell(address, 3);
        CloseHandle(lock);
        check(failed == LO_PROFILE_SAVE_FAILED && lookup(address, 3).player_owned && events.count == 1 &&
              land.quote(address, 3, LO_SELL, &quote) == LO_OK && quote.current_balance == 750,
              "A failed wallet write did not roll back both live changes together.");
        old_owned_terrain = earlier;
        old_owned_terrain.push_back(economy::token(session->active.seed, 3, true));
    });
    reload_profile(site);
    reload_profile(other);
    gameplay([&] {
        load_site(other.address());
        complete_profile_load();
        LO_Quote quote{};
        check(!lookup(other.address(), 3).player_owned &&
              land.quote(other.address(), 3, LO_BUY, &quote) == LO_CASH_UNAVAILABLE &&
              *reinterpret_cast<double*>(other.address() + balance_offset) == 750,
              "Another site inherited the first site's active entitlement or missed the shared credits.");
    });
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        LO_Quote quote{};
        check(lookup(address, 3).player_owned &&
              land.quote(address, 3, LO_SELL, &quote) == LO_OK && quote.current_balance == 750,
              "The earlier terrain save rolled back only one side of the profile purchase.");
        check(economy::find(site.class_tree(), "dozer") && economy::find(site.class_tree(), "paid_vehicles:1:wheel_loader"),
              "The native writer or reader lost an unrelated equipment entitlement.");
        check(land.sell(address, 3) == LO_OK && land.sell(address, 3) == LO_NOT_OWNED,
              "Retrying the profile sale failed or credited twice.");
    });
    reload_profile(site);
    reload_profile(other);
    gameplay([&] {
        load_records(address, old_owned_terrain);
        complete_profile_load();
        LO_Quote quote{};
        check(!lookup(address, 3).player_owned &&
              land.quote(address, 3, LO_BUY, &quote) == LO_OK && quote.current_balance == 1000 &&
              stock_applied == std::vector<std::string>({"stock_vehicle", "dynamic_missions:1:fixture:0:accepted"}),
              "An old stock snapshot restored only one side of a settled profile transaction.");
        site.put(balance_offset, 250.0);
        check(land.buy(address, 3) == LO_OK && land.quote(address, 3, LO_SELL, &quote) == LO_OK &&
              quote.current_balance == 0.0 && events.count == 3,
              "A purchase with exactly enough native cash did not persist a zero balance.");
    });
    reload_profile(site);
    double zero = -1;
    check(read_native(site.address() + balance_offset, zero) && zero == 0.0,
          "A zero profile balance did not reload.");
    land.unsubscribe(subscription);
    test_forced_profile_sale(site, profile, earlier);
    test_profile_resale(site, other, profile, earlier);
    test_save_scope(site, profile, earlier);
    set_map_work_rules(site, WorkPolicy::fine);
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        site.put(tick_offset, uint32_t{10000});
        session->work_rules.window.record(10000, 100, 2, -4.0, true);
        check(collect_fixture(address), "Could not checkpoint the unassessed fine.");
        const auto pending_fine = save_output;
        const auto before = economy::read_profile(player).balance;
        site.put(tick_offset, 10000 + fine_window_ticks);
        image.set_player_directory(incorrect_destination);
        tick_site(address);
        image.set_player_directory(native_player);
        check(!session->work_rules.window.id.empty() && economy::read_profile(player).balance == before,
              "A failed write discarded the pending fine or changed the profile.");
        site.put(tick_offset, 10000 + fine_window_ticks + 5 * 60);
        tick_site(address);
        check(session->work_rules.window.id.empty() && economy::read_profile(player).balance == before - 500.0,
              "The five-minute fine did not retry or debit the correct amount.");
        reload_profile(site);
        load_records(address, pending_fine);
        tick_site(address);
        check(session->work_rules.window.id.empty() && economy::read_profile(player).balance == before - 500.0,
              "Reloading the profile allowed a duplicate fine.");
    });
    set_map_work_rules(site, WorkPolicy::allow);
    gameplay([&] {
        load_records(address, earlier);
        complete_profile_load();
        if (lookup(address, 2).player_owned)
            check(land.set_owned(address, 2, 0) == LO_OK, "Could not open the customer parcel fixture.");
        const auto* table = LO_GetApi(LO_API_VERSION_8);
        check(table && table->version == LO_API_VERSION_8 && table->size == sizeof(LO_ApiV8),
              "Caller-priced job submission API unavailable.");
        const auto& jobs = *reinterpret_cast<const LO_ApiV8*>(table);
        const LO_JobArea areas[]{{20, {LO_WORK_RECTANGLE, {38.5, 32.5}, 2, 4, 0}, 1},
                                {21, {LO_WORK_RECTANGLE, {39.5, 32.5}, 2, 4, 0}, 1}};
        check(jobs.base.base.replace_job_work(address, areas, 2) == LO_OK, "Could not grant land to both jobs.");
        session->active.job_changes.record(36, {2, 0, {36.5, 32.5}, 1, 4.05});
        check(collect_fixture(address), "Could not save before job submission.");
        const auto pending_submission = save_output;
        const auto before = economy::read_profile(player).balance;
        const LO_JobRepairVisitor no_visit = [](const LO_JobRepair*, void*) {};
        int64_t price = 750;
        const LO_JobPenaltyQuote price_quote = [](const LO_JobRepair* repairs, uint32_t count, double allowance, void* user) {
            check(count == 1 && repairs[0].parcel == 2 && allowance == 1.0,
                  "The caller did not receive the inspected patch and allowance.");
            return *static_cast<int64_t*>(user);
        };
        int64_t penalty = 0;
        const auto submit = [&](int32_t id, int64_t approved) {
            return jobs.submit_priced_job(address, id, approved, &penalty, no_visit, nullptr, price_quote, &price);
        };
        check(submit(20, -1) == LO_CONFLICT && penalty == 750 &&
              economy::read_profile(player).balance == before && session->work_rules.window.id.empty(),
              "The quote charged the balance or used the five-minute window.");
        check(submit(20, 500) == LO_CONFLICT && penalty == 750,
              "The job accepted an outdated quote.");
        price = 600;
        check(submit(20, 750) == LO_CONFLICT && penalty == 600 &&
              economy::read_profile(player).balance == before,
              "A price change did not require a new confirmation.");
        price = 750;
        image.set_player_directory(incorrect_destination);
        const auto failed = submit(20, 750);
        image.set_player_directory(native_player);
        check(failed == LO_PROFILE_SAVE_FAILED && !session->active.job_changes.cells.empty() &&
              economy::read_profile(player).balance == before, "A failed job penalty changed cash or cleared repairs.");
        check(submit(20, 750) == LO_OK && penalty == 750 &&
              economy::read_profile(player).balance == before - 750 &&
              submit(21, -1) == LO_OK && penalty == 0,
              "Submission failed to charge or tried to charge another job for settled damage.");
        reload_profile(site);
        load_records(address, pending_submission);
        complete_profile_load();
        check(jobs.base.base.replace_job_work(address, areas, 2) == LO_OK &&
              submit(20, -1) == LO_OK && penalty == 0 &&
              economy::read_profile(player).balance == before - 750,
              "Retrying from an older checkpoint charged again.");
        session->active.job_changes.record(36, {2, 0, {36.5, 32.5}, 1, 4.05});
        price = 0;
        check(submit(21, -1) == LO_OK && penalty == 0 &&
              session->active.job_changes.cells.empty() && economy::read_profile(player).balance == before - 750,
              "A zero maximum blocked submission or changed the balance.");
        const auto* confirm_api = reinterpret_cast<const LO_ApiV10*>(LO_GetApi(LO_API_VERSION_10));
        check(confirm_api && confirm_api->submit_confirmed_job, "Confirmation API unavailable.");
        session->active.job_changes.record(36, {2, 0, {36.5, 32.5}, 1, 4.05});
        check(confirm_api->submit_confirmed_job(address, 21, -1, &penalty, no_visit, nullptr, price_quote, &price) == LO_CONFLICT &&
              penalty == 0 && !session->active.job_changes.cells.empty(),
              "Zero-dollar violations were cleared without confirmation.");
        check(confirm_api->submit_confirmed_job(address, 21, 0, &penalty, no_visit, nullptr, price_quote, &price) == LO_OK &&
              penalty == 0 && session->active.job_changes.cells.empty() &&
              economy::read_profile(player).balance == before - 750,
              "Confirming a zero-dollar violation did not settle it cleanly.");
    });
    clear_classes(site);
    clear_classes(other);
    profile_available = false;
}

void test_pause_ui(const TestSite& site) {
    gameplay([&] {
        load_site(site.address());
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1200, 840};
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        MapCache cache{stock_texture, 100, 96};
        const std::array<uintptr_t, 2> marker_range{};
        auto markers = reinterpret_cast<uintptr_t>(&marker_range);
        std::string labels;
        const auto draw = [&](bool capture_labels = false) {
            ImGui::NewFrame();
            const StyleSnapshot style;
            if (capture_labels) ImGui::LogToBuffer();
            check(draw_pause(site.address(), 0, 0, false, 0, 0, reinterpret_cast<uintptr_t>(&cache), 0,
                             markers, 0, 0, false, 0, 0, 0, 0) == 0,
                  "The map escaped the native paused state.");
            style.verify();
            if (capture_labels) {
                labels = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
            }
            ImGui::Render();
        };
        draw();
        const auto* button = ImGui::FindWindowByName("##land_ownership_minimap_button");
        check(button && button->DC.CursorStartPos.x == stock_map_origin.x + 8 &&
              button->DC.CursorStartPos.y == stock_map_origin.y + 8,
              "The Parcels button was not placed in the actual Escape map corner.");
        check(!draw_color(*button, framework::gui::paper::button) && draw_color(*button, framework::gui::paper::button_border),
              "The pause-map button did not use the shared paper treatment.");
        io.AddMousePosEvent(button->DC.CursorStartPos.x + 14.0f, button->DC.CursorStartPos.y + 7.0f);
        draw();
        draw();
        const auto& clip_rect = button->ClipRect;
        auto& overlay = *button->DrawList;
        const auto is_red = [](const ImDrawVert& v) { return v.col == framework::gui::paper::red; };
        check(std::any_of(overlay.VtxBuffer.begin(), overlay.VtxBuffer.end(), is_red) &&
              std::all_of(overlay.VtxBuffer.begin(), overlay.VtxBuffer.end(), [&](const ImDrawVert& v) {
                  return !is_red(v) || clip_rect.Contains(v.pos);
              }), "The pause-map overlay did not show the entire hover frame.");
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        draw();
        check(session->pause.map.visible(), "The Parcels button did not open the map.");
        const int stock_before = stock_pause_calls;
        const int painter_before = stock_map_draws;
        draw(true);
        auto* full = ImGui::FindWindowByName("Parcels###land_ownership_market");
        check(full && full->Active && full->Size.x > 1100 && full->Size.y > 750 && stock_pause_calls == stock_before,
              "The overlay did not occupy the full pause view.");
        check(labels.find("Select an outline on the map.") != labels.npos,
              "Opening the market map did not show the unselected prompt.");
        check(draw_color(*full, framework::gui::paper::sheet), "The full map did not draw on a paper sheet.");
        const auto& children = full->DC.ChildWindows;
        check(std::any_of(children.begin(), children.end(), [full](const ImGuiWindow* window) {
            if (!std::strstr(window->Name, "parcel_details")) return false;
            const auto& vertices = full->DrawList->VtxBuffer;
            // ImGui can append child decorations to the parent's draw list.
            return draw_color(*window, framework::gui::paper::inset) ||
                std::any_of(vertices.begin(), vertices.end(), [window](const ImDrawVert& vertex) {
                    return vertex.col == framework::gui::paper::inset &&
                           std::abs(vertex.pos.x - window->Pos.x) < 4.0f && std::abs(vertex.pos.y - window->Pos.y) < 4.0f;
                });
        }), "The selected parcel details did not render as an inset paper card.");
        const auto& commands = full->DrawList->CmdBuffer;
        const auto texture = std::find_if(commands.begin(), commands.end(),
            [](const ImDrawCmd& cmd) { return cmd.TexRef._TexID == stock_texture; });
        check(texture != commands.end(), "The market did not render the stock map.");
        const auto clip = texture->ClipRect;
        const framework::gui::Rect canvas{{clip.x, clip.y}, {clip.z, clip.w}};
        check(canvas.max.x - canvas.min.x > 760 && canvas.max.y - canvas.min.y > 650,
              "The paper layout did not leave room for the map.");
        const auto& world = session->active.bounds;
        MapView overview;
        overview.fit(world);
        const auto check_texture_alignment = [&](bool expected = true) {
            const ImDrawCmd* texture = nullptr;
            for (const auto& cmd : full->DrawList->CmdBuffer)
                if (cmd.TexRef._TexID == stock_texture) texture = &cmd;
            check((texture != nullptr) == expected, "The native map texture routing did not match availability.");
            if (!texture) return;
            check(texture->ElemCount == 6 && texture->ClipRect.x >= canvas.min.x && texture->ClipRect.y >= canvas.min.y &&
                  texture->ClipRect.z <= canvas.max.x && texture->ClipRect.w <= canvas.max.y,
                  "The stock map was not clipped to the expanded canvas.");
            const auto& vertices = full->DrawList->VtxBuffer;
            const auto& indices = full->DrawList->IdxBuffer;
            const auto& first = vertices[texture->VtxOffset + indices[texture->IdxOffset]];
            const auto& last = vertices[texture->VtxOffset + indices[texture->IdxOffset + 2]];
            check(first.uv.x == 0 && first.uv.y == 0 && last.uv.x == 1 && last.uv.y == 1,
                  "The Escape texture was flipped or cropped relative to parcel coordinates.");
            const auto min = overview.project({0, 0}, world, canvas);
            const auto max = overview.project({128.0 / 96.0 * 100.0, 128.0}, world, canvas);
            check(std::hypot(first.pos.x - min.x, first.pos.y - min.y) < 0.01 &&
                  std::hypot(last.pos.x - max.x, last.pos.y - max.y) < 0.01,
                  "The full map texture stretched or drifted from the parcel projection.");
            const auto parcel_corner = overview.project({35, 30}, world, canvas);
            bool has_parcel_stroke = false;
            for (const auto& vertex : vertices) {
                if (vertex.col == IM_COL32(250, 197, 104, 255) &&
                    std::hypot(vertex.pos.x - parcel_corner.x, vertex.pos.y - parcel_corner.y) < 3.0)
                    has_parcel_stroke = true;
            }
            check(has_parcel_stroke, "The real parcel outline did not share the projected texture coordinates.");
        };
        check(stock_map_draws == painter_before + 1 && height_samples == 0,
              "The expanded map did not use the native painter or still sampled the fallback background.");
        check_texture_alignment();

        const auto center = overview.project({64, 64}, world, canvas);
        io.AddMousePosEvent(center.x, center.y);
        draw();
        io.AddMouseWheelEvent(0, 3);
        draw();
        overview.zoom_at(3, {std::floor(center.x), std::floor(center.y)}, world, canvas);
        check_texture_alignment();

        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        draw();
        io.AddMousePosEvent(center.x + 47, center.y - 32);
        draw();
        overview.pan({47, -32}, world, canvas);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        draw();
        check_texture_alignment();

        const auto parcel = overview.project({43, 38}, world, canvas);
        io.AddMousePosEvent(parcel.x, parcel.y);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        draw(true);
        check(labels.find("Parcel 2") != labels.npos && labels.find("Buy parcel") != labels.npos,
              "Clicking an authored outline did not open its detail card and transaction action.");

        const auto click = [&](ImVec2 p) {
            io.AddMousePosEvent(p.x, p.y);
            draw();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            draw();
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            draw(true);
        };
        const auto* card = *std::find_if(children.begin(), children.end(), [](const ImGuiWindow* window) {
            return std::strstr(window->Name, "parcel_details");
        });
        check(!draw_color(*card, framework::gui::paper::button), "The parcel readout still has combo chrome.");
        click({card->DC.CursorStartPos.x + 14.0f, card->DC.CursorStartPos.y + ImGui::GetTextLineHeightWithSpacing() + 8.0f});
        check(labels.find("Parcel 2") != labels.npos && ImGui::GetCurrentContext()->OpenPopupStack.empty(),
              "Clicking the parcel readout changed the selection or opened a picker.");
        const auto bottom_button = [](const ImGuiWindow& window) {
            float y = 0.0f;
            for (const auto& v : window.DrawList->VtxBuffer) {
                if (v.col == framework::gui::paper::button_border) y = std::max(y, v.pos.y);
            }
            check(y > window.Pos.y, "The paper card did not render an outlined action button.");
            float right = -FLT_MAX;
            for (const auto& v : window.DrawList->VtxBuffer) {
                if (v.col != framework::gui::paper::button_border || std::abs(v.pos.y - y) > 2.0f) continue;
                right = std::max(right, v.pos.x);
            }
            return ImVec2{right - 14.0f, y - 8.0f};
        };
        click(bottom_button(*card));
        draw(true);
        draw(true); // Let the nested review card reach its measured height.
        check(labels.find("Confirm purchase") != labels.npos && labels.find("Balance after") != labels.npos,
              "The themed trade review lost its confirmation or balance preview.");
        const auto& review_children = card->DC.ChildWindows;
        const auto review = std::find_if(review_children.begin(), review_children.end(), [](const ImGuiWindow* window) {
            return std::strstr(window->Name, "trade_review");
        });
        check(review != review_children.end(), "The trade confirmation was not placed in a paper review card.");
        click(bottom_button(**review));
        draw(true);
        check(labels.find("Buy parcel") != labels.npos && !lookup(site.address(), 2).player_owned,
              "Cancel in the themed trade review did not preserve ownership and return to the offer.");

        const auto& land = runtime_api();
        check(land.set_owned(site.address(), 2, 1) == LO_OK, "Could not grant a parcel for the market fixture.");
        draw(true);
        check(labels.find("Sell parcel") != labels.npos, "A normal owned parcel lost its Sell action.");
        click(bottom_button(*card));
        draw(true);
        check(labels.find("Confirm sale") != labels.npos, "A normal owned parcel could not open the sale review.");
        session->resale.insert_or_assign(2, false);
        draw(true);
        check(labels.find("Owned by you") != labels.npos &&
              labels.find("Resale is disabled for this parcel.") != labels.npos &&
              labels.find("Sell parcel") == labels.npos && labels.find("Confirm sale") == labels.npos &&
              lookup(site.address(), 2).player_owned,
              "A protected gift still offered a sale, retained a stale review, or lost its owner.");
        check(land.set_owned(site.address(), 2, 0) == LO_OK, "Could not restore the listed parcel for map checks.");

        session->active.parcels.entries[2].sale_availability = SaleAvailability::never;
        click(overview.project({69, 59}, world, canvas));
        check(labels.find("Parcel 3") != labels.npos && labels.find("Parcel 2") == labels.npos &&
              labels.find("This parcel is not listed right now.") != labels.npos,
              "Selecting a second parcel after pan/zoom did not replace the readout and status.");
        click(overview.project({62, 73}, world, canvas));
        check(labels.find("Select an outline on the map.") != labels.npos && labels.find("Parcel 3") == labels.npos,
              "Clicking empty map space did not clear the parcel readout.");

        const int painted = stock_map_draws;
        markers = 0;
        draw();
        check(stock_map_draws == painted && height_samples == 0, "Missing markers did not degrade to just the texture.");
        check_texture_alignment();
        cache.texture = ImTextureID_Invalid;
        draw();
        check_texture_alignment(false);
        const int sampled = height_samples;
        draw();
        check(sampled > 0 && height_samples == sampled, "Missing native texture did not sample fallback exactly once.");
        cache.texture = stock_texture;
        markers = reinterpret_cast<uintptr_t>(&marker_range);
        draw();
        check_texture_alignment();
        io.AddKeyEvent(ImGuiKey_Escape, true);
        draw();
        check(!session->pause.map.visible() && stock_pause_calls == stock_before,
              "Escape did not close just the map.");
        io.AddKeyEvent(ImGuiKey_Escape, false);
        draw();
        check(stock_pause_calls == stock_before + 1, "The native pause screen did not return.");
        click({button->DC.CursorStartPos.x + 14.0f, button->DC.CursorStartPos.y + 7.0f});
        draw(true);
        check(session->pause.map.visible(), "The parcel map could not be reopened after Escape.");
        check(labels.find("Select an outline on the map.") != labels.npos,
              "Reopening the market map did not clear the parcel readout.");
        check(labels.find("Unauthorized work") == labels.npos, "Work policy remains editable from the player map.");
        for (const auto& setting : fine_rate_settings)
            check(labels.find(setting.label) == labels.npos, "A fine rate remains editable from the player map.");
        click({full->DC.CursorStartPos.x + 12.0f, full->DC.CursorStartPos.y + 8.0f});
        check(!session->pause.map.visible(), "The Back button did not close the full-screen map.");
        ImGui::DestroyContext();
    });
}

void test_untracked_pause(TestSite& site) {
    check(!session, "The regular Escape hook test unexpectedly has a gameplay scope.");
    stock_minimap = false;
    capture_after_stock = true;
    bool late_minimap = false;
    last_stock_pause_frame = -1;
    untracked_pause = {};
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1200, 840};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    const auto draw = [&] {
        ImGui::NewFrame();
        check(draw_pause(site.address(), 0, 0, false, 0, 0, 0, 0, 0, 0, 0, false, 0, 0, 0, 0) == 0,
              "The untracked native view left the pause screen.");
        if (late_minimap) draw_minimap_fixture();
        ImGui::Render();
    };
    const auto click = [&](ImVec2 point) {
        io.AddMousePosEvent(point.x, point.y);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        draw();
    };
    draw();
    draw();
    const auto* button = ImGui::FindWindowByName("##land_ownership_minimap_button");
    check(button && button->Active && button->DrawList->VtxBuffer.Size > 0 &&
          button->DC.CursorStartPos.x > 970 && button->Pos.x + button->Size.x <= 1100 && button->DC.CursorStartPos.y == 98,
          "The button should remain visible at the Escape card when the small map has not drawn.");
    check(untracked_pause.view_only.parcels.entries.size() == 4 &&
          runtime_api().buy(site.address(), 2) == LO_UNAVAILABLE,
          "The untracked pause view did not load read-only parcel data.");

    late_minimap = true;
    draw();
    draw();
    check(button->DC.CursorStartPos.x == 848 && button->DC.CursorStartPos.y == 148 && button->DrawList->VtxBuffer.Size > 0,
          "A minimap drawn after the Escape card did not anchor the visible button.");
    click({button->DC.CursorStartPos.x + 14.0f, button->DC.CursorStartPos.y + 8.0f});
    draw();
    const auto* full = ImGui::FindWindowByName("Parcels###land_ownership_market");
    check(untracked_pause.map.visible() && full && full->Active &&
          full->Size.x > 1100 && full->Size.y > 750 && runtime_api().buy(site.address(), 2) == LO_UNAVAILABLE,
          "A pause frame available only after stock could not open the read-only full-screen view.");
    click({full->DC.CursorStartPos.x + 12.0f, full->DC.CursorStartPos.y + 8.0f});
    check(!untracked_pause.map.visible(), "The untracked view did not return to stock pause.");

    untracked_pause = {};
    site.put(map_cell_size_offset, 0.0f);
    draw();
    click({button->DC.CursorStartPos.x + 14.0f, button->DC.CursorStartPos.y + 8.0f});
    draw();
    check(untracked_pause.map.visible() && full->Active && untracked_pause.view_only.bounds.max.x == 0.0,
          "Unreadable terrain hid the pause entry or prevented the full-screen status view.");
    site.put(map_cell_size_offset, 1.0f);
    untracked_pause = {};
    ImGui::DestroyContext();
    capture_after_stock = false;
    stock_minimap = true;
}

}

int wmain(int argc, wchar_t** argv) {
    try {
        check(argc == 2, "Pass the installed game executable.");
        GameImage image(argv[1]);
        mapped_test_base = reinterpret_cast<uintptr_t>(image.base);
        SetUnhandledExceptionFilter(report_fault);
        MLApi loader{};
        loader.version = ML_API_VERSION;
        loader.game = image.base;
        loader.game_id = "unknown";
        loader.HookCall = find_hook;
        loader.Log = log_fixture;
        loader.ImGui = capture_mock;
        check(!install_market(loader) && hook_count == 0, "The marketplace hooked an unsupported build.");
        loader.game_id = "8bc760ee0dcf";
        reject_call = 0x10E0A73;
        check(!install_market(loader) && !installed, "A partial guard installed an active runtime.");
        reject_call = 0;
        hook_count = 0;
        check(install_market(loader) && profile_available && stock_cache_available && original_pause_paint &&
              save_observer_available && work::installed && hook_count == 23,
              "Marketplace or profile economy signatures did not match the executable.");
        image.bind_file_and_crt_imports();
        native_height = sample_height;
        Scratch scratch;
        const auto root = local_root();
        TestSite map(root, L"market_a");
        TestSite other(root, L"market_b");
        test_rules_and_projection();
        test_resale_transactions();
        test_force_resale_api();
        test_borrowed_paper_wrap();
        test_paper_buttons();
        profile_available = false;
        test_work_access(map, other);
        test_terrain_layout();
        test_work_violations(map);
        test_job_inspections(map);
        test_temporary_ownership(map, other);
        test_native_save(map, other);
        test_pause_ui(map);
        test_untracked_pause(map);
        test_profile_economy(image, map, other);
        puts("PASS: paper UI, native Escape map, work rules and fines, job-site inspections, resale overrides and gameplay API, save-scoped titles, legacy migration, and profile write rollback");
        return 0;
    } catch (const std::exception& error) {
        fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
