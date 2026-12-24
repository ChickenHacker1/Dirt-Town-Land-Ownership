#pragma once

#include "market.hpp"
#include <unordered_set>

struct MLApi;

namespace land_ownership::economy {

enum class Owner { missing, unowned, owned, invalid };
enum class ResaleOverride { missing, denied = '0', allowed = '1', authored = 'a', invalid };

inline std::optional<bool> resale_value(ResaleOverride override_state) {
    if (override_state == ResaleOverride::allowed || override_state == ResaleOverride::denied)
        return override_state == ResaleOverride::allowed;
    return {};
}

struct ProfileSnapshot {
    std::string contents;
    double balance = 0.0;
    std::unordered_set<std::string> classes;

    Owner ownership(uint64_t site_key, ParcelId parcel, std::string_view save_id) const;
    ResaleOverride resale_override(uint64_t site_key, ParcelId parcel, std::string_view save_id) const;
    bool has_legacy_land(uint64_t site_key) const;
    bool legacy_claimed(uint64_t site_key) const;
};

bool install(const MLApi& loader);
bool profile_record(std::string_view text);
ProfileSnapshot read_profile(const std::filesystem::path& player_directory);
LO_Result claim_legacy(uintptr_t site, uint64_t site_key, std::string_view save_id,
                       const Parcels& parcels, const std::filesystem::path& player_directory,
                       const ProfileSnapshot& snapshot);
Owner ownership(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id);
LO_Result commit(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id,
                 Owner previous, bool owned, double balance, const std::filesystem::path& player_directory);
bool work_fine_paid(uintptr_t site, std::string_view save_id, std::string_view window_id);
LO_Result charge_work_fine(uintptr_t site, std::string_view save_id, std::string_view window_id,
                           double amount, const std::filesystem::path& player_directory);
ResaleOverride resale_override(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id);
LO_Result commit_resale(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id,
                        std::optional<bool> allowed, const std::filesystem::path& player_directory);

}
