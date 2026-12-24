#pragma once

#include "runtime.hpp"
#include "../../shared-gui/gui.hpp"

namespace land_ownership {

struct MapView {
    Point center{};
    float zoom = 1.0f;

    void fit(Bounds bounds);
    ImVec2 project(Point point, Bounds bounds, framework::gui::Rect canvas) const;
    Point unproject(ImVec2 point, Bounds bounds, framework::gui::Rect canvas) const;
    void pan(ImVec2 delta, Bounds bounds, framework::gui::Rect canvas);
    void zoom_at(float wheel, ImVec2 cursor, Bounds bounds, framework::gui::Rect canvas);
};

// Borrowed for a single pause callback. The game owns the texture and markers.
struct StockMap {
    Bounds world;
    ImTextureID texture;
    uintptr_t cache;
    uintptr_t markers;
    void (*paint)(ImDrawList&, uintptr_t site, const StockMap&, ImVec2 min, ImVec2 max);
};

class MarketMap {
public:
    using Height = float (*)(uintptr_t site, float x, float z, float fallback);

    void open(const RuntimeSite& site, Height height);
    void draw(RuntimeSite& site, const StockMap* stock, framework::gui::PaperTypography type = {});
    void close() { visible_ = false; }
    bool visible() const { return visible_; }

private:
    void sample_relief(const RuntimeSite& site);
    void draw_map(const RuntimeSite& site, ImVec2 size, const StockMap* stock);
    void draw_details(RuntimeSite& site);

    static constexpr int terrain_cells = 64;
    bool visible_ = false;
    bool panning_ = false;
    MapView view_;
    ParcelId selected_ = 0;
    std::optional<LO_Quote> confirmation_;
    LO_Action action_ = LO_BUY;
    std::string notice_;
    Height fallback_height_ = nullptr;
    std::vector<ImU32> relief_;
};

}
