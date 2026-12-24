#pragma once

#include "parcels.hpp"
#include "package/land_ownership/land_ownership_api.h"

#include <map>
#include <set>
#include <string_view>

namespace land_ownership {

inline constexpr uint32_t fine_window_ticks = 5 * 60 * 60;
inline constexpr std::string_view work_record_prefix = "land_ownership:work1:";
inline constexpr std::string_view job_record_namespace = "land_job_sites:";
inline constexpr std::string_view job_repair_prefix = "land_job_sites:repair1:";

struct WorkWindow {
    struct Change { ParcelId parcel; double volume; };

    std::string id;
    uint32_t started = 0;
    std::map<uint32_t, Change> cells;

    void record(uint32_t tick, uint32_t cell, ParcelId parcel, double volume, bool denied);
    bool due(uint32_t tick) const;
    double assess(const FineRates& rates) const;
    std::vector<std::string> save(uint64_t site_key) const;
    void restore(uint64_t site_key, std::string_view row);
};

struct JobSiteChanges {
    struct Change {
        ParcelId parcel;
        uint32_t block;
        Point center;
        double size;
        double depth;
    };
    std::map<uint32_t, Change> cells;

    void record(uint32_t cell, Change edit);
    std::vector<LO_JobRepair> inspect(const std::set<ParcelId>& parcels) const;
    std::vector<std::string> save(uint64_t site_key) const;
    void restore(uint64_t site_key, std::string_view row);
};

inline constexpr double job_volume_tolerance = 1.0;
int64_t legacy_job_penalty(const LO_JobRepair* repairs, uint32_t count, double volume_allowance, void* user);

}
