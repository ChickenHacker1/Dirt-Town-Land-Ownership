#pragma once

#include "parcels.hpp"

#include <map>
#include <string_view>

namespace land_ownership {

inline constexpr std::string_view runtime_save_namespace = "land_ownership:";
inline constexpr size_t max_saved_ownership = 4096;
using SavedOwnership = std::map<ParcelId, bool>;

struct SaveIdentity {
    std::string id;
    bool import_legacy = false;
};

inline constexpr std::string_view save_identity_prefix = "land_ownership:save2:";
inline constexpr std::string_view save_resale_prefix = "land_ownership:save-resale2:";
inline constexpr std::string_view purchase_prefix = "land_ownership:purchases1:";
inline constexpr size_t save_id_length = 32;

SaveIdentity new_save_identity(bool import_legacy);
std::string encode_save_identity(uint64_t site_key, const SaveIdentity& identity);
SaveIdentity decode_save_identity(uint64_t site_key, std::string_view record);

std::string encode_ownership(uint64_t site_key, const SavedOwnership& owned);
SavedOwnership decode_ownership(uint64_t site_key, std::string_view record);
std::string encode_resale(uint64_t site_key, const SavedOwnership& overrides);
SavedOwnership decode_resale(uint64_t site_key, std::string_view record);
std::string encode_purchases(uint64_t site_key, const SavedOwnership& purchases);
SavedOwnership decode_purchases(uint64_t site_key, std::string_view record);

}
