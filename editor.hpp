#pragma once

#include "parcels.hpp"
#include "imgui.h"

#include <optional>

namespace land_ownership {

struct Viewport {
    void* camera;
    Bounds bounds;
    std::optional<Point> (*pick)(void* camera, ImVec2 mouse);
    std::optional<ImVec2> (*project)(void* camera, Point point);
    void (*outline)(void* camera, const Boundary&, ImU32 color, bool closed, float sample_spacing);
};

struct ParcelPanel {
    bool open;
    bool blocks_viewport;
};

void reset_parcel_editor();
void set_parcel_editor_site(const std::filesystem::path& site, const std::filesystem::path& local_root);
bool parcel_tool_active();
void start_parcel_tool();
void stop_parcel_tool();
ParcelPanel draw_parcel_panel(Bounds bounds);
void draw_parcel_viewport(const Viewport& view, bool panel_blocks_pointer);
void draw_saved_parcel_outlines(const Viewport& view);

}
