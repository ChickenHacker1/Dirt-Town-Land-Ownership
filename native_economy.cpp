#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "modloader.h"
#include "native_economy.hpp"
#include <toml.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string_view>
#include <unordered_set>

namespace land_ownership::economy {
namespace {

constexpr char mod_id[] = "land_ownership";
constexpr std::string_view prefix = "land_ownership:profile1:";
constexpr std::string_view resale_prefix = "land_ownership:resale1:";
constexpr std::string_view save_prefix = "land_ownership:title2:";
constexpr std::string_view save_resale_prefix = "land_ownership:resale2:";
constexpr std::string_view claim_prefix = "land_ownership:claim2:";
constexpr std::string_view fine_prefix = "land_ownership:fine1:";
constexpr std::array resale_states{ResaleOverride::denied, ResaleOverride::allowed, ResaleOverride::authored};
constexpr uintptr_t classes_offset = 0x11470;
constexpr uintptr_t balance_offset = 0x114D0;
constexpr uintptr_t header_offset = 0x08;
constexpr uintptr_t leftmost_offset = 0x18;
constexpr uintptr_t rightmost_offset = 0x20;
constexpr uintptr_t count_offset = 0x28;
constexpr uintptr_t class_string_offset = 0x20;
constexpr size_t class_node_size = 0x40;

struct String { const char* data; size_t size; char small[16]; };
static_assert(sizeof(String) == 0x20);
using Find = uintptr_t (*)(uintptr_t, const char*, size_t);
using Insert = void (*)(uintptr_t, const String*);
using Neighbor = uintptr_t (*)(uintptr_t);
using Unlink = uintptr_t (*)(uintptr_t, uintptr_t);
using ReleaseString = void (*)(uintptr_t);
using ReleaseNode = void (*)(uintptr_t, size_t);
using SaveProfile = void (*)(uintptr_t, double);
using WriteProfile = bool (*)(const String*, const char*, size_t);

struct NativeEconomy {
    Find find;
    Insert insert;
    Neighbor next;
    Neighbor previous;
    Unlink unlink;
    ReleaseString release_string;
    ReleaseNode release_node;
    SaveProfile save;
};
NativeEconomy native{};
bool ready = false;
void* stock_write;
const MLApi* api;

struct Change {
    std::string desired, obsolete, alternate = {};
    uintptr_t old_node = 0;
    uintptr_t inserted = 0;
    char* edited = nullptr;
};

struct Receipt {
    const std::filesystem::path& player_directory;
    const std::vector<Change>& changes;
    const std::string* expected_contents;
    std::optional<double> credits;
    double expected_credits;
    const char* failure = "native save did not reach the profile file writer";
    bool seen = false;
};
thread_local Receipt* pending;

std::string site_prefix(std::string_view kind, uint64_t site) {
    return std::string(kind) + std::to_string(site) + ':';
}

std::string parcel_key(std::string_view legacy_kind, std::string_view save_kind, uint64_t site, ParcelId id,
                       std::string_view save_id) {
    auto key = site_prefix(save_id.empty() ? legacy_kind : save_kind, site);
    if (!save_id.empty()) {
        key += save_id;
        key += ':';
    }
    return key + std::to_string(id) + ':';
}

std::string token(uint64_t site, ParcelId id, bool owned, std::string_view save_id = {}) {
    return parcel_key(prefix, save_prefix, site, id, save_id) + (owned ? '1' : '0');
}

std::string resale_token(uint64_t site, ParcelId id, ResaleOverride value, std::string_view save_id = {}) {
    return parcel_key(resale_prefix, save_resale_prefix, site, id, save_id) + static_cast<char>(value);
}

std::string claim_token(uint64_t site, std::string_view save_id) {
    return site_prefix(claim_prefix, site) + std::string(save_id);
}

template<class Contains>
ResaleOverride resolve_resale(uint64_t site, ParcelId parcel, std::string_view save_id, Contains contains) {
    auto result = ResaleOverride::missing;
    auto key = resale_token(site, parcel, ResaleOverride::denied, save_id);
    for (const auto value : resale_states) {
        key.back() = static_cast<char>(value);
        if (!contains(key)) continue;
        if (result != ResaleOverride::missing) return ResaleOverride::invalid;
        result = value;
    }
    return result;
}

Owner resolve_ownership(bool owned, bool unowned) {
    if (owned && unowned) return Owner::invalid;
    if (owned) return Owner::owned;
    return unowned ? Owner::unowned : Owner::missing;
}

uintptr_t find(uintptr_t set, std::string_view key) {
    const auto node = native.find(set, key.data(), key.size());
    return node == set + header_offset ? 0 : node;
}

std::string_view node_text(uintptr_t node) {
    const auto& name = *reinterpret_cast<const String*>(node + class_string_offset);
    return {name.data, name.size};
}

bool can_rename(uintptr_t set, uintptr_t node, const std::string& desired) {
    // Both keys share the same prefix. Checking the actual neighbors also
    // verifies that changing the final byte preserves the native set ordering.
    const auto leftmost = *reinterpret_cast<const uintptr_t*>(set + leftmost_offset);
    const auto rightmost = *reinterpret_cast<const uintptr_t*>(set + rightmost_offset);
    return (node == leftmost || node_text(native.previous(node)) < desired) &&
           (node == rightmost || node_text(native.next(node)) > desired);
}

void erase_new_node(uintptr_t set, uintptr_t node) {
    const auto removed = native.unlink(node, set + header_offset);
    native.release_string(removed + class_string_offset);
    native.release_node(removed, class_node_size);
    --*reinterpret_cast<size_t*>(set + count_offset);
}

std::string read_file(const std::filesystem::path& filename) {
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(filename)))
        throw std::runtime_error("The profile economy file is unavailable.");
    const auto size = std::filesystem::file_size(filename);
    if (size == 0 || size > 8 * 1024 * 1024) throw std::runtime_error("Invalid profile economy file size.");
    std::ifstream file(filename, std::ios::binary);
    std::string contents(static_cast<size_t>(size), '\0');
    if (!file.read(contents.data(), static_cast<std::streamsize>(size)) || file.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("The profile economy file changed while it was read.");
    return contents;
}

std::optional<double> verify_payload(Receipt& receipt, const std::filesystem::path& filename,
                                     std::string_view data) {
    receipt.failure = "invalid native profile payload";
    const auto table = toml::parse(data);
    const auto* classes = table["classes"].as_array();
    const auto cash = table.contains("credits") ? table["credits"].value<double>() : std::optional<double>(0.0);
    if (table["start"].value_exact<int64_t>() != 1 || !classes) return {};
    receipt.failure = "serialized credits did not match the confirmed trade";
    if (!cash || !std::isfinite(*cash) || std::abs(*cash - receipt.expected_credits) > 0.00500001) return {};

    receipt.failure = "serialized classes did not contain a valid replacement parcel record";
    std::unordered_set<std::string_view> keys;
    for (const auto& entry : *classes) {
        const auto key = entry.value_exact<std::string_view>();
        if (!key || !keys.insert(*key).second) return {};
    }
    std::unordered_set<std::string_view> replaced;
    for (const auto& change : receipt.changes) {
        if (!keys.count(change.desired) || (!change.obsolete.empty() && keys.count(change.obsolete)) ||
            (!change.alternate.empty() && keys.count(change.alternate))) return {};
        replaced.insert(change.obsolete);
    }
    receipt.failure = "the existing player profile could not be verified";
    if (std::filesystem::exists(std::filesystem::symlink_status(filename))) {
        const auto previous = read_file(filename);
        if (receipt.expected_contents && previous != *receipt.expected_contents) {
            receipt.failure = "player profile changed before the confirmed write";
            return {};
        }
        const auto previous_table = toml::parse(previous);
        if (const auto* previous_classes = previous_table["classes"].as_array()) {
            for (const auto& entry : *previous_classes) {
                const auto key = entry.value_exact<std::string_view>();
                if (!key || (!replaced.count(*key) && !keys.count(*key))) {
                    receipt.failure = "the new profile would lose an existing class or entitlement";
                    return {};
                }
            }
        }
    } else if (receipt.expected_contents && !receipt.expected_contents->empty()) return {};
    return cash;
}

bool write_profile(const String* path, const char* contents, size_t size) {
    const auto write = reinterpret_cast<WriteProfile>(stock_write);
    if (!pending) return write(path, contents, size);
    auto& receipt = *pending;
    if (receipt.seen) return false;
    receipt.seen = true;
    try {
        receipt.failure = "invalid native profile write arguments";
        if (!path || !path->data || path->size == 0 || path->size > 32767 || !contents || size > 8 * 1024 * 1024)
            return false;
        const auto filename = std::filesystem::u8path(std::string_view(path->data, path->size));
        receipt.failure = "native destination did not match this site's player profile";
        if (filename.filename() != L"owned.toml" ||
            !std::filesystem::equivalent(filename.parent_path(), receipt.player_directory)) return false;
        const auto credits = verify_payload(receipt, filename, {contents, size});
        if (!credits) return false;
        receipt.failure = "native file write or replacement failed";
        if (!write(path, contents, size)) return false;
        receipt.credits = credits;
        return true;
    } catch (const std::exception&) {
        // The stage is sufficient for diagnosis without logging profile paths or contents.
        return false;
    }
}

template<size_t N>
bool signature(const MLApi& loader, uintptr_t rva, const std::array<uint8_t, N>& bytes) {
    return std::memcmp(loader.game + rva, bytes.data(), N) == 0;
}

LO_Result commit_changes(uintptr_t set, double& live_balance, double balance, std::vector<Change>& changes,
                         const std::filesystem::path& player_directory, const std::string* expected_contents) {
    if (!ready || pending || changes.empty() || !std::isfinite(balance)) return LO_UNAVAILABLE;
    const double old_balance = live_balance;
    for (const auto& change : changes) {
        if (find(set, change.desired) || (!change.obsolete.empty() && find(set, change.obsolete) != change.old_node) ||
            (!change.alternate.empty() && find(set, change.alternate)) ||
            (change.old_node && !can_rename(set, change.old_node, change.desired))) return LO_CONFLICT;
    }
    const auto rollback = [&] {
        live_balance = old_balance;
        for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
            if (it->edited) *it->edited = it->obsolete.back();
            if (it->inserted) erase_new_node(set, it->inserted);
        }
    };
    Receipt receipt{player_directory, changes, expected_contents, std::nullopt, balance};
    try {
        for (auto& change : changes) {
            if (change.old_node) {
                change.edited = const_cast<char*>(node_text(change.old_node).data()) + change.desired.size() - 1;
                *change.edited = change.desired.back();
            } else {
                const String name{change.desired.c_str(), change.desired.size(), {}};
                native.insert(set, &name);
                change.inserted = find(set, change.desired);
                if (!change.inserted) {
                    rollback();
                    return LO_UNAVAILABLE;
                }
            }
        }
        live_balance = balance;
        pending = &receipt;
        native.save(set, balance);
    } catch (const std::exception&) {
        if (!receipt.seen) receipt.failure = "native save stopped before dispatching the profile write";
    }
    pending = nullptr;
    if (receipt.credits) {
        // Native owned.toml rounds the profile's credits to cents.
        live_balance = balance == old_balance ? old_balance : *receipt.credits;
        return LO_OK;
    }
    rollback();
    api->Log(mod_id, "Parcel transaction rolled back (%s).", receipt.failure);
    return LO_PROFILE_SAVE_FAILED;
}

}

bool profile_record(std::string_view text) {
    for (const auto kind : {prefix, resale_prefix, save_prefix, save_resale_prefix, claim_prefix, fine_prefix}) {
        if (text.substr(0, kind.size()) == kind) return true;
    }
    return false;
}

Owner ownership(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id) {
    if (!ready) return Owner::missing;
    const auto set = site + classes_offset;
    return resolve_ownership(find(set, token(site_key, parcel, true, save_id)) != 0,
                             find(set, token(site_key, parcel, false, save_id)) != 0);
}

Owner ProfileSnapshot::ownership(uint64_t site_key, ParcelId parcel, std::string_view save_id) const {
    return resolve_ownership(classes.count(token(site_key, parcel, true, save_id)) != 0,
                             classes.count(token(site_key, parcel, false, save_id)) != 0);
}

ResaleOverride resale_override(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id) {
    if (!ready) return ResaleOverride::missing;
    return resolve_resale(site_key, parcel, save_id, [site](const std::string& key) {
        return find(site + classes_offset, key) != 0;
    });
}

ResaleOverride ProfileSnapshot::resale_override(uint64_t site_key, ParcelId parcel, std::string_view save_id) const {
    return resolve_resale(site_key, parcel, save_id, [this](const std::string& key) { return classes.count(key) != 0; });
}

bool ProfileSnapshot::has_legacy_land(uint64_t site_key) const {
    const auto old_titles = site_prefix(prefix, site_key);
    const auto old_resale = site_prefix(resale_prefix, site_key);
    return std::any_of(classes.begin(), classes.end(), [&](const auto& key) {
        return key.compare(0, old_titles.size(), old_titles) == 0 || key.compare(0, old_resale.size(), old_resale) == 0;
    });
}

bool ProfileSnapshot::legacy_claimed(uint64_t site_key) const {
    const auto scope = site_prefix(claim_prefix, site_key);
    return std::any_of(classes.begin(), classes.end(), [&](const auto& key) {
        return key.compare(0, scope.size(), scope) == 0;
    });
}

ProfileSnapshot read_profile(const std::filesystem::path& player_directory) {
    ProfileSnapshot snapshot;
    const auto file = player_directory / L"owned.toml";
    if (!std::filesystem::exists(std::filesystem::symlink_status(file))) return snapshot;
    snapshot.contents = read_file(file);
    const auto table = toml::parse(snapshot.contents);
    const auto* classes = table["classes"].as_array();
    const auto credits = table.contains("credits") ? table["credits"].value<double>() : std::optional<double>(0.0);
    if (table["start"].value_exact<int64_t>() != 1 || (table.contains("classes") && !classes) ||
        !credits || !std::isfinite(*credits))
        throw std::runtime_error("Invalid profile economy data.");
    snapshot.balance = *credits;
    if (!classes) return snapshot;
    for (const auto& entry : *classes) {
        const auto key = entry.value_exact<std::string>();
        if (!key || !snapshot.classes.insert(*key).second)
            throw std::runtime_error("Invalid profile class list.");
    }
    return snapshot;
}

LO_Result claim_legacy(uintptr_t site, uint64_t site_key, std::string_view save_id,
                       const Parcels& parcels, const std::filesystem::path& player_directory,
                       const ProfileSnapshot& snapshot) {
    if (!ready || save_id.empty() || !snapshot.has_legacy_land(site_key)) return LO_UNAVAILABLE;
    if (snapshot.legacy_claimed(site_key)) return LO_CONFLICT;
    std::vector<Change> changes{{claim_token(site_key, save_id), {}}};
    for (const auto& parcel : parcels.entries) {
        const auto owner = snapshot.ownership(site_key, parcel.id, {});
        const auto resale = snapshot.resale_override(site_key, parcel.id, {});
        if (owner == Owner::invalid || resale == ResaleOverride::invalid) return LO_CONFLICT;
        if (owner != Owner::missing && snapshot.ownership(site_key, parcel.id, save_id) == Owner::missing) {
            const bool owned = owner == Owner::owned;
            changes.push_back({token(site_key, parcel.id, owned, save_id),
                               token(site_key, parcel.id, !owned, save_id)});
        }
        if (resale != ResaleOverride::missing && snapshot.resale_override(site_key, parcel.id, save_id) == ResaleOverride::missing) {
            Change change{resale_token(site_key, parcel.id, resale, save_id), {}};
            changes.push_back(std::move(change));
        }
    }
    auto& balance = *reinterpret_cast<double*>(site + balance_offset);
    return commit_changes(site + classes_offset, balance, balance, changes, player_directory, &snapshot.contents);
}

LO_Result commit(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id,
                 Owner previous, bool owned,
                 double balance, const std::filesystem::path& player_directory) {
    if (!ready || save_id.empty() || previous == Owner::invalid) return LO_UNAVAILABLE;
    const auto set = site + classes_offset;
    Change change{token(site_key, parcel, owned, save_id), token(site_key, parcel, !owned, save_id)};
    change.old_node = find(set, change.obsolete);
    if ((previous == Owner::missing) != (change.old_node == 0)) return LO_CONFLICT;
    std::vector<Change> changes;
    changes.push_back(std::move(change));
    return commit_changes(set, *reinterpret_cast<double*>(site + balance_offset), balance, changes, player_directory, nullptr);
}

std::string work_fine_marker(std::string_view save_id, std::string_view window_id) {
    return std::string(fine_prefix) + std::string(save_id) + ':' + std::string(window_id);
}

bool work_fine_paid(uintptr_t site, std::string_view save_id, std::string_view window_id) {
    return ready && find(site + classes_offset, work_fine_marker(save_id, window_id));
}

LO_Result charge_work_fine(uintptr_t site, std::string_view save_id, std::string_view window_id,
                           double amount, const std::filesystem::path& player_directory) {
    if (!ready || save_id.empty() || window_id.empty()) return LO_UNAVAILABLE;
    const auto set = site + classes_offset;
    const auto marker = work_fine_marker(save_id, window_id);
    if (find(set, marker)) return LO_ALREADY_SET;
    auto& balance = *reinterpret_cast<double*>(site + balance_offset);
    const double result = balance - amount;
    if (!std::isfinite(result) || amount <= 0.0 || std::abs(balance - result - amount) > 0.005)
        return LO_BALANCE_RANGE;
    std::vector<Change> changes{{marker, {}}};
    return commit_changes(set, balance, result, changes, player_directory, nullptr);
}

LO_Result commit_resale(uintptr_t site, uint64_t site_key, ParcelId parcel, std::string_view save_id,
                        std::optional<bool> allowed,
                        const std::filesystem::path& player_directory) {
    if (!ready || pending || save_id.empty()) return LO_UNAVAILABLE;
    const auto previous = resale_override(site, site_key, parcel, save_id);
    if (previous == ResaleOverride::invalid) return LO_CONFLICT;
    const auto desired = !allowed ? ResaleOverride::authored :
        *allowed ? ResaleOverride::allowed : ResaleOverride::denied;
    const auto snapshot = read_profile(player_directory);
    if (snapshot.resale_override(site_key, parcel, save_id) != previous) return LO_CONFLICT;
    if (previous == desired) return LO_ALREADY_SET;

    const auto set = site + classes_offset;
    const auto obsolete = previous != ResaleOverride::missing ? previous :
        desired == ResaleOverride::denied ? ResaleOverride::allowed : ResaleOverride::denied;
    Change change{resale_token(site_key, parcel, desired, save_id), resale_token(site_key, parcel, obsolete, save_id)};
    // Clearing uses a profile marker for "follow author", so replacement and
    // rollback use the same native set operation as other parcel changes.
    for (const auto value : resale_states) {
        if (value != desired && value != obsolete) change.alternate = resale_token(site_key, parcel, value, save_id);
    }
    change.old_node = find(set, change.obsolete);
    if ((previous == ResaleOverride::missing) != (change.old_node == 0)) return LO_CONFLICT;
    std::vector<Change> changes;
    changes.push_back(std::move(change));
    auto& credits = *reinterpret_cast<double*>(site + balance_offset);
    return commit_changes(set, credits, credits, changes, player_directory, &snapshot.contents);
}

bool install(const MLApi& loader) {
    if (loader.version < 3 || !loader.game || !loader.game_id || !loader.HookCall ||
        std::strcmp(loader.game_id, "8bc760ee0dcf") != 0) return false;
    if (!signature(loader, 0xD01150, std::array<uint8_t, 12>{0x41,0x55,0x41,0x54,0x55,0x57,0x56,0x53,0x48,0x83,0xEC,0x28}) ||
        !signature(loader, 0xD06990, std::array<uint8_t, 16>{0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x55,0x57,0x56,0x53,0x48,0x83,0xEC,0x28}) ||
        !signature(loader, 0x1CECF50, std::array<uint8_t, 12>{0x53,0x4C,0x8B,0x51,0x10,0x4C,0x8B,0x49,0x18,0x49,0x89,0xCB}) ||
        !signature(loader, 0x1CE8170, std::array<uint8_t, 8>{0x48,0x8B,0x41,0x18,0x48,0x85,0xC0,0x74}) ||
        !signature(loader, 0x1CE80C0, std::array<uint8_t, 8>{0x8B,0x01,0x85,0xC0,0x75,0x0A,0x48,0x8B}) ||
        !signature(loader, 0x1CB3910, std::array<uint8_t, 10>{0x48,0x8B,0x01,0x48,0x83,0xC1,0x10,0x48,0x39,0xC8}) ||
        !signature(loader, 0x1CFA990, std::array<uint8_t, 5>{0xE9,0xDB,0xFF,0xFF,0xFF}) ||
        !signature(loader, 0xB6EA10, std::array<uint8_t, 13>{0x56,0x53,0x48,0x83,0xEC,0x68,0x48,0x89,0xCA,0xC5,0xF9,0x10,0xD1}) ||
        !signature(loader, 0x8ADAF3, std::array<uint8_t, 9>{0xE8,0x88,0x23,0x12,0x01,0x85,0xC0,0x0F,0x85}) ||
        !signature(loader, 0x8ADB38, std::array<uint8_t, 9>{0xE8,0x93,0xF8,0xFF,0xFF,0x89,0xC6,0x84,0xC0}) ||
        !signature(loader, 0x1C693FF, std::array<uint8_t, 11>{0x41,0xB8,0x03,0x00,0x00,0x00,0xFF,0x15,0x4D,0xB9,0x65})) return false;
    api = &loader;
    native = {
        reinterpret_cast<Find>(loader.game + 0xD01150),
        reinterpret_cast<Insert>(loader.game + 0xD06990),
        reinterpret_cast<Neighbor>(loader.game + 0x1CE8170),
        reinterpret_cast<Neighbor>(loader.game + 0x1CE80C0),
        reinterpret_cast<Unlink>(loader.game + 0x1CECF50),
        reinterpret_cast<ReleaseString>(loader.game + 0x1CB3910),
        reinterpret_cast<ReleaseNode>(loader.game + 0x1CFA990),
        reinterpret_cast<SaveProfile>(loader.game + 0xB6EA10),
    };
    ready = loader.HookCall(mod_id, 0xB6EA59, 0x8AD9A0, reinterpret_cast<void*>(&write_profile), &stock_write) != 0;
    return ready;
}

}
