#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "parcels.hpp"
#include "parcel_geometry.hpp"
#include <toml.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace land_ownership {
namespace fs = std::filesystem;
namespace {

constexpr double max_coordinate = 10'000'000.0;
constexpr double min_edge_squared = 0.0001;
constexpr double epsilon = 1e-8;
constexpr size_t max_file_bytes = 2 * 1024 * 1024;

double cross(Point a, Point b, Point c) {
    return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
}

int orientation(Point a, Point b, Point c) {
    const double amount = cross(a, b, c);
    if (amount > epsilon) return 1;
    if (amount < -epsilon) return -1;
    return 0;
}

bool on_segment(Point a, Point b, Point p) {
    return orientation(a, b, p) == 0 &&
           p.x >= std::min(a.x, b.x) - epsilon && p.x <= std::max(a.x, b.x) + epsilon &&
           p.z >= std::min(a.z, b.z) - epsilon && p.z <= std::max(a.z, b.z) + epsilon;
}

bool intersects(Point a, Point b, Point c, Point d) {
    const int abc = orientation(a, b, c);
    const int abd = orientation(a, b, d);
    const int cda = orientation(c, d, a);
    const int cdb = orientation(c, d, b);
    return (abc * abd < 0 && cda * cdb < 0) ||
           on_segment(a, b, c) || on_segment(a, b, d) || on_segment(c, d, a) || on_segment(c, d, b);
}

bool local_site_layout(const fs::path& site, const fs::path& root) {
    if (!site.is_absolute() || !root.is_absolute() ||
        _wcsicmp(site.extension().c_str(), L".toml") != 0 ||
        _wcsicmp(site.stem().c_str(), site.parent_path().filename().c_str()) != 0)
        return false;
    auto part = site.begin();
    for (const auto& component : root) {
        if (part == site.end() || _wcsicmp(part->c_str(), component.c_str()) != 0) return false;
        ++part;
    }
    if (part == site.end() || ++part == site.end() || _wcsicmp(part->c_str(), L"sites") != 0)
        return false;
    return ++part != site.end() && ++part != site.end() && ++part == site.end();
}

std::string read_sidecar(const fs::path& path) {
    const auto status = fs::symlink_status(path);
    if (!fs::exists(status)) return {};
    if (!fs::is_regular_file(status))
        throw std::runtime_error("The parcel file is not a regular file.");
    const auto size = fs::file_size(path);
    if (size == 0 || size > max_file_bytes)
        throw std::runtime_error("Parcel file is empty, too large, or is not a regular file.");

    std::ifstream input(path, std::ios::binary);
    std::string data(static_cast<size_t>(size), '\0');
    if (!input.read(data.data(), static_cast<std::streamsize>(data.size())) ||
        input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("Could not read the parcel file.");
    return data;
}

double coordinate(const toml::node& node) {
    if (auto integer = node.value_exact<std::int64_t>()) return static_cast<double>(*integer);
    return node.value_exact<double>().value_or(std::numeric_limits<double>::quiet_NaN());
}

Parcels parse(const std::string& contents) {
    if (contents.empty()) return {};
    const auto table = toml::parse(contents);
    if (table["format"].value_exact<std::int64_t>().value_or(0) != 1)
        throw std::runtime_error("Unsupported parcel file format.");
    const auto next_id = table["next_id"].value_exact<std::int64_t>().value_or(0);
    const auto* rows = table["parcels"].as_array();
    if (next_id <= 0 || next_id > std::numeric_limits<ParcelId>::max() ||
        !rows || rows->size() > max_parcels)
        throw std::runtime_error("Invalid parcel file header.");

    Parcels parcels{static_cast<ParcelId>(next_id), {}};
    if (const auto* field = table.get("work_policy")) {
        const auto token = field->value_exact<std::string_view>();
        const auto option = std::find_if(work_policies.begin(), work_policies.end(), [&](const auto& choice) {
            return token && *token == choice.setting;
        });
        if (option == work_policies.end()) throw std::runtime_error("Invalid map work policy.");
        parcels.work_policy = option->policy;
    }
    if (const auto* field = table.get("fine_rates")) {
        const auto* rates = field->as_table();
        if (!rates) throw std::runtime_error("Invalid five-minute fine settings.");
        for (const auto& setting : fine_rate_settings) {
            if (const auto* entry = rates->get(setting.key)) {
                const auto amount = entry->value<double>();
                if (!amount || !valid_fine_rate(*amount, setting))
                    throw std::runtime_error("Invalid five-minute fine rate.");
                parcels.fine_rates.*setting.value = *amount;
            }
        }
    }
    std::unordered_set<ParcelId> ids;
    for (const auto& row : *rows) {
        const auto* entry = row.as_table();
        if (!entry) throw std::runtime_error("Invalid parcel entry.");
        const auto id = (*entry)["id"].value_exact<std::int64_t>().value_or(0);
        const auto owned = (*entry)["starts_player_owned"].value_exact<bool>();
        const auto* corners = (*entry)["boundary"].as_array();
        if (id <= 0 || id >= next_id || !ids.insert(static_cast<ParcelId>(id)).second ||
            !owned || !corners || corners->size() > max_corners)
            throw std::runtime_error("Invalid or duplicate parcel entry.");

        Boundary boundary;
        for (const auto& corner : *corners) {
            const auto* pair = corner.as_array();
            if (!pair || pair->size() != 2) throw std::runtime_error("Invalid parcel corner.");
            boundary.push_back({coordinate((*pair)[0]), coordinate((*pair)[1])});
        }
        if (const auto error = boundary_error(boundary)) throw std::runtime_error(error);
        Parcel parcel{static_cast<ParcelId>(id), *owned, std::move(boundary)};
        if (const auto* value = entry->get("value")) {
            parcel.value = value->value_exact<ParcelValue>();
            if (!parcel.value || *parcel.value < 0)
                throw std::runtime_error("Parcel " + std::to_string(id) + " has an invalid value.");
        }
        if (const auto* availability = entry->get("sale_availability")) {
            const auto token = availability->value_exact<std::string_view>();
            const auto option = std::find_if(sale_options.begin(), sale_options.end(),
                [token](const SaleOption& choice) { return token && *token == choice.token; });
            if (option == sale_options.end())
                throw std::runtime_error("Parcel " + std::to_string(id) + " has unsupported sale availability.");
            parcel.sale_availability = option->mode;
        }
        if (const auto* resale = entry->get("allow_resale")) {
            parcel.allow_resale = resale->value_exact<bool>();
            if (!parcel.allow_resale.has_value())
                throw std::runtime_error("Parcel " + std::to_string(id) + " has an invalid resale setting.");
        }
        parcels.entries.push_back(std::move(parcel));
    }
    return parcels;
}

std::string serialize(const Parcels& parcels) {
    if (parcels.entries.size() > max_parcels || parcels.next_id <= 0)
        throw std::runtime_error("Invalid parcel list.");
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10) << std::boolalpha;
    out << "format = 1\nnext_id = " << parcels.next_id << '\n';
    if (parcels.entries.empty()) out << "parcels = []\n";
    if (parcels.work_policy != WorkPolicy::allow) {
        const auto& option = work_policy_option(parcels.work_policy);
        if (option.policy != parcels.work_policy) throw std::runtime_error("Invalid map work policy.");
        out << "work_policy = \"" << option.setting << "\"\n";
    }
    bool fine_table = false;
    for (const auto& setting : fine_rate_settings) {
        const double rate = parcels.fine_rates.*setting.value;
        if (!valid_fine_rate(rate, setting)) throw std::runtime_error("Invalid five-minute fine rate.");
        if (rate == FineRates{}.*setting.value) continue;
        if (!fine_table) out << "\n[fine_rates]\n";
        fine_table = true;
        out << setting.key << " = " << rate << '\n';
    }
    std::unordered_set<ParcelId> ids;
    for (const auto& parcel : parcels.entries) {
        if (parcel.id <= 0 || parcel.id >= parcels.next_id || !ids.insert(parcel.id).second)
            throw std::runtime_error("Invalid or duplicate parcel ID.");
        if (const auto error = boundary_error(parcel.boundary)) throw std::runtime_error(error);
        out << "\n[[parcels]]\nid = " << parcel.id << "\nstarts_player_owned = " << parcel.starts_player_owned << '\n';
        if (parcel.value) {
            if (*parcel.value < 0) throw std::runtime_error("Invalid parcel value.");
            out << "value = " << *parcel.value << '\n';
        }
        if (parcel.sale_availability != SaleAvailability::never) {
            const auto option = std::find_if(sale_options.begin(), sale_options.end(),
                [&parcel](const SaleOption& choice) { return parcel.sale_availability == choice.mode; });
            if (option == sale_options.end()) throw std::runtime_error("Unsupported parcel sale availability.");
            out << "sale_availability = \"" << option->token << "\"\n";
        }
        if (parcel.allow_resale.has_value()) out << "allow_resale = " << *parcel.allow_resale << '\n';
        out << "boundary = [\n";
        for (const Point corner : parcel.boundary) out << "  [" << corner.x << ", " << corner.z << "],\n";
        out << "]\n";
    }
    return out.str();
}

class FileHandle {
public:
    explicit FileHandle(HANDLE handle) : handle_(handle) {}
    ~FileHandle() { close(); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;

    bool valid() const { return handle_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return handle_; }
    void close() {
        if (valid()) CloseHandle(std::exchange(handle_, INVALID_HANDLE_VALUE));
    }

private:
    HANDLE handle_;
};

void replace_sidecar(const fs::path& path, const std::string& before, const std::string& after) {
    auto lock_path = path;
    lock_path += L".lock";
    const FileHandle lock(CreateFileW(lock_path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (!lock.valid()) throw std::runtime_error("Could not lock the parcel file. Check folder access and retry.");
    if (read_sidecar(path) != before)
        throw std::runtime_error("The parcel file changed on disk. Reopen the site to load the newer version.");

    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()) + L".tmp";
    FileHandle output(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!output.valid()) throw std::runtime_error("Could not create a temporary parcel file.");
    DWORD written = 0;
    const bool complete = WriteFile(output.get(), after.data(), static_cast<DWORD>(after.size()), &written, nullptr)
                         && written == after.size() && FlushFileBuffers(output.get());
    output.close();
    if (complete && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return;
    DeleteFileW(temp.c_str());
    throw std::runtime_error("Could not save parcels. Check folder access and retry.");
}

}

bool Bounds::contains(Point point) const {
    return point.x >= min.x && point.x <= max.x && point.z >= min.z && point.z <= max.z;
}

const char* boundary_error(const Boundary& boundary) {
    const size_t count = boundary.size();
    if (count < 3 || count > max_corners) return "Use between 3 and 64 corners.";
    for (const Point p : boundary) {
        if (!std::isfinite(p.x) || !std::isfinite(p.z) ||
            std::abs(p.x) > max_coordinate || std::abs(p.z) > max_coordinate)
            return "A parcel corner is outside the supported coordinate range.";
    }
    double area_twice = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const Point a = boundary[i];
        const Point b = boundary[(i + 1) % count];
        const Point c = boundary[(i + 2) % count];
        const double dx = b.x - a.x;
        const double dz = b.z - a.z;
        if (dx * dx + dz * dz < min_edge_squared) return "Separate neighboring corners by at least 1 cm.";
        if (on_segment(a, b, c) || on_segment(b, c, a)) return "A parcel edge doubles back.";
        area_twice += cross(boundary.front(), a, b);
        for (size_t j = i + 2; j < count; ++j) {
            if (i == 0 && j + 1 == count) continue;
            if (intersects(a, b, boundary[j], boundary[(j + 1) % count])) return "Parcel edges cross or touch.";
        }
    }
    if (std::abs(area_twice) <= 2 * min_edge_squared) return "The boundary must enclose an area.";
    return nullptr;
}

bool contains(const Boundary& boundary, Point point) {
    bool inside = false;
    for (size_t i = 0; i < boundary.size(); ++i) {
        const Point a = boundary[i];
        const Point b = boundary[(i + 1) % boundary.size()];
        if (on_segment(a, b, point)) return true;
        if ((a.z > point.z) != (b.z > point.z) &&
            point.x < (b.x - a.x) * (point.z - a.z) / (b.z - a.z) + a.x)
            inside = !inside;
    }
    return inside;
}

ParcelId Parcels::add(Boundary boundary) {
    if (const auto error = boundary_error(boundary)) throw std::runtime_error(error);
    if (entries.size() >= max_parcels || next_id == std::numeric_limits<ParcelId>::max())
        throw std::runtime_error("The map has reached its parcel limit.");
    if (overlapping_parcel(*this, boundary)) throw std::runtime_error("This boundary overlaps another parcel.");
    entries.push_back({next_id, false, std::move(boundary)});
    return next_id++;
}

bool SiteFile::is_local(const fs::path& native_site, const fs::path& local_root) {
    return local_site_layout(native_site, local_root);
}

SiteFile SiteFile::open(const fs::path& native_site, const fs::path& local_root) {
    if (!local_site_layout(native_site, local_root))
        throw std::runtime_error("Open a saved local site to author parcels.");
    const auto site = fs::canonical(native_site);
    if (!local_site_layout(site, fs::canonical(local_root)) || !fs::is_regular_file(site) ||
        fs::is_symlink(fs::symlink_status(native_site)))
        throw std::runtime_error("Open a regular local site file to author parcels.");
    auto sidecar_path = site;
    sidecar_path.replace_extension(L".land-ownership.toml");
    auto contents = read_sidecar(sidecar_path);
    auto parcels = parse(contents);
    return {std::move(sidecar_path), std::move(contents), std::move(parcels)};
}

void SiteFile::save() {
    auto contents = serialize(parcels);
    replace_sidecar(sidecar, saved_contents, contents);
    saved_contents = std::move(contents);
}

}
