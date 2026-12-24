#pragma once

#include "parcels.hpp"

#include <array>
#include <optional>

namespace land_ownership {

// Boundaries must be simple and valid. Shared sides and points have zero area.
bool overlaps_area(const Boundary& first, const Boundary& second);
Boundary work_rectangle(Point center, double width, double depth, double heading);
bool intersects_circle(const Boundary& parcel, Point center, double radius);
std::optional<ParcelId> overlapping_parcel(const Parcels& parcels, const Boundary& boundary, ParcelId ignored = 0);
Boundary translate_boundary(const Boundary& boundary, Point offset);

struct ParcelFootprint {
    struct Triangle {
        std::array<Point, 3> points;
        Bounds bounds;
    };

    Bounds bounds;
    std::vector<Triangle> triangles;
};

// Build once per drag. All positions are offsets from the stored boundary.
class ParcelTranslation {
public:
    ParcelTranslation(const Parcel& moving, const Parcels& parcels);
    Point resolve(Point from, Point desired) const;
    bool overlaps_at(Point offset) const;
    std::optional<Boundary> align_edge(const Boundary& translated, Point direction, Bounds site, bool keep_aligned) const;

private:
    struct Obstacle {
        Boundary boundary;
        ParcelFootprint footprint;
        bool legacy_overlap;
    };

    struct Contact {
        double time;
        Point normal;
    };

    std::optional<Contact> first_contact(Point from, Point delta) const;

    Boundary boundary_;
    ParcelFootprint footprint_;
    std::vector<Obstacle> obstacles_;
};

}
