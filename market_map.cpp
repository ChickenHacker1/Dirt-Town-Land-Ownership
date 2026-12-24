#define NOMINMAX
#include "market_map.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace land_ownership {
namespace {

using framework::gui::Rect;
namespace ui = framework::gui;
constexpr ImU32 owned_color = IM_COL32(120, 221, 175, 255);
constexpr ImU32 access_color = IM_COL32(130, 195, 249, 255);
constexpr ImU32 listed_color = IM_COL32(250, 197, 104, 255);
constexpr ImU32 unlisted_color = IM_COL32(190, 206, 215, 230);

bool has_terrain(Bounds bounds) {
    return bounds.max.x > bounds.min.x && bounds.max.z > bounds.min.z;
}

double base_scale(Bounds bounds, Rect canvas) {
    return std::min((canvas.max.x - canvas.min.x - 24.0) / (bounds.max.x - bounds.min.x),
                    (canvas.max.y - canvas.min.y - 24.0) / (bounds.max.z - bounds.min.z));
}

ImVec2 middle(Rect canvas) {
    return {(canvas.min.x + canvas.max.x) * 0.5f, (canvas.min.y + canvas.max.y) * 0.5f};
}

void clamp_center(Point& center, Bounds bounds) {
    center.x = std::clamp(center.x, bounds.min.x, bounds.max.x);
    center.z = std::clamp(center.z, bounds.min.z, bounds.max.z);
}

const char* status_text(LO_Result result) {
    switch (result) {
    case LO_OK: return "";
    case LO_UNAVAILABLE: return "Trading is unavailable for this save.";
    case LO_NOT_FOUND: return "This parcel is unavailable.";
    case LO_ALREADY_OWNED: return "You already own this parcel.";
    case LO_NOT_OWNED: return "You do not own this parcel.";
    case LO_NOT_LISTED: return "This parcel is not listed right now.";
    case LO_NO_VALUE: return "This parcel has no authored value.";
    case LO_INSUFFICIENT_FUNDS: return "Insufficient funds.";
    case LO_ALREADY_SET: return "Its ownership already matches.";
    case LO_BALANCE_RANGE: return "The amount exceeds the supported balance range.";
    case LO_CONFLICT: return "The terms changed. Check the new balance before confirming.";
    case LO_CASH_UNAVAILABLE: return "Cash trades are unavailable. Zero-value trades are supported.";
    case LO_PROFILE_SAVE_FAILED: return "The profile save failed. The trade was canceled.";
    case LO_RESALE_DISABLED: return "Resale is disabled for this parcel.";
    }
    return "The transaction could not be completed.";
}

void money(const char* label, double amount) {
    ImGui::Text("%s  $%.2f", label, amount);
}

void map_key(ImU32 color, const char* label) {
    const float em = ImGui::GetFontSize();
    const auto p = ImGui::GetCursorScreenPos();
    ImGui::Dummy({em, em});
    auto& draw = *ImGui::GetWindowDrawList();
    const float y = p.y + em * 0.48f;
    draw.AddLine({p.x, y}, {p.x + em, y}, ui::paper::outline, 4.0f);
    draw.AddLine({p.x, y}, {p.x + em, y}, color, 2.0f);
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
}

}

void MapView::fit(Bounds bounds) {
    center = {(bounds.min.x + bounds.max.x) * 0.5, (bounds.min.z + bounds.max.z) * 0.5};
    zoom = 1.0f;
}

ImVec2 MapView::project(Point point, Bounds bounds, Rect canvas) const {
    const double scale = base_scale(bounds, canvas) * zoom;
    const auto mid = middle(canvas);
    return {mid.x + static_cast<float>((point.x - center.x) * scale),
            mid.y + static_cast<float>((point.z - center.z) * scale)};
}

Point MapView::unproject(ImVec2 point, Bounds bounds, Rect canvas) const {
    const double scale = base_scale(bounds, canvas) * zoom;
    const auto mid = middle(canvas);
    return {center.x + (point.x - mid.x) / scale, center.z + (point.y - mid.y) / scale};
}

void MapView::pan(ImVec2 delta, Bounds bounds, Rect canvas) {
    const double scale = base_scale(bounds, canvas) * zoom;
    center = {center.x - delta.x / scale, center.z - delta.y / scale};
    clamp_center(center, bounds);
}

void MapView::zoom_at(float wheel, ImVec2 cursor, Bounds bounds, Rect canvas) {
    const Point anchor = unproject(cursor, bounds, canvas);
    zoom = std::clamp(zoom * std::pow(1.25f, wheel), 1.0f, 20.0f);
    if (zoom == 1.0f) {
        fit(bounds);
        return;
    }
    const Point shifted = unproject(cursor, bounds, canvas);
    center = {center.x + (anchor.x - shifted.x), center.z + (anchor.z - shifted.z)};
    clamp_center(center, bounds);
}

void MarketMap::open(const RuntimeSite& site, Height height) {
    visible_ = true;
    panning_ = false;
    selected_ = 0;
    confirmation_.reset();
    notice_.clear();
    view_.fit(site.bounds);
    fallback_height_ = height;
    relief_.clear();
}

void MarketMap::sample_relief(const RuntimeSite& site) {
    const auto height = std::exchange(fallback_height_, nullptr);
    if (!height || !has_terrain(site.bounds)) return;

    constexpr int samples = terrain_cells + 1;
    std::array<float, samples * samples> meters{};
    const auto& bounds = site.bounds;
    float low = std::numeric_limits<float>::infinity();
    float high = -low;
    for (int z = 0; z < samples; ++z) {
        for (int x = 0; x < samples; ++x) {
            const double world_x = bounds.min.x + (bounds.max.x - bounds.min.x) * x / terrain_cells;
            const double world_z = bounds.min.z + (bounds.max.z - bounds.min.z) * z / terrain_cells;
            const float sample = height(site.site, static_cast<float>(world_x), static_cast<float>(world_z), 0.0f);
            if (!std::isfinite(sample)) return;
            meters[z * samples + x] = sample;
            low = std::min(low, sample);
            high = std::max(high, sample);
        }
    }
    const float range = std::max(5.0f, high - low);
    relief_.reserve(terrain_cells * terrain_cells);
    for (int z = 0; z < terrain_cells; ++z) {
        for (int x = 0; x < terrain_cells; ++x) {
            const int i = z * samples + x;
            const float shade = std::clamp((meters[i] - meters[i + 1] + meters[i] - meters[i + samples]) * 0.04f,
                                           -0.24f, 0.24f);
            const float brightness = std::clamp(0.28f + 0.48f * (meters[i] - low) / range + shade, 0.08f, 0.85f);
            relief_.push_back(IM_COL32(static_cast<int>(45 + brightness * 88),
                                       static_cast<int>(56 + brightness * 108),
                                       static_cast<int>(51 + brightness * 86), 255));
        }
    }
}

void MarketMap::draw_map(const RuntimeSite& site, ImVec2 size, const StockMap* stock) {
    if (size.x <= 32.0f || size.y <= 32.0f) return;
    const auto origin = ImGui::GetCursorScreenPos();
    const Rect canvas{origin, {origin.x + size.x, origin.y + size.y}};
    const auto& io = ImGui::GetIO();
    const bool clicked = ImGui::InvisibleButton("##parcel_map_canvas", size);
    if (ImGui::IsItemActivated()) panning_ = false;
    if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f) view_.zoom_at(io.MouseWheel, io.MousePos, site.bounds, canvas);
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        view_.pan(io.MouseDelta, site.bounds, canvas);
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        panning_ = true;
    }
    if (clicked && !panning_) {
        const auto world = view_.unproject(io.MousePos, site.bounds, canvas);
        const Parcel* selected = nullptr;
        for (const auto& parcel : site.parcels.entries) {
            if ((!selected || parcel.id < selected->id) && contains(parcel.boundary, world)) selected = &parcel;
        }
        selected_ = selected ? selected->id : 0;
        confirmation_.reset();
        notice_.clear();
    }
    auto& draw = *ImGui::GetWindowDrawList();
    const auto& bounds = site.bounds;
    const auto screen = [&](Point p) { return view_.project(p, bounds, canvas); };
    draw.PushClipRect(canvas.min, canvas.max, true);
    draw.AddRectFilled(canvas.min, canvas.max, ui::paper::inset);
    if (stock) {
        const auto min = screen(stock->world.min);
        const auto max = screen(stock->world.max);
        if (stock->paint) stock->paint(draw, site.site, *stock, min, max);
        else draw.AddImage(stock->texture, min, max);
    } else {
        sample_relief(site);
        const auto first = screen(bounds.min);
        const auto last = screen(bounds.max);
        draw.AddRectFilled(first, last, IM_COL32(64, 80, 73, 255));
        if (!relief_.empty()) {
            const float dx = (last.x - first.x) / terrain_cells;
            const float dy = (last.y - first.y) / terrain_cells;
            for (int z = 0; z < terrain_cells; ++z) {
                const float y = first.y + z * dy;
                if (y > canvas.max.y || y + dy < canvas.min.y) continue;
                for (int x = 0; x < terrain_cells; ++x) {
                    const float left = first.x + x * dx;
                    if (left > canvas.max.x || left + dx < canvas.min.x) continue;
                    draw.AddRectFilled({left, y}, {left + dx + 0.5f, y + dy + 0.5f}, relief_[z * terrain_cells + x]);
                }
            }
        }
        draw.AddRect(first, last, IM_COL32(156, 174, 163, 255));
    }
    const auto paint = [&](const Parcel& parcel) {
        const auto status = site.read(parcel);
        const bool selected = parcel.id == selected_;
        const ImU32 stroke = status && status->owned ? owned_color :
            status && site.has_access(parcel.id, status->owned) ? access_color :
            status && parcel.value && listed(parcel, *status, site.seed) ? listed_color : unlisted_color;
        std::array<ImVec2, max_corners> points;
        for (size_t i = 0; i < parcel.boundary.size(); ++i) points[i] = screen(parcel.boundary[i]);
        const int count = static_cast<int>(parcel.boundary.size());
        if (selected) draw.AddPolyline(points.data(), count, IM_COL32(248, 249, 239, 255), 5.0f, ImDrawFlags_Closed);
        draw.AddPolyline(points.data(), count, stroke, selected ? 2.5f : 1.8f, ImDrawFlags_Closed);
    };
    for (const auto& parcel : site.parcels.entries) {
        if (parcel.id != selected_) paint(parcel);
    }
    if (const auto* selected = site.find(selected_)) paint(*selected);
    for (const auto& [mission, patches] : site.job_reports) {
        for (const auto& patch : patches) {
            const auto a = screen({patch.min.x, patch.min.z});
            const auto b = screen({patch.max.x, patch.max.z});
            const ImVec2 first{(std::min)(a.x, b.x), (std::min)(a.y, b.y)};
            const ImVec2 last{(std::max)((std::max)(a.x, b.x), first.x + 4.f),
                              (std::max)((std::max)(a.y, b.y), first.y + 4.f)};
            draw.AddRectFilled(first, last, IM_COL32(238, 111, 57, 110));
            draw.AddRect(first, last, IM_COL32(255, 190, 121, 255), 0.f, 2.f, ImDrawFlags_None);
        }
    }
    draw.AddRect(canvas.min, canvas.max, ui::paper::rule);
    draw.PopClipRect();
}

void MarketMap::draw_details(RuntimeSite& site) {
    const auto* parcel = site.find(selected_);
    if (!site.problem.empty()) ImGui::TextWrapped("%s", site.problem.c_str());
    if (!site.market_notice.empty()) ImGui::TextWrapped("%s", site.market_notice.c_str());
    if (!parcel) {
        ImGui::TextWrapped("%s", site.parcels.entries.empty() ? "This site has no authored parcels." :
                                                           "Select an outline on the map.");
        return;
    }
    ImGui::Text("Parcel %d", parcel->id);
    ui::paper_rule();
    if (parcel->value) ImGui::Text("Value  $%lld", static_cast<long long>(*parcel->value));
    else ImGui::TextUnformatted("Value  Unset");
    const auto mode = std::find_if(sale_options.begin(), sale_options.end(),
        [parcel](const SaleOption& choice) { return choice.mode == parcel->sale_availability; });
    ImGui::TextWrapped("Policy  %s", mode->label);
    const auto status = site.read(*parcel);
    if (!status) {
        ImGui::TextUnformatted("Ownership unavailable");
        return;
    }
    ImGui::TextUnformatted(status->owned ? "Owned by you" : "Unowned");
    ImGui::TextUnformatted(site.has_access(parcel->id, status->owned) ? "Access granted" : "Access denied");
    for (const auto& [mission, patches] : site.job_reports) {
        if (std::any_of(patches.begin(), patches.end(), [parcel](const auto& patch) { return patch.parcel == parcel->id; })) {
            ImGui::TextWrapped("Orange highlights show repairs from the last job inspection.");
            break;
        }
    }
    if (!status->owned)
        ImGui::TextUnformatted(listed(*parcel, *status, site.seed) ? "Listed now" : "Unlisted");
    const LO_Action action = status->owned ? LO_SELL : LO_BUY;
    const auto offer = site.quote(*parcel, action);
    if (std::isfinite(status->balance)) money("Balance", status->balance);
    if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
    if (offer.result == LO_RESALE_DISABLED) confirmation_.reset();
    if (confirmation_) {
        bool confirmed = false;
        bool cancelled = false;
        const ui::PaperCard review("##trade_review", {0.0f, 0.0f}, ImGuiChildFlags_AutoResizeY);
        if (review) {
            money("Balance after", confirmation_->resulting_balance);
            if (action_ == LO_SELL) ImGui::TextWrapped("The parcel returns to its configured sale policy.");
            const auto* label = action_ == LO_BUY ? "Confirm purchase" : "Confirm sale";
            const auto& style = ImGui::GetStyle();
            const float buttons = ImGui::CalcTextSize(label).x + ImGui::CalcTextSize("Cancel").x +
                                  4.0f * style.FramePadding.x + style.ItemSpacing.x;
            const bool same_line = buttons <= ImGui::GetContentRegionAvail().x;
            confirmed = ui::paper_button(label, {}, ui::PaperAction::primary);
            if (same_line) ImGui::SameLine();
            cancelled = ui::paper_button("Cancel");
        }
        if (confirmed) {
            const auto outcome = site.transact(parcel->id, action_, &*confirmation_);
            notice_ = outcome == LO_OK ? (action_ == LO_BUY ? "Parcel purchased." : "Parcel sold.") : status_text(outcome);
        }
        if (confirmed || cancelled) confirmation_.reset();
    } else if (offer.result == LO_OK) {
        if (ui::paper_button(action == LO_BUY ? "Buy parcel" : "Sell parcel")) {
            action_ = action;
            confirmation_ = offer.quote;
            notice_.clear();
        }
    } else {
        ImGui::TextWrapped("%s", status_text(offer.result));
    }
}

void MarketMap::draw(RuntimeSite& site, const StockMap* stock, ui::PaperTypography type) {
    if (!visible_) return;
    const auto& viewport = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({viewport.WorkPos.x + 8.0f, viewport.WorkPos.y + 8.0f});
    ImGui::SetNextWindowSize({viewport.WorkSize.x - 16.0f, viewport.WorkSize.y - 16.0f});
    constexpr auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                           ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollWithMouse;
    const ui::PaperWindow window("Parcels###land_ownership_market", flags, type);
    if (window) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        const bool leave = ui::paper_button("Back") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ui::paper_heading("Parcels", type);
        if (has_terrain(site.bounds)) {
            ImGui::SameLine();
            if (ui::paper_button("Fit map")) view_.fit(site.bounds);
        }
        if (leave) close();
        ui::paper_rule();
        if (has_terrain(site.bounds)) {
            ImGui::TextUnformatted("Drag to pan. Scroll to zoom.");
            const auto room = ImGui::GetContentRegionAvail();
            const float card = std::clamp(room.x * 0.26f, 200.0f, 340.0f);
            if (room.x > card + 48.0f && room.y > 40.0f) {
                draw_map(site, {room.x - card - ImGui::GetStyle().ItemSpacing.x, room.y}, stock);
                ImGui::SameLine();
                const ui::PaperCard details("##parcel_details", {card, room.y});
                if (details) {
                    ui::paper_heading("Parcel details", type, 1.12f);
                    draw_details(site);
                    ui::paper_rule();
                    map_key(owned_color, "Owned");
                    if (!site.access_grants.empty() || !site.temporary_ownership.empty())
                        map_key(access_color, "Access granted");
                    map_key(listed_color, "Listed with a value");
                    map_key(unlisted_color, "Other parcels");
                }
            }
        } else {
            ImGui::TextWrapped("%s", site.problem.empty() ? "The current site map could not be read." : site.problem.c_str());
        }
    }
}

}
