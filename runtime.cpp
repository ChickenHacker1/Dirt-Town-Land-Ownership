#include "runtime.hpp"
#include "parcel_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>

namespace land_ownership {
namespace {

struct Subscription {
    uint64_t id = 0;
    LO_OwnershipListener listener = nullptr;
    void* user = nullptr;
};

thread_local RuntimeSite* current_site;
thread_local bool notifying;
std::mutex subscriptions_mutex;
std::array<Subscription, 64> subscriptions;
uint64_t next_subscription = 1;

class NotifyScope {
public:
    NotifyScope() { notifying = true; }
    ~NotifyScope() { notifying = false; }
};

void publish(const LO_OwnershipChange& event) {
    std::array<Subscription, subscriptions.size()> snapshot;
    {
        const std::lock_guard lock(subscriptions_mutex);
        snapshot = subscriptions;
    }
    const NotifyScope notification;
    for (const auto& entry : snapshot) {
        if (!entry.id) continue;
        {
            const std::lock_guard lock(subscriptions_mutex);
            if (std::none_of(subscriptions.begin(), subscriptions.end(),
                             [&entry](const Subscription& active) { return active.id == entry.id; })) continue;
        }
        entry.listener(&event, entry.user);
    }
}

RuntimeSite* current(uintptr_t site) {
    return current_site && current_site->site == site && current_site->storage ? current_site : nullptr;
}

MarketOffer quote_for(const RuntimeSite& site, const Parcel& parcel, MarketState before, LO_Action action,
                      bool force_resale) {
    auto offer = market_offer(parcel, before, site.seed, action, force_resale);
    if ((action == LO_BUY || action == LO_SELL) && parcel.value.value_or(0) != 0 &&
        !site.storage->cash_trading && (offer.result == LO_OK || offer.result == LO_INSUFFICIENT_FUNDS))
        offer.result = LO_CASH_UNAVAILABLE;
    if (offer.result == LO_OK && site.storage->round_to_cents &&
        offer.quote.resulting_balance != offer.quote.current_balance &&
        std::abs(offer.quote.resulting_balance) < 1.0e12)
        offer.quote.resulting_balance = std::round(offer.quote.resulting_balance * 100.0) / 100.0;
    return offer;
}

void visit_parcel_row(const Parcel& parcel, bool owned, bool offered, LO_ParcelVisitor visit, void* user) {
    std::array<LO_Point, max_corners> boundary;
    std::transform(parcel.boundary.begin(), parcel.boundary.end(), boundary.begin(),
                   [](Point p) { return LO_Point{p.x, p.z}; });
    const LO_Parcel row{parcel.id, parcel.starts_player_owned, owned, parcel.value.has_value(),
                        offered, static_cast<LO_SaleAvailability>(parcel.sale_availability),
                        parcel.value.value_or(0), boundary.data(), static_cast<uint32_t>(parcel.boundary.size())};
    visit(&row, user);
}

LO_Result visit_parcel(const RuntimeSite& site, const Parcel& parcel, LO_ParcelVisitor visit, void* user) {
    const auto status = site.read(parcel);
    if (!status) return LO_UNAVAILABLE;
    visit_parcel_row(parcel, status->owned, listed(parcel, *status, site.seed), visit, user);
    return LO_OK;
}

LO_Result enumerate(uintptr_t address, LO_ParcelVisitor visit, void* user) {
    const auto* site = current(address);
    if (!site || !visit) return LO_UNAVAILABLE;
    for (const auto& parcel : site->parcels.entries) {
        const auto result = visit_parcel(*site, parcel, visit, user);
        if (result != LO_OK) return result;
    }
    return LO_OK;
}

LO_Result find_by_id(uintptr_t address, int32_t id, LO_ParcelVisitor visit, void* user) {
    const auto* site = current(address);
    if (!site || !visit) return LO_UNAVAILABLE;
    const auto* parcel = site->find(id);
    return parcel ? visit_parcel(*site, *parcel, visit, user) : LO_NOT_FOUND;
}

LO_Result find_at(uintptr_t address, LO_Point point, LO_ParcelVisitor visit, void* user) {
    const auto* site = current(address);
    if (!site || !visit) return LO_UNAVAILABLE;
    if (!std::isfinite(point.x) || !std::isfinite(point.z)) return LO_NOT_FOUND;
    const Parcel* best = nullptr;
    for (const auto& parcel : site->parcels.entries) {
        if ((!best || parcel.id < best->id) && contains(parcel.boundary, {point.x, point.z})) best = &parcel;
    }
    return best ? visit_parcel(*site, *best, visit, user) : LO_NOT_FOUND;
}

LO_Result quote_action(uintptr_t address, int32_t id, LO_Action action, LO_Quote* result, bool force_resale) {
    const auto* site = current(address);
    if (!site || !result) return LO_UNAVAILABLE;
    const auto* parcel = site->find(id);
    if (!parcel) return LO_NOT_FOUND;
    const auto offer = site->quote(*parcel, action, force_resale);
    if (offer.result == LO_OK) *result = offer.quote;
    return offer.result;
}

LO_Result quote(uintptr_t address, int32_t id, LO_Action action, LO_Quote* result) {
    return quote_action(address, id, action, result, false);
}

LO_Result quote_sale(uintptr_t address, int32_t id, LO_SaleFlags flags, LO_Quote* result) {
    if (flags & ~LO_SALE_FORCE_RESALE) return LO_INVALID_FLAGS;
    return quote_action(address, id, LO_SELL, result, (flags & LO_SALE_FORCE_RESALE) != 0);
}

LO_Result buy(uintptr_t address, int32_t id) {
    auto* site = current(address);
    return site ? site->transact(id, LO_BUY) : LO_UNAVAILABLE;
}

LO_Result sell_with_flags(uintptr_t address, int32_t id, LO_SaleFlags flags) {
    if (flags & ~LO_SALE_FORCE_RESALE) return LO_INVALID_FLAGS;
    auto* site = current(address);
    return site ? site->transact(id, LO_SELL, nullptr, (flags & LO_SALE_FORCE_RESALE) != 0) : LO_UNAVAILABLE;
}

LO_Result sell(uintptr_t address, int32_t id) {
    return sell_with_flags(address, id, 0);
}

LO_Result set_owned(uintptr_t address, int32_t id, uint8_t owned) {
    auto* site = current(address);
    return site && owned <= 1 ? site->transact(id, owned ? LO_GRANT : LO_REVOKE) : LO_UNAVAILABLE;
}

LO_Result get_resale_permission(uintptr_t address, int32_t id, LO_ResalePermission* permission) {
    if (!permission) return LO_INVALID_ARGUMENT;
    const auto* site = current(address);
    if (!site) return LO_UNAVAILABLE;
    const auto* parcel = site->find(id);
    if (!parcel) return LO_NOT_FOUND;
    const auto status = site->read(*parcel);
    if (!status) return LO_UNAVAILABLE;
    *permission = {parcel->allows_resale(status->resale_override), status->resale_override.has_value()};
    return LO_OK;
}

LO_Result change_resale_permission(uintptr_t address, int32_t id, std::optional<bool> allowed) {
    const auto* site = current(address);
    if (!site || notifying) return LO_UNAVAILABLE;
    const auto* parcel = site->find(id);
    if (!parcel) return LO_NOT_FOUND;
    if (!site->storage->write_resale) return LO_UNAVAILABLE;
    return site->storage->write_resale(site->site, *parcel, site->seed, allowed);
}

LO_Result set_resale_permission(uintptr_t address, int32_t id, uint8_t allowed) {
    return allowed <= 1 ? change_resale_permission(address, id, allowed != 0) : LO_INVALID_ARGUMENT;
}

LO_Result clear_resale_permission(uintptr_t address, int32_t id) {
    return change_resale_permission(address, id, std::nullopt);
}

LO_Result enumerate_map_parcels(const wchar_t* filename, const wchar_t* local_root,
                               LO_ParcelVisitor visit, void* user) {
    if (!filename || !local_root || !visit) return LO_INVALID_ARGUMENT;
    try {
        const auto file = SiteFile::open(filename, local_root);
        for (const auto& parcel : file.parcels.entries)
            visit_parcel_row(parcel, parcel.starts_player_owned, false, visit, user);
        return LO_OK;
    } catch (const std::exception&) {
        return LO_UNAVAILABLE;
    }
}

LO_Result replace_temporary_ownership(uintptr_t address, const int32_t* ids, uint32_t count) {
    if (count && !ids) return LO_INVALID_ARGUMENT;
    auto* site = current(address);
    if (!site || notifying) return LO_UNAVAILABLE;
    try {
        std::set<ParcelId> owned;
        for (uint32_t i = 0; i < count; ++i) {
            if (site->find(ids[i])) owned.insert(ids[i]);
        }
        site->temporary_ownership.swap(owned);
        return LO_OK;
    } catch (const std::exception&) {
        return LO_UNAVAILABLE;
    }
}

LO_Result get_temporary_ownership(uintptr_t address, int32_t id, uint8_t* owned) {
    if (!owned) return LO_INVALID_ARGUMENT;
    const auto* site = current(address);
    if (!site) return LO_UNAVAILABLE;
    if (!site->find(id)) return LO_NOT_FOUND;
    *owned = site->temporary_ownership.count(id) != 0;
    return LO_OK;
}

bool valid_access_source(const char* source) {
    return source && *source && std::string_view(source).size() <= 128;
}

LO_Result set_access(uintptr_t address, const char* source, int32_t id, LO_AccessStatus status) {
    if (!valid_access_source(source) || (status != LO_ACCESS_GRANTED && status != LO_ACCESS_DENIED))
        return LO_INVALID_ARGUMENT;
    auto* site = current(address);
    if (!site || notifying) return LO_UNAVAILABLE;
    if (!site->find(id)) return LO_NOT_FOUND;
    try {
        if (status == LO_ACCESS_GRANTED) site->access_grants[source].insert(id);
        else if (const auto grants = site->access_grants.find(source); grants != site->access_grants.end()) {
            grants->second.erase(id);
            if (grants->second.empty()) site->access_grants.erase(grants);
        }
        return LO_OK;
    } catch (const std::exception&) {
        return LO_UNAVAILABLE;
    }
}

LO_Result replace_work_access(uintptr_t address, const char* source, const LO_WorkArea* areas, uint32_t count) {
    if (!valid_access_source(source) || (count && !areas) || count > 65536) return LO_INVALID_ARGUMENT;
    auto* site = current(address);
    if (!site || notifying) return LO_UNAVAILABLE;
    try {
        std::set<ParcelId> grants;
        for (uint32_t index = 0; index < count; ++index) {
            const auto& area = areas[index];
            if (!std::isfinite(area.center.x) || !std::isfinite(area.center.z) ||
                !std::isfinite(area.width) || area.width < 0 || area.width > 2e7)
                return LO_INVALID_ARGUMENT;
            const Point center{area.center.x, area.center.z};
            if (area.shape == LO_WORK_CIRCLE) {
                for (const auto& parcel : site->parcels.entries) {
                    if (!grants.count(parcel.id) && intersects_circle(parcel.boundary, center, area.width))
                        grants.insert(parcel.id);
                }
            } else if (area.shape == LO_WORK_RECTANGLE) {
                if (!std::isfinite(area.depth) || area.width <= 0 || area.depth <= 0 || area.depth > 2e7 ||
                    !std::isfinite(area.yaw_degrees)) return LO_INVALID_ARGUMENT;
                const double angle = std::remainder(area.yaw_degrees, 360.0) * 0.017453292519943295;
                const auto plot = work_rectangle(center, area.width, area.depth, angle);
                for (const auto& parcel : site->parcels.entries) {
                    if (!grants.count(parcel.id) && overlaps_area(parcel.boundary, plot))
                        grants.insert(parcel.id);
                }
            } else return LO_INVALID_ARGUMENT;
        }
        if (grants.empty()) {
            const auto previous = site->access_grants.find(source);
            if (previous != site->access_grants.end()) site->access_grants.erase(previous);
        } else site->access_grants.insert_or_assign(source, std::move(grants));
        return LO_OK;
    } catch (const std::exception&) {
        return LO_UNAVAILABLE;
    }
}

LO_Result get_access(uintptr_t address, int32_t id, LO_AccessStatus* status) {
    if (!status) return LO_INVALID_ARGUMENT;
    const auto* site = current(address);
    if (!site) return LO_UNAVAILABLE;
    const auto* parcel = site->find(id);
    if (!parcel) return LO_NOT_FOUND;
    const auto ownership = site->read(*parcel);
    if (!ownership) return LO_UNAVAILABLE;
    *status = site->has_access(id, ownership->owned) ? LO_ACCESS_GRANTED : LO_ACCESS_DENIED;
    return LO_OK;
}

LO_Result replace_job_work(uintptr_t address, const LO_JobArea* areas, uint32_t count) {
    if ((count && !areas) || count > 65536) return LO_INVALID_ARGUMENT;
    auto* site = current(address);
    if (!site || !site->job_monitoring || notifying) return LO_UNAVAILABLE;
    try {
        decltype(site->job_parcels) jobs;
        decltype(site->job_terrain) terrain;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& job = areas[i];
            const auto& area = job.area;
            if (job.mission < 0 || job.terrain_work > 1 || !std::isfinite(area.center.x) ||
                !std::isfinite(area.center.z) || !std::isfinite(area.width) || area.width < 0 ||
                area.width > 2e7) return LO_INVALID_ARGUMENT;
            RuntimeSite::Footprint shape{{}, {area.center.x, area.center.z}, area.width};
            if (area.shape == LO_WORK_RECTANGLE) {
                if (!std::isfinite(area.depth) || area.width <= 0 || area.depth <= 0 || area.depth > 2e7 ||
                    !std::isfinite(area.yaw_degrees)) return LO_INVALID_ARGUMENT;
                const double angle = std::remainder(area.yaw_degrees, 360.0) * 0.017453292519943295;
                shape.rectangle = work_rectangle(shape.center, area.width, area.depth, angle);
            } else if (area.shape != LO_WORK_CIRCLE) return LO_INVALID_ARGUMENT;
            for (const auto& parcel : site->parcels.entries) {
                const bool intersects = shape.rectangle.empty() ?
                    intersects_circle(parcel.boundary, shape.center, shape.radius) :
                    overlaps_area(parcel.boundary, shape.rectangle);
                if (!intersects) continue;
                jobs[job.mission].insert(parcel.id);
                auto& footprints = terrain[parcel.id];
                if (job.terrain_work) footprints.push_back(shape);
            }
        }
        site->job_parcels.swap(jobs);
        site->job_terrain.swap(terrain);
        for (auto it = site->job_changes.cells.begin(); it != site->job_changes.cells.end();) {
            const auto area = site->job_terrain.find(it->second.parcel);
            if (area == site->job_terrain.end() || std::any_of(area->second.begin(), area->second.end(),
                [&](const auto& shape) { return shape.contains(it->second.center); })) it = site->job_changes.cells.erase(it);
            else ++it;
        }
        for (auto it = site->job_reports.begin(); it != site->job_reports.end();) {
            if (!site->job_parcels.count(it->first)) it = site->job_reports.erase(it);
            else ++it;
        }
        ++site->job_work_revision;
        return LO_OK;
    } catch (const std::exception&) {
        return LO_UNAVAILABLE;
    }
}

LO_Result needs_job_inspection(uintptr_t address, int32_t mission, uint8_t* required) {
    if (!required || mission < 0) return LO_INVALID_ARGUMENT;
    const auto* site = current(address);
    if (!site || !site->job_monitoring) return LO_UNAVAILABLE;
    *required = 0;
    const auto job = site->job_parcels.find(mission);
    if (job == site->job_parcels.end()) return LO_OK;
    for (const auto id : job->second) {
        const auto* parcel = site->find(id);
        const auto owner = parcel ? site->read(*parcel) : std::nullopt;
        if (!owner) return LO_UNAVAILABLE;
        if (!owner->owned && !site->temporary_ownership.count(id)) *required = 1;
    }
    return LO_OK;
}

LO_Result job_site_mode(uintptr_t address, LO_JobSiteMode* mode) {
    if (!address || !mode) return LO_INVALID_ARGUMENT;
    if (!current_site) {
        *mode = LO_JOB_SITE_READ_ONLY;
        return LO_OK;
    }
    if (current_site->site != address || !current_site->job_monitoring || !current_site->problem.empty())
        return LO_UNAVAILABLE;
    if (current_site->parcels.entries.empty()) {
        *mode = LO_JOB_SITE_NO_PARCELS;
        return LO_OK;
    }
    if (!current_site->storage) return LO_UNAVAILABLE;
    *mode = LO_JOB_SITE_TRACKED;
    return LO_OK;
}

LO_Result inspect_job(uintptr_t address, int32_t mission, LO_JobRepairVisitor visit, void* user) {
    if (mission < 0 || !visit) return LO_INVALID_ARGUMENT;
    auto* site = current(address);
    if (!site || !site->job_monitoring || site->job_measurement_failed || notifying) return LO_UNAVAILABLE;
    const auto job = site->job_parcels.find(mission);
    if (job == site->job_parcels.end()) return LO_NOT_FOUND;
    try {
        std::set<ParcelId> check;
        for (const auto id : job->second) {
            const auto* parcel = site->find(id);
            const auto owner = parcel ? site->read(*parcel) : std::nullopt;
            if (!owner) return LO_UNAVAILABLE;
            if (!owner->owned && !site->temporary_ownership.count(id)) check.insert(id);
        }
        auto repairs = site->job_changes.inspect(check);
        if (repairs.empty()) {
            site->job_reports.erase(mission);
            return LO_OK;
        }
        site->job_reports.insert_or_assign(mission, repairs);
        for (const auto& repair : repairs) visit(&repair, user);
        return LO_CONFLICT;
    } catch (const std::exception&) {
        return LO_UNAVAILABLE;
    }
}

LO_Result settle_inspected_job(uintptr_t address, int32_t mission, int64_t accepted_penalty, int64_t* penalty,
                               LO_JobRepairVisitor visit, void* user, LO_JobPenaltyQuote price, void* price_user,
                               bool confirm_all_violations) {
    if (!penalty || !price || accepted_penalty < -1) return LO_INVALID_ARGUMENT;
    *penalty = 0;
    const auto inspected = inspect_job(address, mission, visit, user);
    if (inspected != LO_CONFLICT) return inspected;
    auto* site = current(address);
    if (!site) return LO_UNAVAILABLE;
    try {
        const auto& repairs = site->job_reports.at(mission);
        const auto quote = price(repairs.data(), static_cast<uint32_t>(repairs.size()), job_volume_tolerance, price_user);
        if (quote < 0 || quote > (int64_t{1} << 53)) return LO_BALANCE_RANGE;
        *penalty = quote;
        std::set<ParcelId> settled;
        for (const auto& repair : repairs) settled.insert(repair.parcel);
        auto receipt = LO_OK;
        if (quote > 0) {
            if (!site->storage || !site->storage->job_penalty) return LO_CASH_UNAVAILABLE;
            receipt = site->storage->job_penalty(address, mission, 0);
            if (receipt != LO_OK && receipt != LO_ALREADY_SET) return receipt;
        }
        const auto due = receipt == LO_ALREADY_SET ? 0 : quote;
        *penalty = due;
        if ((confirm_all_violations || due > 0) && accepted_penalty != due) return LO_CONFLICT;
        auto paid = receipt;
        if (due > 0) {
            paid = site->storage->job_penalty(address, mission, static_cast<double>(due));
            if (paid != LO_OK && paid != LO_ALREADY_SET) return paid;
        }
        for (auto it = site->job_changes.cells.begin(); it != site->job_changes.cells.end();) {
            if (settled.count(it->second.parcel)) it = site->job_changes.cells.erase(it);
            else ++it;
        }
        for (auto& [job, report] : site->job_reports) {
            report.erase(std::remove_if(report.begin(), report.end(), [&](const auto& patch) {
                return settled.count(patch.parcel) != 0;
            }), report.end());
        }
        *penalty = paid == LO_OK ? quote : 0;
        return LO_OK;
    } catch (const std::exception&) {
        return LO_UNAVAILABLE;
    }
}

LO_Result submit_priced_job(uintptr_t address, int32_t mission, int64_t accepted_penalty, int64_t* penalty,
                            LO_JobRepairVisitor visit, void* user, LO_JobPenaltyQuote price, void* price_user) {
    return settle_inspected_job(address, mission, accepted_penalty, penalty, visit, user, price, price_user, false);
}

LO_Result submit_confirmed_job(uintptr_t address, int32_t mission, int64_t accepted_penalty, int64_t* penalty,
                               LO_JobRepairVisitor visit, void* user, LO_JobPenaltyQuote price, void* price_user) {
    return settle_inspected_job(address, mission, accepted_penalty, penalty, visit, user, price, price_user, true);
}

LO_Result submit_job(uintptr_t address, int32_t mission, int64_t accepted_penalty, int64_t* penalty,
                     LO_JobRepairVisitor visit, void* user) {
    return submit_priced_job(address, mission, accepted_penalty, penalty, visit, user, legacy_job_penalty, nullptr);
}

uint64_t subscribe(LO_OwnershipListener listener, void* user) {
    if (!listener) return 0;
    const std::lock_guard lock(subscriptions_mutex);
    const auto slot = std::find_if(subscriptions.begin(), subscriptions.end(),
                                   [](const Subscription& entry) { return entry.id == 0; });
    if (slot == subscriptions.end() || !next_subscription) return 0;
    *slot = {next_subscription++, listener, user};
    return slot->id;
}

void unsubscribe(uint64_t id) {
    if (!id) return;
    const std::lock_guard lock(subscriptions_mutex);
    const auto slot = std::find_if(subscriptions.begin(), subscriptions.end(),
                                   [id](const Subscription& entry) { return entry.id == id; });
    if (slot != subscriptions.end()) *slot = {};
}

}

const Parcel* RuntimeSite::find(ParcelId id) const {
    const auto found = std::find_if(parcels.entries.begin(), parcels.entries.end(),
                                    [id](const Parcel& parcel) { return parcel.id == id; });
    return found == parcels.entries.end() ? nullptr : &*found;
}

bool RuntimeSite::Footprint::contains(Point point) const {
    if (!rectangle.empty()) return land_ownership::contains(rectangle, point);
    const double x = point.x - center.x, z = point.z - center.z;
    return x * x + z * z <= radius * radius;
}

bool RuntimeSite::has_access(ParcelId id, bool permanently_owned) const {
    return permanently_owned || temporary_ownership.count(id) || job_terrain.count(id) ||
        std::any_of(access_grants.begin(), access_grants.end(), [&](const auto& source) {
            return source.second.count(id) != 0;
        });
}

std::optional<MarketState> RuntimeSite::read(const Parcel& parcel) const {
    return storage ? storage->read(site, parcel, seed) : std::nullopt;
}

MarketOffer RuntimeSite::quote(const Parcel& parcel, LO_Action action, bool force_resale) const {
    const auto before = read(parcel);
    return before ? quote_for(*this, parcel, *before, action, force_resale) : MarketOffer{LO_UNAVAILABLE, {}};
}

LO_Result RuntimeSite::transact(ParcelId id, LO_Action action, const LO_Quote* confirmed, bool force_resale) {
    if (!storage || notifying) return LO_UNAVAILABLE;
    const auto* parcel = find(id);
    if (!parcel) return LO_NOT_FOUND;
    const auto before = read(*parcel);
    if (!before) return LO_UNAVAILABLE;
    const auto offer = quote_for(*this, *parcel, *before, action, force_resale);
    if (offer.result != LO_OK) return offer.result;
    if (confirmed && (confirmed->value != offer.quote.value ||
        confirmed->current_balance != offer.quote.current_balance ||
        confirmed->resulting_balance != offer.quote.resulting_balance)) return LO_CONFLICT;

    const bool owned = resulting_owner(action);
    const auto committed = storage->commit(site, *parcel, seed, *before, action, offer.quote.resulting_balance);
    if (committed == LO_OK) {
        if (owned) {
            for (auto it = job_changes.cells.begin(); it != job_changes.cells.end();) {
                if (it->second.parcel == id) it = job_changes.cells.erase(it);
                else ++it;
            }
            for (auto& [mission, repairs] : job_reports) {
                repairs.erase(std::remove_if(repairs.begin(), repairs.end(), [id](const auto& row) {
                    return row.parcel == id;
                }), repairs.end());
            }
        }
        ++job_work_revision;
        publish({site, id, action, owned});
    }
    return committed;
}

RuntimeScope::RuntimeScope(RuntimeSite* site) : previous_(current_site) { current_site = site; }
RuntimeScope::~RuntimeScope() { current_site = previous_; }

const LO_Api& runtime_api() {
    static const LO_Api api{LO_API_VERSION, sizeof(LO_Api), enumerate, find_by_id, find_at, quote,
                            buy, sell, set_owned, subscribe, unsubscribe};
    return api;
}

const LO_ApiV2& runtime_api_v2() {
    static const LO_ApiV2 api = [] {
        auto base = runtime_api();
        base.version = LO_API_VERSION_2;
        base.size = sizeof(LO_ApiV2);
        return LO_ApiV2{base, quote_sale, sell_with_flags};
    }();
    return api;
}

const LO_ApiV3& runtime_api_v3() {
    static const LO_ApiV3 api = [] {
        auto base = runtime_api_v2();
        base.base.version = LO_API_VERSION_3;
        base.base.size = sizeof(LO_ApiV3);
        return LO_ApiV3{base, get_resale_permission, set_resale_permission, clear_resale_permission};
    }();
    return api;
}

const LO_ApiV4& runtime_api_v4() {
    static const LO_ApiV4 api = [] {
        auto base = runtime_api_v3();
        base.base.base.version = LO_API_VERSION_4;
        base.base.base.size = sizeof(LO_ApiV4);
        return LO_ApiV4{base, enumerate_map_parcels, replace_temporary_ownership, get_temporary_ownership};
    }();
    return api;
}

const LO_ApiV5& runtime_api_v5() {
    static const LO_ApiV5 api = [] {
        auto base = runtime_api_v4();
        base.base.base.base.version = LO_API_VERSION_5;
        base.base.base.base.size = sizeof(LO_ApiV5);
        return LO_ApiV5{base, set_access, replace_work_access, get_access};
    }();
    return api;
}

const LO_ApiV6& runtime_api_v6() {
    static const LO_ApiV6 api = [] {
        auto base = runtime_api_v5();
        base.base.base.base.base.version = LO_API_VERSION_6;
        base.base.base.base.base.size = sizeof(LO_ApiV6);
        return LO_ApiV6{base, replace_job_work, needs_job_inspection, inspect_job};
    }();
    return api;
}

const LO_ApiV7& runtime_api_v7() {
    static const LO_ApiV7 api = [] {
        auto base = runtime_api_v6();
        base.base.base.base.base.base.version = LO_API_VERSION_7;
        base.base.base.base.base.base.size = sizeof(LO_ApiV7);
        return LO_ApiV7{base, submit_job};
    }();
    return api;
}

const LO_ApiV8& runtime_api_v8() {
    static const LO_ApiV8 api = [] {
        auto base = runtime_api_v7();
        base.base.base.base.base.base.base.version = LO_API_VERSION_8;
        base.base.base.base.base.base.base.size = sizeof(LO_ApiV8);
        return LO_ApiV8{base, submit_priced_job};
    }();
    return api;
}

const LO_ApiV9& runtime_api_v9() {
    static const LO_ApiV9 api = [] {
        auto base = runtime_api_v8();
        base.base.base.base.base.base.base.base.version = LO_API_VERSION_9;
        base.base.base.base.base.base.base.base.size = sizeof(LO_ApiV9);
        return LO_ApiV9{base, job_site_mode};
    }();
    return api;
}

const LO_ApiV10& runtime_api_v10() {
    static const LO_ApiV10 api = [] {
        auto base = runtime_api_v9();
        base.base.base.base.base.base.base.base.base.version = LO_API_VERSION_10;
        base.base.base.base.base.base.base.base.base.size = sizeof(LO_ApiV10);
        return LO_ApiV10{base, submit_confirmed_job};
    }();
    return api;
}

const LO_ApiV11& runtime_api_v11() {
    static const LO_ApiV11 api = [] {
        auto base = runtime_api_v10();
        base.base.base.base.base.base.base.base.base.base.version = LO_API_VERSION_11;
        base.base.base.base.base.base.base.base.base.base.size = sizeof(LO_ApiV11);
        return LO_ApiV11{base, [](uintptr_t address, LO_PurchaseVisitor visit, void* user) -> LO_Result {
            const auto* site = current(address);
            if (!site || notifying) return LO_UNAVAILABLE;
            if (!visit) return LO_INVALID_ARGUMENT;
            NotifyScope scope;
            for (const auto& purchase : site->purchases) visit(purchase.first, user);
            return LO_OK;
        }};
    }();
    return api;
}

}

extern "C" __declspec(dllexport) const LO_Api* LO_GetApi(uint32_t version) {
    if (version == LO_API_VERSION) return &land_ownership::runtime_api();
    if (version == LO_API_VERSION_2) return &land_ownership::runtime_api_v2().base;
    if (version == LO_API_VERSION_3) return &land_ownership::runtime_api_v3().base.base;
    if (version == LO_API_VERSION_4) return &land_ownership::runtime_api_v4().base.base.base;
    if (version == LO_API_VERSION_5) return &land_ownership::runtime_api_v5().base.base.base.base;
    if (version == LO_API_VERSION_6) return &land_ownership::runtime_api_v6().base.base.base.base.base;
    if (version == LO_API_VERSION_7) return &land_ownership::runtime_api_v7().base.base.base.base.base.base;
    if (version == LO_API_VERSION_8) return &land_ownership::runtime_api_v8().base.base.base.base.base.base.base;
    if (version == LO_API_VERSION_9) return &land_ownership::runtime_api_v9().base.base.base.base.base.base.base.base;
    if (version == LO_API_VERSION_10) return &land_ownership::runtime_api_v10().base.base.base.base.base.base.base.base.base;
    if (version == LO_API_VERSION_11) return &land_ownership::runtime_api_v11().base.base.base.base.base.base.base.base.base.base;
    return nullptr;
}
