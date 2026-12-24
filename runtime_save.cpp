#include "runtime_save.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace land_ownership {
namespace {

constexpr std::string_view prefix = "land_ownership:1:";

template<class Number>
Number number(std::string_view text) {
    Number result{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        throw std::runtime_error("Invalid parcel ownership in this save.");
    return result;
}

}

SaveIdentity new_save_identity(bool import_legacy) {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) throw std::runtime_error("Could not assign a land save ID.");
    const auto* bytes = reinterpret_cast<const unsigned char*>(&guid);
    constexpr char hex[] = "0123456789abcdef";
    SaveIdentity identity{{}, import_legacy};
    identity.id.reserve(save_id_length);
    for (size_t i = 0; i < sizeof(guid); ++i) {
        identity.id.push_back(hex[bytes[i] >> 4]);
        identity.id.push_back(hex[bytes[i] & 15]);
    }
    return identity;
}

std::string encode_save_identity(uint64_t site_key, const SaveIdentity& identity) {
    return std::string(save_identity_prefix) + identity.id + ':' + std::to_string(site_key) +
        (identity.import_legacy ? ":1" : ":0");
}

SaveIdentity decode_save_identity(uint64_t site_key, std::string_view record) {
    if (record.substr(0, save_identity_prefix.size()) != save_identity_prefix)
        throw std::runtime_error("Unsupported land save identity.");
    record.remove_prefix(save_identity_prefix.size());
    const auto id = record.substr(0, save_id_length);
    if (record.size() <= save_id_length || record[save_id_length] != ':' ||
        !std::all_of(id.begin(), id.end(), [](char value) {
            return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
        }))
        throw std::runtime_error("Invalid land save ID.");
    record.remove_prefix(save_id_length + 1);
    const auto separator = record.find(':');
    if (separator == record.npos || number<uint64_t>(record.substr(0, separator)) != site_key)
        throw std::runtime_error("The land save identity belongs to another site.");
    const auto legacy = record.substr(separator + 1);
    if (legacy != "0" && legacy != "1") throw std::runtime_error("Invalid land save identity.");
    return {std::string(id), legacy == "1"};
}

namespace {

std::string encode_parcel_flags(std::string_view kind, uint64_t site_key, const SavedOwnership& owned) {
    if (owned.size() > max_saved_ownership) throw std::runtime_error("This save has too many parcel records.");
    std::string record = std::string(kind) + std::to_string(site_key) + ':';
    for (const auto& [id, status] : owned) {
        if (id <= 0) throw std::runtime_error("Invalid parcel ID in this save.");
        record += std::to_string(id);
        record += status ? "+," : "-,";
    }
    return record;
}

SavedOwnership decode_parcel_flags(std::string_view kind, uint64_t site_key, std::string_view record) {
    if (record.substr(0, kind.size()) != kind)
        throw std::runtime_error("Unsupported parcel ownership in this save.");
    record.remove_prefix(kind.size());
    const size_t separator = record.find(':');
    if (separator == record.npos || number<uint64_t>(record.substr(0, separator)) != site_key)
        throw std::runtime_error("The parcel ownership record belongs to another site.");
    record.remove_prefix(separator + 1);
    SavedOwnership owned;
    while (!record.empty()) {
        const size_t end = record.find(',');
        if (end == record.npos || end < 2 || owned.size() == max_saved_ownership)
            throw std::runtime_error("Invalid parcel ownership in this save.");
        const auto id = number<ParcelId>(record.substr(0, end - 1));
        const char flag = record[end - 1];
        if (id <= 0 || (flag != '+' && flag != '-') || !owned.emplace(id, flag == '+').second)
            throw std::runtime_error("Invalid parcel ownership in this save.");
        record.remove_prefix(end + 1);
    }
    return owned;
}

}

std::string encode_ownership(uint64_t site_key, const SavedOwnership& owned) {
    return encode_parcel_flags(prefix, site_key, owned);
}

SavedOwnership decode_ownership(uint64_t site_key, std::string_view record) {
    return decode_parcel_flags(prefix, site_key, record);
}

std::string encode_resale(uint64_t site_key, const SavedOwnership& overrides) {
    return encode_parcel_flags(save_resale_prefix, site_key, overrides);
}

SavedOwnership decode_resale(uint64_t site_key, std::string_view record) {
    return decode_parcel_flags(save_resale_prefix, site_key, record);
}

std::string encode_purchases(uint64_t site_key, const SavedOwnership& purchases) {
    return encode_parcel_flags(purchase_prefix, site_key, purchases);
}

SavedOwnership decode_purchases(uint64_t site_key, std::string_view record) {
    auto purchases = decode_parcel_flags(purchase_prefix, site_key, record);
    for (const auto& row : purchases)
        if (!row.second) throw std::runtime_error("Invalid parcel purchase history.");
    return purchases;
}

}
