#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../../../shared-gui/gui.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

namespace ui = framework::gui;
constexpr char status[] = "This parcel is not listed right now.";
constexpr char split[] = "This parcel is not listed ri";
constexpr char beyond_split[] = "This parcel is not listed rig";

float between(const char* shorter, const char* longer) {
    return (ImGui::CalcTextSize(shorter).x + ImGui::CalcTextSize(longer).x) * 0.5f;
}

bool same_layout(const char* prose, const char* lines, float width = 0.0f) {
    auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
    const int first = vertices.Size;
    const auto at = ImGui::GetCursorScreenPos();
    if (width > 0.0f) ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    ImGui::TextWrapped("%s", prose);
    if (width > 0.0f) ImGui::PopTextWrapPos();
    const std::vector<ImDrawVert> wrapped{vertices.begin() + first, vertices.end()};

    const int next = vertices.Size;
    const auto reference = ImGui::GetCursorScreenPos();
    ImGui::TextUnformatted(lines);
    return !wrapped.empty() && std::equal(wrapped.begin(), wrapped.end(), vertices.begin() + next, vertices.end(),
        [&](const ImDrawVert& a, const ImDrawVert& b) {
            return a.uv.x == b.uv.x && a.uv.y == b.uv.y &&
                std::abs((a.pos.x - std::trunc(at.x)) - (b.pos.x - std::trunc(reference.x))) < 0.01f &&
                std::abs((a.pos.y - std::trunc(at.y)) - (b.pos.y - std::trunc(reference.y))) < 0.01f;
        });
}

const char* check_market_card(ui::PaperTypography type) {
    const float width = between(split, beyond_split);
    // This separate ImGui DLL borrows an already-initialized host context and
    // atlas. Before PaperStyle, it must reproduce the exact live break.
    if (ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), status, status + sizeof status - 1, width)
        != status + sizeof split - 1) return "The borrowed font did not reproduce the old mid-word break.";

    ImGui::SetNextWindowPos({40.0f, 40.0f});
    ImGui::SetNextWindowSize({600.0f, 500.0f});
    const ui::PaperWindow window("Wrap fixture", ImGuiWindowFlags_NoSavedSettings, type);
    if (!window) return "The paper wrap fixture window was not visible.";
    const auto padding = ImGui::GetStyle().WindowPadding;
    const ui::PaperCard card("##status_card", {width + 2.0f * padding.x, 360.0f});
    if (!card) return "The narrow status card was not visible.";
    const float inner = ImGui::GetContentRegionAvail().x;
    if (inner < ImGui::CalcTextSize(split).x || inner >= ImGui::CalcTextSize(beyond_split).x)
        return "The status fixture did not have the narrow content width that used to split 'right'.";
    if (ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), status, status + sizeof status - 1, inner)
        != std::strstr(status, " right")) return "The paper style did not initialize the local word boundaries.";
    if (!same_layout(status, "This parcel is not listed\nright now."))
        return "The scaled narrow card did not render 'right' intact on the next line.";
    if (!same_layout("wwwwwwwwwwwwwwwwwww", "wwwwwwww\nwwwwwwww\nwww", between("wwwwwwww", "wwwwwwwww")))
        return "An oversized token did not render as readable line-sized pieces.";
    return nullptr;
}

const char* check_new_site_dialog(ui::PaperTypography type, bool verify) {
    const ui::PaperDialog dialog("##wrap_host", "##wrap_dialog", "New Site wrap fixture", 500.0f, type,
                                 ui::PaperBacking::clipboard);
    if (!dialog) return verify ? "The paper dialog was not visible." : nullptr;
    constexpr char prose[] = "New site ready.\r\nStarter parcels keep their current ownership.";
    const float width = between("Starter parcels keep their cu", "Starter parcels keep their cur");
    if (!verify) {
        // Reserve enough of the auto-sized dialog to compare both rendered samples on the next frame.
        ImGui::Dummy({width, 7.0f * ImGui::GetTextLineHeightWithSpacing()});
        return nullptr;
    }
    return same_layout(prose, "New site ready.\nStarter parcels keep their\ncurrent ownership.", width) ? nullptr :
        "The clipboard dialog did not preserve the explicit line break and wrap 'current' intact.";
}

}

extern "C" __declspec(dllexport) const char* PaperWrapFixture(const MLImGui* frame, int phase) {
    ImGui::SetAllocatorFunctions(frame->alloc, frame->free, frame->user);
    const ui::FrameScope scope(*frame);
    if (!scope) return "The fixture could not borrow the host ImGui frame.";
    const auto type = ui::paper_typography(*frame);
    return phase == 0 ? check_market_card(type) : check_new_site_dialog(type, phase >= 2);
}
