#include "editor.hpp"
#include "parcel_geometry.hpp"
#include "../../shared-gui/editor.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace land_ownership {
namespace {

using framework::gui::Dropdown;
using framework::gui::editor::FloatingPanel;
using framework::gui::editor::PanelAppearance;
using framework::gui::editor::PanelLayout;
using framework::gui::editor::viewport_accepts_pointer;

enum class Edit { select, draw, reshape };
constexpr ImU32 owned_color = IM_COL32(105, 219, 167, 255);
constexpr ImU32 unowned_color = IM_COL32(141, 194, 251, 255);
constexpr ImU32 selected_color = IM_COL32(255, 217, 125, 255);
constexpr ImU32 snapped_color = IM_COL32(255, 247, 215, 255);
constexpr ImU32 invalid_move_color = IM_COL32(255, 114, 103, 255);
constexpr float corner_hit_radius = 10.5f;
constexpr float corner_hit_distance_squared = corner_hit_radius * corner_hit_radius;
constexpr float snap_corner_radius = 15.0f;
constexpr float snap_edge_radius = 8.0f;

struct ParcelMove {
    ParcelId id;
    Point grabbed;
    ImVec2 pressed_at;
    Point offset{};
    std::optional<Point> last_request;
    std::optional<ParcelTranslation> collision;
    Boundary preview;
    bool valid = false;
    bool aligned = false;

    ParcelMove(ParcelId parcel, Point contact, ImVec2 mouse) : id(parcel), grabbed(contact), pressed_at(mouse) {}
};

struct CornerMove {
    ParcelId id;
    size_t index;
    Point grabbed;
    ImVec2 pressed_at;
    Boundary preview;
    std::optional<Point> last_ground;
    ImVec2 last_mouse{};
    bool snapped = false;
};

bool inside_site(const Boundary& boundary, Bounds bounds) {
    return std::all_of(boundary.begin(), boundary.end(), [bounds](Point p) { return bounds.contains(p); });
}

struct Editor {
    struct FineRateDraft {
        std::optional<double> saved;
        FineRateText text{};
        bool invalid = false;
    };
    std::filesystem::path filename;
    std::filesystem::path local_root;
    std::optional<SiteFile> file;
    std::optional<Parcels> saved_snapshot;
    std::string error;
    bool load_attempted = false;
    bool active = false;
    bool dirty = false;
    int activated_frame = -1;
    ParcelId selected = 0;
    ParcelId value_editor_id = 0;
    std::array<char, 64> value_input{};
    std::array<FineRateDraft, fine_rate_settings.size()> fine_rate_drafts;
    FineRateText test_volume = fine_rate_text(10.0); // Editor only, never serialized.
    Edit mode = Edit::select;
    Boundary draft;
    std::optional<size_t> corner;
    bool dragging = false;
    bool corner_snapped = false;
    std::optional<ParcelMove> move;
    std::optional<CornerMove> corner_move;

    void load() {
        load_attempted = true;
        error.clear();
        try {
            file = SiteFile::open(filename, local_root);
        } catch (const std::exception& failure) {
            error = failure.what();
        }
    }

    void save() {
        saved_snapshot.reset();
        dirty = true;
        try {
            file->save();
            dirty = false;
            error.clear();
        } catch (const std::exception& failure) {
            error = failure.what();
        }
    }

    const Parcels* saved_parcels() {
        if (!load_attempted && !filename.empty()) load();
        if (!file) return nullptr;
        if (!dirty) return &file->parcels;
        // While editing, keep any unsaved changes in memory for a retry.
        // The passive overlay only uses what is on disk.
        if (!saved_snapshot) {
            saved_snapshot.emplace();
            try {
                *saved_snapshot = SiteFile::open(filename, local_root).parcels;
            } catch (const std::exception&) {
                return nullptr;
            }
        }
        return &*saved_snapshot;
    }

    Parcel* selection() {
        auto& entries = file->parcels.entries;
        const auto it = std::find_if(entries.begin(), entries.end(),
                                     [this](const Parcel& p) { return p.id == selected; });
        return it == entries.end() ? nullptr : &*it;
    }

    void end_edit() {
        mode = Edit::select;
        corner.reset();
        dragging = false;
        corner_snapped = false;
        move.reset();
        corner_move.reset();
        draft.clear();
    }

    const char* placement_error(const Boundary& boundary, Bounds bounds, ParcelId ignored) const {
        if (const char* invalid = boundary_error(boundary)) return invalid;
        if (!inside_site(boundary, bounds)) return "Move every corner inside the site.";
        if (overlapping_parcel(file->parcels, boundary, ignored))
            return "This boundary overlaps another parcel.";
        return nullptr;
    }

    const char* draft_error(Bounds bounds) const {
        return placement_error(draft, bounds, mode == Edit::reshape ? selected : 0);
    }

    void commit_draft() {
        if (mode == Edit::draw) selected = file->parcels.add(std::move(draft));
        else selection()->boundary = std::move(draft);
        end_edit();
        save();
    }
};

Editor state;

float outline_spacing(Bounds bounds) {
    // Give long edges more samples without scaling work with the full map size.
    const double extent = std::max(bounds.max.x - bounds.min.x, bounds.max.z - bounds.min.z);
    return std::max(static_cast<float>(extent / 768.0), 1.5f);
}

ImU32 saved_outline_color(const Parcel& parcel) {
    return parcel.starts_player_owned ? owned_color : unowned_color;
}

float distance_squared(ImVec2 a, ImVec2 b) {
    return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y);
}

Point point_on_edge(Point a, Point b, double fraction) {
    return {a.x + (b.x - a.x) * fraction, a.z + (b.z - a.z) * fraction};
}

bool same_point(Point a, Point b) {
    return a.x == b.x && a.z == b.z;
}

struct SnapCandidate {
    std::optional<Point> point;
    float best_distance_squared;

    void consider(Point candidate, ImVec2 projected, ImVec2 cursor) {
        const float distance = distance_squared(projected, cursor);
        if (distance < best_distance_squared) {
            point = candidate;
            best_distance_squared = distance;
        }
    }
};

void snap_projected_segment(const Viewport& view, ImVec2 cursor, Point a, Point b,
                            double low, double high, ImVec2 first, ImVec2 last, SnapCandidate& best) {
    const float dx = last.x - first.x;
    const float dy = last.y - first.y;
    const float length_squared = dx * dx + dy * dy;
    if (length_squared < 0.25f) return;
    const auto screen_fraction = [=](ImVec2 point) {
        return ((point.x - first.x) * dx + (point.y - first.y) * dy) / length_squared;
    };
    const float nearest = std::clamp(screen_fraction(cursor), 0.0f, 1.0f);
    const ImVec2 chord_point{first.x + dx * nearest, first.y + dy * nearest};
    constexpr float search_radius = snap_edge_radius + 3.0f;
    if (distance_squared(chord_point, cursor) > search_radius * search_radius) return;

    // Screen interpolation is not world interpolation in a perspective view.
    // Refine against the camera projection while keeping the point on the X/Z edge.
    const float length = std::sqrt(length_squared);
    double fraction = low + (high - low) * nearest;
    for (int i = 0; i < 7; ++i) {
        const Point candidate = point_on_edge(a, b, fraction);
        const auto projected = view.project(view.camera, candidate);
        if (!projected) break;
        best.consider(candidate, *projected, cursor);
        const float along = screen_fraction(*projected);
        if (std::abs(along - nearest) * length < 0.2f) break;
        if (along < nearest) low = fraction;
        else high = fraction;
        fraction = (low + high) * 0.5;
    }
}

std::optional<Point> snap_to_parcels(const Viewport& view, ImVec2 cursor, std::optional<Point> ground,
                                    ParcelId ignored = 0) {
    const auto& parcels = state.file->parcels.entries;
    SnapCandidate corner{std::nullopt, snap_corner_radius * snap_corner_radius};
    for (const auto& parcel : parcels) {
        if (parcel.id == ignored) continue;
        for (const Point point : parcel.boundary) {
            if (const auto projected = view.project(view.camera, point)) corner.consider(point, *projected, cursor);
        }
    }
    if (corner.point) return corner.point;

    SnapCandidate edge{std::nullopt, snap_edge_radius * snap_edge_radius};
    for (const auto& parcel : parcels) {
        if (parcel.id == ignored) continue;
        const auto& boundary = parcel.boundary;
        for (size_t i = 0; i < boundary.size(); ++i) {
            const Point a = boundary[i];
            const Point b = boundary[(i + 1) % boundary.size()];
            const double dx = b.x - a.x;
            const double dz = b.z - a.z;
            const double length_squared = dx * dx + dz * dz;
            if (length_squared == 0.0) continue;

            // The terrain hit gives an extra sample for steep or uneven edges.
            if (ground) {
                const double fraction = std::clamp(((ground->x - a.x) * dx + (ground->z - a.z) * dz) / length_squared,
                                                   0.0, 1.0);
                const Point candidate = point_on_edge(a, b, fraction);
                if (const auto projected = view.project(view.camera, candidate))
                    edge.consider(candidate, *projected, cursor);
            }

            const int samples = static_cast<int>(std::clamp(std::ceil(std::sqrt(length_squared) / 12.0), 1.0, 8.0));
            auto previous = view.project(view.camera, a);
            for (int sample = 1; sample <= samples; ++sample) {
                const double low = static_cast<double>(sample - 1) / samples;
                const double high = static_cast<double>(sample) / samples;
                const auto next = view.project(view.camera, point_on_edge(a, b, high));
                if (previous && next) snap_projected_segment(view, cursor, a, b, low, high, *previous, *next, edge);
                previous = next;
            }
        }
    }
    return edge.point;
}

std::optional<size_t> corner_at(const Viewport& view, const Boundary& boundary, ImVec2 mouse) {
    std::optional<size_t> closest;
    float best = corner_hit_distance_squared;
    for (size_t i = 0; i < boundary.size(); ++i) {
        const auto screen = view.project(view.camera, boundary[i]);
        if (!screen) continue;
        const float distance = distance_squared(*screen, mouse);
        if (distance < best) {
            closest = i;
            best = distance;
        }
    }
    return closest;
}

void insert_corner(const Viewport& view, Point ground, ImVec2 mouse) {
    if (state.draft.size() >= max_corners) return;
    float best = 100.0f;
    std::optional<size_t> edge;
    Point nearest{};
    for (size_t i = 0; i < state.draft.size(); ++i) {
        const Point a = state.draft[i];
        const Point b = state.draft[(i + 1) % state.draft.size()];
        const double dx = b.x - a.x;
        const double dz = b.z - a.z;
        const double length_squared = dx * dx + dz * dz;
        if (length_squared < 0.0001) continue;
        const double fraction = ((ground.x - a.x) * dx + (ground.z - a.z) * dz) / length_squared;
        if (fraction <= 0.0 || fraction >= 1.0) continue;
        const Point candidate = point_on_edge(a, b, fraction);
        const auto screen = view.project(view.camera, candidate);
        if (!screen) continue;
        const float distance = distance_squared(mouse, *screen);
        if (distance < best) {
            edge = i;
            nearest = candidate;
            best = distance;
        }
    }
    if (edge) {
        state.corner = *edge + 1;
        state.draft.insert(state.draft.begin() + *state.corner, nearest);
    }
}

bool drag_corner(const Viewport& view, Boundary& boundary, size_t i, ParcelId id,
                 std::optional<Point> ground, std::optional<Point> target) {
    const auto snapped = snap_to_parcels(view, ImGui::GetIO().MousePos, ground, id);
    if (!snapped && !target) return false;

    const size_t count = boundary.size();
    const Point start = boundary[i];
    const Point previous = boundary[(i + count - 1) % count];
    const Point next = boundary[(i + 1) % count];
    const bool start_valid = !state.placement_error(boundary, view.bounds, id);
    const auto& parcels = state.file->parcels;
    Boundary candidate = boundary;
    const auto can_reach = [&](Point point) {
        candidate[i] = point;
        if (state.placement_error(candidate, view.bounds, id)) return false;
        // A legacy overlap can move straight to a valid repair. From a valid
        // start, neither incident edge may sweep through a neighbor's area.
        return !start_valid || same_point(start, point) ||
            (!overlapping_parcel(parcels, {previous, start, point}, id) &&
             !overlapping_parcel(parcels, {next, start, point}, id));
    };

    if (snapped && can_reach(*snapped)) {
        boundary[i] = *snapped;
        return true;
    }
    if (target && can_reach(*target)) {
        boundary[i] = *target;
        return false;
    }
    if (!start_valid) return false;

    // Keep the last valid point along the attempted drag. Re-evaluate from
    // there on the next frame so reversing direction releases the contact.
    const Point requested = target ? *target : *snapped;
    double valid = 0.0;
    double blocked = 1.0;
    for (int step = 0; step < 16; ++step) {
        const double middle = (valid + blocked) * 0.5;
        if (can_reach(point_on_edge(start, requested, middle))) valid = middle;
        else blocked = middle;
    }
    boundary[i] = point_on_edge(start, requested, valid);
    return false;
}

void update_corner_move(const Viewport& view, std::optional<Point> ground) {
    if (!state.corner_move) return;
    auto& move = *state.corner_move;
    const auto& io = ImGui::GetIO();
    auto* parcel = state.selection();
    const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    if (state.mode != Edit::select || !parcel || parcel->id != move.id || io.AppFocusLost ||
        ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
        (!released && !ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
        state.corner_move.reset();
        return;
    }

    const Point original = parcel->boundary[move.index];
    const float threshold_squared = io.MouseDragThreshold * io.MouseDragThreshold;
    if (ground && (move.last_ground || distance_squared(io.MousePos, move.pressed_at) >= threshold_squared) &&
        (!move.last_ground || !same_point(*ground, *move.last_ground) ||
         distance_squared(io.MousePos, move.last_mouse) != 0.0f)) {
        const Point target{original.x + (ground->x - move.grabbed.x), original.z + (ground->z - move.grabbed.z)};
        move.snapped = drag_corner(view, move.preview, move.index, move.id, ground, target);
        move.last_ground = ground;
        move.last_mouse = io.MousePos;
    }
    if (!released) return;
    if (ground && !same_point(original, move.preview[move.index]) &&
        !state.placement_error(move.preview, view.bounds, move.id)) {
        parcel->boundary = std::move(move.preview);
        state.save();
    }
    state.corner_move.reset();
}

void update_parcel_move(Bounds bounds, std::optional<Point> ground) {
    if (!state.move) return;
    auto& move = *state.move;
    auto* parcel = state.selection();
    const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    if (state.mode != Edit::select || !parcel || parcel->id != move.id ||
        (!released && !ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
        state.move.reset();
        return;
    }

    const auto& io = ImGui::GetIO();
    const float threshold_squared = io.MouseDragThreshold * io.MouseDragThreshold;
    if (ground && distance_squared(io.MousePos, move.pressed_at) >= threshold_squared) {
        const Point request{ground->x - move.grabbed.x, ground->z - move.grabbed.z};
        if (!move.last_request || !same_point(*move.last_request, request)) {
            move.last_request = request;
            auto requested_outline = translate_boundary(parcel->boundary, request);
            move.valid = inside_site(requested_outline, bounds);
            if (!move.valid) {
                move.preview = std::move(requested_outline);
                move.aligned = false;
            } else {
                if (!move.collision) move.collision.emplace(*parcel, state.file->parcels);
                const Point from = move.offset;
                Point offset = move.collision->resolve(from, request);
                auto translated = translate_boundary(parcel->boundary, offset);
                if (!inside_site(translated, bounds)) {
                    offset = from;
                    translated = translate_boundary(parcel->boundary, from);
                }
                const Point direction{request.x - from.x, request.z - from.z};
                move.offset = offset;
                move.valid = !move.collision->overlaps_at(offset) && !boundary_error(translated);
                auto aligned = move.valid ? move.collision->align_edge(translated, direction, bounds, move.aligned)
                                          : std::nullopt;
                move.aligned = aligned.has_value();
                move.preview = aligned ? std::move(*aligned) : std::move(translated);
            }
        }
    } else {
        move.last_request.reset();
        move.preview.clear();
        move.valid = false;
        move.aligned = false;
    }
    if (!released) return;
    if (move.valid && (move.aligned || !same_point(move.offset, {}))) {
        parcel->boundary = std::move(move.preview);
        state.save();
    }
    state.move.reset();
}

void handle_viewport(const Viewport& view, std::optional<Point> ground, bool over_first_corner,
                     std::optional<size_t> selected_corner) {
    const auto mouse = ImGui::GetIO().MousePos;
    if (state.dragging && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        state.corner_snapped = drag_corner(view, state.draft, *state.corner, state.selected, ground, ground);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        state.dragging = false;
        state.corner_snapped = false;
    }
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return;

    switch (state.mode) {
    case Edit::draw:
        if (over_first_corner) {
            if (!state.draft_error(view.bounds)) state.commit_draft();
        } else if (ground && state.draft.size() < max_corners &&
                   (state.draft.empty() || !same_point(*ground, state.draft.back()))) {
            state.draft.push_back(*ground);
        }
        break;
    case Edit::reshape:
        state.corner = corner_at(view, state.draft, mouse);
        state.dragging = state.corner.has_value();
        state.corner_snapped = false;
        if (ground && !state.corner) insert_corner(view, *ground, mouse);
        break;
    case Edit::select: {
        Parcel* preferred = state.selection();
        state.move.reset();
        state.corner_move.reset();
        if (selected_corner) {
            const Point grabbed = ground.value_or(preferred->boundary[*selected_corner]);
            state.corner_move = CornerMove{preferred->id, *selected_corner, grabbed, mouse, preferred->boundary, {}};
            break;
        }
        if (ground) {
            state.selected = 0;
            const auto& entries = state.file->parcels.entries;
            // A selected legacy parcel must remain draggable even when it is
            // completely covered by another saved parcel.
            if (preferred && contains(preferred->boundary, *ground)) {
                state.selected = preferred->id;
                state.move.emplace(preferred->id, *ground, mouse);
                break;
            }
            for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
                if (!contains(it->boundary, *ground)) continue;
                state.selected = it->id;
                state.move.emplace(it->id, *ground, mouse);
                break;
            }
        }
        break;
    }
    }
}

void draw_corners(const Viewport& view, const Boundary& boundary, ImU32 color,
                  std::optional<size_t> active = std::nullopt, bool snapped = false) {
    auto& draw = *ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
    for (size_t i = 0; i < boundary.size(); ++i) {
        const auto pixel = view.project(view.camera, boundary[i]);
        if (!pixel || std::abs(pixel->x) > 32'000 || std::abs(pixel->y) > 32'000) continue;
        const bool selected = active == i;
        const float radius = selected ? 7.0f : 4.5f;
        draw.AddCircleFilled(*pixel, radius + 1.5f, IM_COL32(19, 24, 20, 255), 12);
        draw.AddCircleFilled(*pixel, radius, selected && snapped ? snapped_color : color, 12);
    }
}

bool confirm_delete(ParcelId id) {
    if (ImGui::Button("Delete")) ImGui::OpenPopup("Delete parcel?");
    if (!ImGui::BeginPopup("Delete parcel?")) return false;
    ImGui::Text("Delete parcel %d?", id);
    const bool confirmed = ImGui::Button("Delete parcel");
    ImGui::SameLine();
    if (ImGui::Button("Keep parcel") || confirmed) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return confirmed;
}

void draw_metadata_controls(Parcel& parcel) {
    ImGui::PushID(parcel.id);
    auto& input = state.value_input;
    if (state.value_editor_id != parcel.id) {
        state.value_editor_id = parcel.id;
        input.fill('\0');
        if (parcel.value) std::to_chars(input.data(), input.data() + input.size(), *parcel.value);
    }

    const auto& style = ImGui::GetStyle();
    const float button_widths = ImGui::CalcTextSize("Set value").x + ImGui::CalcTextSize("Clear").x +
                                4.0f * style.FramePadding.x + 2.0f * style.ItemSpacing.x;
    ImGui::TextUnformatted("Value");
    ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - button_widths));
    const bool submitted = ImGui::InputTextWithHint("##value", "Unset", input.data(), input.size(),
                                                   ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string_view entered(input.data());
    ParcelValue amount{};
    const char* end = entered.data() + entered.size();
    const auto parsed = std::from_chars(entered.data(), end, amount);
    const bool valid = !entered.empty() && entered.size() <= std::numeric_limits<ParcelValue>::digits10 + 1 &&
                       entered.front() >= '0' && entered.front() <= '9' &&
                       parsed.ec == std::errc{} && parsed.ptr == end;
    const bool can_set = valid && parcel.value != amount;
    ImGui::SameLine();
    ImGui::BeginDisabled(!can_set);
    const bool set = ImGui::Button("Set value");
    ImGui::EndDisabled();
    if (can_set && (set || submitted)) {
        parcel.value = amount;
        state.save();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!parcel.value && entered.empty());
    if (ImGui::Button("Clear")) {
        input.fill('\0');
        if (parcel.value) {
            parcel.value.reset();
            state.save();
        }
    }
    ImGui::EndDisabled();
    if (input[0] && !valid)
        ImGui::TextWrapped("Enter a whole number from 0 to 9,223,372,036,854,775,807.");

    const auto current = std::find_if(sale_options.begin(), sale_options.end(),
        [&parcel](const SaleOption& choice) { return choice.mode == parcel.sale_availability; });
    ImGui::TextUnformatted("Sale availability");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    {
        Dropdown dropdown("##sale_availability", current->label);
        if (dropdown) {
            for (const auto& choice : sale_options) {
                const bool selected = choice.mode == parcel.sale_availability;
                if (dropdown.option(choice.label, selected) && !selected) {
                    parcel.sale_availability = choice.mode;
                    state.save();
                }
            }
        }
    }
    bool resale = parcel.allows_resale();
    if (ImGui::Checkbox("Allow resale", &resale)) {
        parcel.allow_resale = resale;
        state.save();
    }
    ImGui::SetItemTooltip("By default, parcels that start player-owned cannot be resold.");
    ImGui::PopID();
}

void draw_selection_controls() {
    auto& entries = state.file->parcels.entries;
    ImGui::BeginDisabled(entries.size() >= max_parcels ||
                         state.file->parcels.next_id == std::numeric_limits<ParcelId>::max());
    if (ImGui::Button("New parcel")) state.mode = Edit::draw;
    ImGui::EndDisabled();
    const auto label = state.selected ? "Parcel " + std::to_string(state.selected) : "Select a parcel";
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    {
        Dropdown dropdown("##parcels", label.c_str());
        if (dropdown) {
            for (const auto& entry : entries) {
                const auto name = "Parcel " + std::to_string(entry.id);
                if (dropdown.option(name.c_str(), entry.id == state.selected)) state.selected = entry.id;
            }
        }
    }
    if (auto* parcel = state.selection()) {
        if (ImGui::Checkbox("Starts player-owned", &parcel->starts_player_owned)) state.save();
        if (ImGui::Button("Edit boundary")) {
            state.draft = parcel->boundary;
            state.mode = Edit::reshape;
        }
        ImGui::SameLine();
        if (confirm_delete(parcel->id)) {
            const auto removed = std::find_if(entries.begin(), entries.end(),
                                               [parcel](const Parcel& item) { return &item == parcel; });
            entries.erase(removed);
            state.selected = 0;
            state.save();
        } else if (state.mode == Edit::select) {
            draw_metadata_controls(*parcel);
            if (!state.move && !state.corner_move && overlapping_parcel(state.file->parcels, parcel->boundary, parcel->id))
                ImGui::TextWrapped("This parcel overlaps a neighbor. Move it or edit its boundary.");
        }
    } else {
        state.value_editor_id = 0;
    }
    if (!entries.empty() && state.mode == Edit::select)
        ImGui::TextDisabled("Drag a corner or move from inside.");
}

std::string fine_label(double amount) {
    auto digits = std::to_string(static_cast<unsigned>(amount));
    if (digits.size() > 3) digits.insert(digits.size() - 3, ",");
    return "$" + digits;
}

void draw_penalty_preview(const FineRates& rates, bool valid) {
    using framework::gui::editor::value_row;
    ImGui::SeparatorText("Penalty preview");
    if (!valid) {
        ImGui::TextWrapped("Enter valid fine settings to see the preview.");
        return;
    }
    ImGui::TextWrapped("Unrepaired cut or fill on one parcel after 5 minutes. Each direction is assessed separately.");
    value_row("Volume", "Fine");
    ImGui::Separator();
    const double first = rates.tolerance + 1.0;
    for (double volume : {rates.tolerance, first, first + rates.tenfold_volume * 0.5,
                          first + rates.tenfold_volume, first + rates.tenfold_volume * 2.0}) {
        const double amount = rates.assess(volume);
        char label[48]{};
        std::snprintf(label, sizeof label, "%.9g m³", volume);
        value_row(label, fine_label(amount).c_str());
        if (amount >= fine_limit) break;
    }
    ImGui::Separator();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.42f);
    ImGui::InputText("Test volume (m³)", state.test_volume.data(), state.test_volume.size(),
                     ImGuiInputTextFlags_CharsScientific | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::SetItemTooltip("Try a volume without changing the map.");
    if (const auto volume = parse_volume_or_rate(state.test_volume.data()))
        value_row("Test fine", fine_label(rates.assess(*volume)).c_str());
    else
        ImGui::TextWrapped("Enter a volume of zero or more.");
    value_row("Maximum per check", fine_label(fine_limit).c_str());
}

void draw_map_work_rules() {
    if (!ImGui::CollapsingHeader("Unauthorized work (map)")) return;
    auto& parcels = state.file->parcels;
    const auto& current = work_policy_option(parcels.work_policy);
    bool changed = false;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.42f);
    if (Dropdown dropdown("Work policy##land_ownership_map", current.label); dropdown) {
        for (const auto& option : work_policies) {
            if (dropdown.option(option.label, parcels.work_policy == option.policy) &&
                parcels.work_policy != option.policy) {
                parcels.work_policy = option.policy;
                changed = true;
            }
            ImGui::SetItemTooltip("%s", option.description);
        }
    }
    if (parcels.work_policy == WorkPolicy::fine) {
        constexpr auto flags = ImGuiInputTextFlags_CharsScientific | ImGuiInputTextFlags_EnterReturnsTrue |
                               ImGuiInputTextFlags_AutoSelectAll;
        // Keep the three numeric fields aligned even beside the vertical scrollbar.
        const float available = ImGui::GetContentRegionAvail().x;
        float width = available * 0.42f;
        for (const auto& field : fine_rate_settings)
            width = std::min(width, available - ImGui::CalcTextSize(field.label).x - ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::PushItemWidth(std::max(ImGui::GetFontSize() * 4.0f, width));
        FineRates preview = parcels.fine_rates;
        bool valid = true;
        for (size_t index = 0; index < fine_rate_settings.size(); ++index) {
            const auto& field = fine_rate_settings[index];
            auto& rate = parcels.fine_rates.*field.value;
            auto& draft = state.fine_rate_drafts[index];
            if (draft.saved != rate) draft = {rate, fine_rate_text(rate), false};
            const bool enter = ImGui::InputText(field.label, draft.text.data(), draft.text.size(), flags);
            const auto amount = parse_fine_rate(draft.text.data(), field);
            const bool commit = enter || ImGui::IsItemDeactivatedAfterEdit();
            if (!amount) {
                valid = false;
                if (commit) draft.invalid = true;
            } else {
                draft.invalid = false;
                preview.*field.value = *amount;
                if (commit) {
                    changed |= rate != *amount;
                    rate = *amount;
                    draft = {rate, fine_rate_text(rate), false};
                }
            }
            ImGui::SetItemTooltip("%s", field.help);
            if (draft.invalid) ImGui::TextWrapped("Enter a value from %g to %g.", field.min, field.max);
        }
        ImGui::PopItemWidth();
        draw_penalty_preview(preview, valid);
    } else state.fine_rate_drafts = {};
    if (changed) state.save();
}

void draw_boundary_controls(Bounds bounds) {
    const bool creating = state.mode == Edit::draw;
    const char* error = state.draft_error(bounds);

    ImGui::BeginDisabled(error != nullptr || state.dragging);
    if (ImGui::Button(creating ? "Finish parcel" : "Apply boundary")) state.commit_draft();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (creating) {
        ImGui::BeginDisabled(state.draft.empty());
        if (ImGui::Button("Undo corner")) state.draft.pop_back();
        ImGui::EndDisabled();
    } else {
        ImGui::BeginDisabled(!state.corner || state.draft.size() <= 3 || state.dragging);
        if (ImGui::Button("Remove corner")) {
            state.draft.erase(state.draft.begin() + *state.corner);
            state.corner.reset();
        }
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) state.end_edit();
    if (state.mode != Edit::select) {
        if (error && state.draft.size() >= 3) ImGui::TextWrapped("%s", error);
        else if (creating) ImGui::TextWrapped("Snap to nearby parcels. Click the first corner to close.");
        else ImGui::TextWrapped("Drag corners to snap to nearby parcels, or click an edge to add a corner.");
    }
}

}

void reset_parcel_editor() {
    state = {};
}

void set_parcel_editor_site(const std::filesystem::path& site, const std::filesystem::path& local_root) {
    if (state.filename != site || state.local_root != local_root) {
        reset_parcel_editor();
        state.filename = site;
        state.local_root = local_root;
    }
}

bool parcel_tool_active() {
    return state.active;
}

void start_parcel_tool() {
    state.active = true;
    state.activated_frame = ImGui::GetFrameCount();
    if (!state.file) state.load();
}

void stop_parcel_tool() {
    state.active = false;
    state.value_editor_id = 0;
    state.end_edit();
}

ParcelPanel draw_parcel_panel(Bounds bounds) {
    constexpr PanelLayout layout{{1.5f, 3.0f}, {24.0f, 19.0f}, {20.0f, 10.0f}};
    bool open = true;
    const FloatingPanel panel("Parcels###land_ownership_panel", open, layout, PanelAppearance::host);
    if (panel) {
        if (!state.file) {
            ImGui::TextWrapped("%s", state.error.c_str());
            if (ImGui::Button("Retry load")) state.load();
        } else {
            if (state.mode == Edit::select) {
                draw_selection_controls();
                if (state.mode == Edit::select) draw_map_work_rules();
            }
            else draw_boundary_controls(bounds);
            if (state.dirty) {
                ImGui::TextWrapped("Unsaved parcels. %s", state.error.c_str());
                if (ImGui::Button("Retry save")) state.save();
            }
        }
    }
    return {open, panel.blocks_pointer()};
}

void draw_parcel_viewport(const Viewport& view, bool panel_blocks_pointer) {
    if (!state.active || !state.file) return;
    const auto& io = ImGui::GetIO();
    const bool just_activated = ImGui::GetFrameCount() == state.activated_frame;
    const bool pointer_available =
        viewport_accepts_pointer(*ImGui::GetMainViewport(), panel_blocks_pointer || just_activated);
    std::optional<ImVec2> first_corner;
    if (state.mode == Edit::draw && !state.draft.empty())
        first_corner = view.project(view.camera, state.draft.front());
    bool over_first_corner = pointer_available && first_corner &&
        distance_squared(*first_corner, io.MousePos) <= corner_hit_distance_squared;
    std::optional<Point> ground;
    std::optional<Point> snap;
    std::optional<size_t> hover_corner;
    if (pointer_available) {
        if (state.mode == Edit::select && !state.move && !state.corner_move) {
            if (const auto* selected = state.selection()) hover_corner = corner_at(view, selected->boundary, io.MousePos);
        }
        if (!over_first_corner && (state.mode != Edit::select || state.move || state.corner_move ||
                                   ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
            ground = view.pick(view.camera, io.MousePos);
            if (ground && !view.bounds.contains(*ground)) ground.reset();
            if (state.mode == Edit::draw) {
                snap = snap_to_parcels(view, io.MousePos, ground);
                if (snap && !view.bounds.contains(*snap)) snap.reset();
                // A first corner taken from a neighbor can also be reached by
                // that neighbor's larger capture area.
                if (snap && first_corner && same_point(*snap, state.draft.front())) over_first_corner = true;
            }
        }
        handle_viewport(view, snap ? snap : ground, over_first_corner, hover_corner);
    } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        state.dragging = false;
        state.corner_snapped = false;
    }
    update_corner_move(view, ground);
    update_parcel_move(view.bounds, ground);
    if (pointer_available && (hover_corner || state.corner_move)) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);

    const float sample_spacing = outline_spacing(view.bounds);
    for (const auto& parcel : state.file->parcels.entries) {
        const bool selected = parcel.id == state.selected;
        if (selected && state.mode == Edit::reshape) continue;
        const bool moving = state.move && state.move->id == parcel.id && !state.move->preview.empty();
        const auto* reshaping = selected && state.corner_move ? &*state.corner_move : nullptr;
        const auto& boundary = reshaping ? reshaping->preview : moving ? state.move->preview : parcel.boundary;
        const ImU32 color = moving && !state.move->valid ? invalid_move_color :
            moving && state.move->aligned ? snapped_color :
            selected ? selected_color : saved_outline_color(parcel);
        view.outline(view.camera, boundary, color, true, sample_spacing);
        if (selected) {
            const auto handle = reshaping ? std::optional<size_t>(reshaping->index) : hover_corner;
            draw_corners(view, boundary, color, handle, reshaping && reshaping->snapped);
        }
    }
    if (state.mode != Edit::select) {
        view.outline(view.camera, state.draft, selected_color, state.mode == Edit::reshape, sample_spacing);
        draw_corners(view, state.draft, selected_color, state.corner, state.corner_snapped);
        const auto target = snap ? snap : ground;
        if (state.mode == Edit::draw && target && !over_first_corner) {
            const ImU32 color = snap ? snapped_color : selected_color;
            if (!state.draft.empty())
                view.outline(view.camera, {state.draft.back(), *target},
                             snap ? snapped_color : IM_COL32(255, 217, 125, 135), false, sample_spacing);
            draw_corners(view, Boundary{*target}, color);
        }
        if (state.mode == Edit::draw && first_corner) {
            const char* error = state.draft_error(view.bounds);
            if (!error) {
                auto& draw = *ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
                const auto color = over_first_corner ? snapped_color : selected_color;
                const float thickness = over_first_corner ? 2.5f : 1.5f;
                draw.AddCircle(*first_corner, corner_hit_radius, IM_COL32(19, 24, 20, 255), 20, thickness + 2.0f);
                draw.AddCircle(*first_corner, corner_hit_radius, color, 20, thickness);
                if (over_first_corner) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    view.outline(view.camera, {state.draft.back(), state.draft.front()}, color, false, sample_spacing);
                }
            }
            if (over_first_corner) {
                const char* help = state.draft.size() < 3 ? "Place at least three corners before closing." : error;
                ImGui::SetTooltip("%s", help ? help : "Close parcel");
            }
        }
    }
}

void draw_saved_parcel_outlines(const Viewport& view) {
    if (const auto* parcels = state.saved_parcels()) {
        const float spacing = outline_spacing(view.bounds);
        for (const auto& parcel : parcels->entries)
            view.outline(view.camera, parcel.boundary, saved_outline_color(parcel), true, spacing);
    }
}

}
