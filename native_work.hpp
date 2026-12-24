#pragma once

#include "violations.hpp"

#include <unordered_map>

struct MLApi;

namespace land_ownership {

struct RuntimeSite;

namespace work {

struct Site {
    struct Area {
        const Parcel* parcel;
        Bounds bounds;
        std::optional<uint32_t> checked_at;
        bool denied = false;
        bool job_access = false;
        uint64_t job_work_revision = 0;
    };

    RuntimeSite* land = nullptr;
    WorkPolicy policy = WorkPolicy::allow;
    FineRates rates;
    WorkWindow window;
    std::vector<Area> areas;
    std::unordered_map<uint32_t, std::vector<size_t>> block_areas;
    std::optional<uint32_t> blocked_at;
    std::optional<uint32_t> attempted_fine_at;
    bool measurement_warning = false;

    void prepare(RuntimeSite& current);
    const Area* area(uint32_t tick, uint32_t block, Bounds block_bounds, Point point);
};

class Scope {
public:
    explicit Scope(Site& site);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    Site* previous_;
};

bool install(const MLApi& loader);

}
}
