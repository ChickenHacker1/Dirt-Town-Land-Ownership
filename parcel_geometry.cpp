#include "parcel_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace land_ownership {
namespace {

// Spatial tolerance in native meters, for rounding at a shared line.
constexpr double contact_epsilon = 1e-8;
constexpr double edge_snap_distance = 0.4;
constexpr double facing_angle_cosine = 0.965925826; // 15 degrees
constexpr double max_corner_adjustment = 4.0;
using Triangle = ParcelFootprint::Triangle;

Point add(Point a, Point b) { return {a.x + b.x, a.z + b.z}; }
Point subtract(Point a, Point b) { return {a.x - b.x, a.z - b.z}; }
Point scale(Point v, double s) { return {v.x * s, v.z * s}; }
double dot(Point a, Point b) { return a.x * b.x + a.z * b.z; }
double cross(Point a, Point b) { return a.x * b.z - a.z * b.x; }
double length(Point v) { return std::hypot(v.x, v.z); }

double turn(Point a, Point b, Point c) {
    return cross(subtract(b, a), subtract(c, a));
}

template<class Points>
Bounds bounds_of(const Points& points) {
    Bounds bounds{points.front(), points.front()};
    for (const Point p : points) {
        bounds.min.x = std::min(bounds.min.x, p.x);
        bounds.min.z = std::min(bounds.min.z, p.z);
        bounds.max.x = std::max(bounds.max.x, p.x);
        bounds.max.z = std::max(bounds.max.z, p.z);
    }
    return bounds;
}

bool boxes_overlap(Bounds a, Bounds b) {
    return a.min.x < b.max.x && a.max.x > b.min.x && a.min.z < b.max.z && a.max.z > b.min.z;
}

Bounds swept_bounds(Bounds bounds, Point from, Point delta) {
    const Point to = add(from, delta);
    return {{bounds.min.x + std::min(from.x, to.x), bounds.min.z + std::min(from.z, to.z)},
            {bounds.max.x + std::max(from.x, to.x), bounds.max.z + std::max(from.z, to.z)}};
}

double winding(const Boundary& boundary) {
    double area = 0.0;
    for (size_t i = 1; i + 1 < boundary.size(); ++i)
        area += turn(boundary.front(), boundary[i], boundary[i + 1]);
    return area > 0 ? 1.0 : -1.0;
}

bool in_triangle(const std::array<Point, 3>& triangle, Point point) {
    for (size_t i = 0; i < triangle.size(); ++i) {
        const Point a = triangle[i];
        const Point b = triangle[(i + 1) % triangle.size()];
        if (turn(a, b, point) < -contact_epsilon * length(subtract(b, a))) return false;
    }
    return true;
}

ParcelFootprint footprint(const Boundary& boundary) {
    ParcelFootprint result{bounds_of(boundary), {}};
    result.triangles.reserve(boundary.size() - 2);
    std::vector<size_t> corners(boundary.size());
    std::iota(corners.begin(), corners.end(), 0);
    if (winding(boundary) < 0) std::reverse(corners.begin(), corners.end());

    // Ear clipping keeps the actual concave footprint. Collinear authoring
    // points stay in the boundary and are omitted only from the triangles.
    while (corners.size() > 3) {
        bool clipped = false;
        for (size_t i = 0; i < corners.size(); ++i) {
            const auto a = corners[(i + corners.size() - 1) % corners.size()];
            const auto b = corners[i];
            const auto c = corners[(i + 1) % corners.size()];
            const std::array<Point, 3> triangle{boundary[a], boundary[b], boundary[c]};
            const double curve = turn(triangle[0], triangle[1], triangle[2]);
            const double tolerance = contact_epsilon * length(subtract(triangle[2], triangle[0]));
            if (curve < -tolerance) continue;
            const bool flat = std::abs(curve) <= tolerance &&
                dot(subtract(triangle[1], triangle[0]), subtract(triangle[1], triangle[2])) <= 0.0;
            if (!flat) {
                if (curve <= 0.0 || std::any_of(corners.begin(), corners.end(), [&](size_t point) {
                    return point != a && point != b && point != c && in_triangle(triangle, boundary[point]);
                })) continue;
                result.triangles.push_back({triangle, bounds_of(triangle)});
            }
            corners.erase(corners.begin() + i);
            clipped = true;
            break;
        }
        if (!clipped) throw std::runtime_error("Could not check collisions for this parcel boundary.");
    }
    const std::array<Point, 3> last{boundary[corners[0]], boundary[corners[1]], boundary[corners[2]]};
    if (turn(last[0], last[1], last[2]) > 0) result.triangles.push_back({last, bounds_of(last)});
    return result;
}

struct Interval { double min; double max; };

Interval project(const Triangle& triangle, Point origin, Point axis) {
    const double first = dot(subtract(triangle.points[0], origin), axis);
    const double second = dot(subtract(triangle.points[1], origin), axis);
    const double third = dot(subtract(triangle.points[2], origin), axis);
    return {std::min({first, second, third}), std::max({first, second, third})};
}

struct TriangleContact {
    double time;
    Point normal;
};

std::optional<TriangleContact> sweep_triangles(const Triangle& moving, const Triangle& fixed,
                                               Point from, Point delta) {
    const Point origin = moving.points[0];
    double enter = 0.0;
    double exit = 1.0;
    double exact_enter = -std::numeric_limits<double>::infinity();
    Point normal{};
    for (const auto* triangle : {&moving, &fixed}) {
        for (size_t i = 0; i < triangle->points.size(); ++i) {
            const Point edge = subtract(triangle->points[(i + 1) % triangle->points.size()], triangle->points[i]);
            const Point axis = scale({-edge.z, edge.x}, 1.0 / length(edge));
            const auto a = project(moving, origin, axis);
            const auto b = project(fixed, origin, axis);
            const double start = dot(from, axis);
            const double speed = dot(delta, axis);
            const double low = b.min - a.max;
            const double high = b.max - a.min;
            if (std::abs(speed) <= contact_epsilon) {
                if (start <= low + contact_epsilon || start >= high - contact_epsilon) return std::nullopt;
                continue;
            }

            const double t0 = (low - start) / speed;
            const double t1 = (high - start) / speed;
            const double near = std::min(t0, t1);
            const double tolerance_time = contact_epsilon / std::abs(speed);
            enter = std::max(enter, near + tolerance_time);
            exit = std::min(exit, std::max(t0, t1) - tolerance_time);
            if (enter >= exit) return std::nullopt;
            if (near > exact_enter) {
                exact_enter = near;
                normal = scale(axis, speed > 0.0 ? -1.0 : 1.0);
            }
        }
    }
    // Use strict interior intervals to detect a collision, then stop at the
    // actual contact plane so parallel edges can share their line.
    return TriangleContact{std::max(exact_enter, 0.0), normal};
}

bool overlaps(const ParcelFootprint& a, const ParcelFootprint& b, Point offset = {}) {
    if (!boxes_overlap(swept_bounds(a.bounds, offset, {}), b.bounds)) return false;
    for (const auto& left : a.triangles) {
        const auto box = swept_bounds(left.bounds, offset, {});
        for (const auto& right : b.triangles) {
            if (boxes_overlap(box, right.bounds) && sweep_triangles(left, right, offset, {})) return true;
        }
    }
    return false;
}

}

bool overlaps_area(const Boundary& first, const Boundary& second) {
    if (first.size() < 3 || second.size() < 3) return false;
    return boxes_overlap(bounds_of(first), bounds_of(second)) && overlaps(footprint(first), footprint(second));
}

Boundary work_rectangle(Point center, double width, double depth, double heading) {
    const auto cosine = std::cos(heading);
    const auto sine = std::sin(heading);
    const double x = width * 0.5;
    const double z = depth * 0.5;
    Boundary corners{{-x, -z}, {x, -z}, {x, z}, {-x, z}};
    for (auto& point : corners)
        point = {center.x + cosine * point.x + sine * point.z, center.z - sine * point.x + cosine * point.z};
    return corners;
}

bool intersects_circle(const Boundary& parcel, Point center, double radius) {
    if (contains(parcel, center)) return true;
    if (radius <= 0.0 || parcel.empty()) return false;
    const double radius_squared = radius * radius;
    for (size_t i = 0; i < parcel.size(); ++i) {
        const Point offset = subtract(center, parcel[i]);
        const Point edge = subtract(parcel[(i + 1) % parcel.size()], parcel[i]);
        const double edge_squared = dot(edge, edge);
        if (edge_squared == 0.0) continue;
        const auto nearest = subtract(offset, scale(edge, std::clamp(dot(offset, edge) / edge_squared, 0.0, 1.0)));
        if (dot(nearest, nearest) < radius_squared) return true;
    }
    return false;
}

std::optional<ParcelId> overlapping_parcel(const Parcels& parcels, const Boundary& boundary, ParcelId ignored) {
    if (boundary.size() < 3) return std::nullopt;
    const Bounds bounds = bounds_of(boundary);
    std::optional<ParcelFootprint> candidate;
    for (const auto& parcel : parcels.entries) {
        if (parcel.id == ignored || !boxes_overlap(bounds, bounds_of(parcel.boundary))) continue;
        if (!candidate) candidate = footprint(boundary);
        if (overlaps(*candidate, footprint(parcel.boundary))) return parcel.id;
    }
    return std::nullopt;
}

Boundary translate_boundary(const Boundary& boundary, Point offset) {
    Boundary translated;
    translated.reserve(boundary.size());
    for (const Point corner : boundary) translated.push_back(add(corner, offset));
    return translated;
}

ParcelTranslation::ParcelTranslation(const Parcel& moving, const Parcels& parcels)
    : boundary_(moving.boundary), footprint_(footprint(moving.boundary)) {
    obstacles_.reserve(parcels.entries.size());
    for (const auto& parcel : parcels.entries) {
        if (parcel.id == moving.id) continue;
        auto obstacle = footprint(parcel.boundary);
        const bool legacy_overlap = overlaps(footprint_, obstacle);
        obstacles_.push_back({parcel.boundary, std::move(obstacle), legacy_overlap});
    }
}

bool ParcelTranslation::overlaps_at(Point offset) const {
    return std::any_of(obstacles_.begin(), obstacles_.end(), [&](const Obstacle& obstacle) {
        return overlaps(footprint_, obstacle.footprint, offset);
    });
}

std::optional<ParcelTranslation::Contact> ParcelTranslation::first_contact(Point from, Point delta) const {
    const Bounds path = swept_bounds(footprint_.bounds, from, delta);
    std::optional<Contact> first;
    for (const auto& obstacle : obstacles_) {
        if (!boxes_overlap(path, obstacle.footprint.bounds)) continue;
        // Let the author leave a legacy overlap. Once clear, that neighbor
        // becomes a normal obstacle again. The save still checks every pair.
        if (obstacle.legacy_overlap && overlaps(footprint_, obstacle.footprint, from)) continue;
        for (const auto& moving : footprint_.triangles) {
            const Bounds triangle_path = swept_bounds(moving.bounds, from, delta);
            if (!boxes_overlap(triangle_path, obstacle.footprint.bounds)) continue;
            for (const auto& fixed : obstacle.footprint.triangles) {
                if (!boxes_overlap(triangle_path, fixed.bounds)) continue;
                const auto hit = sweep_triangles(moving, fixed, from, delta);
                if (!hit) continue;
                if (!first || hit->time < first->time)
                    first = Contact{hit->time, hit->normal};
            }
        }
    }
    return first;
}

std::optional<Boundary> ParcelTranslation::align_edge(const Boundary& translated, Point direction,
                                                     Bounds site, bool keep_aligned) const {
    auto nearby = bounds_of(translated);
    nearby.min = subtract(nearby.min, {edge_snap_distance, edge_snap_distance});
    nearby.max = add(nearby.max, {edge_snap_distance, edge_snap_distance});
    double least_adjustment = std::numeric_limits<double>::infinity();
    std::optional<Boundary> best;
    const double moving_winding = winding(boundary_);
    for (const auto& obstacle : obstacles_) {
        if (!boxes_overlap(nearby, obstacle.footprint.bounds)) continue;
        const double fixed_winding = winding(obstacle.boundary);
        for (size_t i = 0; i < obstacle.boundary.size(); ++i) {
            const Point a = obstacle.boundary[i];
            const Point edge = subtract(obstacle.boundary[(i + 1) % obstacle.boundary.size()], a);
            const double side_length = length(edge);
            const Point tangent = scale(edge, 1.0 / side_length);
            const Point outward = scale({tangent.z, -tangent.x}, fixed_winding);
            const double approach = dot(direction, outward);
            if (approach > contact_epsilon || (!keep_aligned && approach >= -contact_epsilon)) continue;
            for (size_t j = 0; j < translated.size(); ++j) {
                const size_t next = (j + 1) % translated.size();
                const Point start = subtract(translated[j], a);
                const Point end = subtract(translated[next], a);
                const Point moving_edge = subtract(end, start);
                const double moving_length = length(moving_edge);
                if (dot(moving_edge, tangent) * moving_winding * fixed_winding >
                    -facing_angle_cosine * moving_length) continue;
                const double gap0 = dot(start, outward);
                const double gap1 = dot(end, outward);
                const double closest = std::min(gap0, gap1);
                const double farthest = std::max(gap0, gap1);
                const double shared_scale = std::min(side_length, moving_length);
                if (closest < -contact_epsilon || closest > edge_snap_distance ||
                    farthest > std::min(max_corner_adjustment, shared_scale * 0.2)) continue;
                const double adjustment = std::abs(gap0) + std::abs(gap1);
                if (adjustment <= contact_epsilon || adjustment >= least_adjustment) continue;
                const double s0 = dot(start, tangent);
                const double s1 = dot(end, tangent);
                if (std::min(side_length, std::max(s0, s1)) - std::max(0.0, std::min(s0, s1)) <=
                    std::min(0.25, shared_scale * 0.1))
                    continue;

                // Keep the rigid offset and project just the facing corners
                // onto the stationary line. Reject any unsafe deformation.
                Boundary candidate = translated;
                candidate[j] = add(a, scale(edge, s0 / side_length));
                candidate[next] = add(a, scale(edge, s1 / side_length));
                if (!site.contains(candidate[j]) || !site.contains(candidate[next]) || boundary_error(candidate)) continue;
                const auto shaped = footprint(candidate);
                if (std::any_of(obstacles_.begin(), obstacles_.end(), [&](const Obstacle& other) {
                    return overlaps(shaped, other.footprint);
                })) continue;
                least_adjustment = adjustment;
                best = std::move(candidate);
            }
        }
    }
    return best;
}

Point ParcelTranslation::resolve(Point from, Point desired) const {
    const Point direction = subtract(desired, from);
    Point offset = from;
    Point remaining = direction;
    // Each contact removes motion into a surface. Limit the work at tight
    // corners and leave the parcel at its last safe contact in that frame.
    for (int step = 0; step < 4 && length(remaining) > contact_epsilon; ++step) {
        const auto contact = first_contact(offset, remaining);
        if (!contact) {
            offset = add(offset, remaining);
            break;
        }
        offset = add(offset, scale(remaining, contact->time));
        remaining = scale(remaining, 1.0 - contact->time);
        const double inward = dot(remaining, contact->normal);
        if (inward >= -contact_epsilon) break;
        remaining = subtract(remaining, scale(contact->normal, inward));
    }
    if (overlaps_at(offset)) return overlaps_at(from) ? offset : from;
    return offset;
}

}
