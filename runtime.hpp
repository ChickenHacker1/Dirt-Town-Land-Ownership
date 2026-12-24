#pragma once

#include "market.hpp"
#include "violations.hpp"

#include <map>
#include <set>

namespace land_ownership {

struct RuntimeStorage {
    std::optional<MarketState> (*read)(uintptr_t site, const Parcel& parcel, uint64_t seed);
    LO_Result (*commit)(uintptr_t site, const Parcel& parcel, uint64_t seed,
                        MarketState before, LO_Action action, double balance);
    bool cash_trading;
    bool round_to_cents = false;
    LO_Result (*write_resale)(uintptr_t site, const Parcel& parcel, uint64_t seed,
                              std::optional<bool> allowed) = nullptr;
    // Zero checks for an existing receipt without charging.
    LO_Result (*job_penalty)(uintptr_t site, int32_t mission, double amount) = nullptr;
};

struct RuntimeSite {
    struct Footprint {
        Boundary rectangle;
        Point center;
        double radius;
        bool contains(Point point) const;
    };
    uintptr_t site = 0;
    uint64_t seed = 0;
    std::filesystem::path filename;
    Bounds bounds{};
    Parcels parcels;
    const RuntimeStorage* storage = nullptr;
    std::string problem;
    std::string market_notice;
    std::set<ParcelId> temporary_ownership;
    std::map<ParcelId, bool> purchases;
    std::map<std::string, std::set<ParcelId>, std::less<>> access_grants;
    std::map<int32_t, std::set<ParcelId>> job_parcels;
    std::map<ParcelId, std::vector<Footprint>> job_terrain;
    std::map<int32_t, std::vector<LO_JobRepair>> job_reports;
    JobSiteChanges job_changes;
    uint64_t job_work_revision = 0;
    bool job_monitoring = false;
    bool job_measurement_failed = false;

    const Parcel* find(ParcelId id) const;
    bool has_access(ParcelId id, bool permanently_owned) const;
    std::optional<MarketState> read(const Parcel& parcel) const;
    MarketOffer quote(const Parcel& parcel, LO_Action action, bool force_resale = false) const;
    LO_Result transact(ParcelId id, LO_Action action, const LO_Quote* confirmed = nullptr, bool force_resale = false);
};

// Native hooks establish this scope on the game thread. Other threads and calls
// outside the current game's update cannot use a stale native site handle.
class RuntimeScope {
public:
    explicit RuntimeScope(RuntimeSite* site);
    ~RuntimeScope();
    RuntimeScope(const RuntimeScope&) = delete;
    RuntimeScope& operator=(const RuntimeScope&) = delete;
private:
    RuntimeSite* previous_;
};

const LO_Api& runtime_api();

}
