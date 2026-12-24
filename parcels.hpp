#pragma once

#include "work_settings.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace land_ownership {

struct Point {
    double x;
    double z;
};

struct Bounds {
    Point min;
    Point max;
    bool contains(Point point) const;
};

using Boundary = std::vector<Point>;
using ParcelId = std::int32_t;
inline constexpr size_t max_parcels = 256;
inline constexpr size_t max_corners = 64;

using ParcelValue = std::int64_t;

enum class SaleAvailability { never, occasionally, always };

struct SaleOption {
    SaleAvailability mode;
    const char* token;
    const char* label;
};

inline constexpr std::array sale_options{
    SaleOption{SaleAvailability::never, "never", "Never for sale"},
    SaleOption{SaleAvailability::occasionally, "occasionally", "Occasionally for sale"},
    SaleOption{SaleAvailability::always, "always", "Always for sale"},
};

struct Parcel {
    ParcelId id;
    bool starts_player_owned;
    Boundary boundary;
    std::optional<ParcelValue> value = std::nullopt;
    SaleAvailability sale_availability = SaleAvailability::never;
    std::optional<bool> allow_resale = std::nullopt;

    bool allows_resale(std::optional<bool> runtime_override = {}) const {
        return runtime_override.value_or(allow_resale.value_or(!starts_player_owned));
    }
};

struct Parcels {
    ParcelId next_id = 1;
    std::vector<Parcel> entries;
    WorkPolicy work_policy = WorkPolicy::allow;
    FineRates fine_rates;

    ParcelId add(Boundary boundary);
};

// The closing edge is implicit. Invalid boundaries are never saved.
const char* boundary_error(const Boundary& boundary);
bool contains(const Boundary& boundary, Point point);

struct SiteFile {
    std::filesystem::path sidecar;
    std::string saved_contents;
    Parcels parcels;

    static bool is_local(const std::filesystem::path& native_site, const std::filesystem::path& local_root);
    static SiteFile open(const std::filesystem::path& native_site,
                         const std::filesystem::path& local_root);
    void save();
};

}
