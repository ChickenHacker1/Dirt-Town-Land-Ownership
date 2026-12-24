#include "violations.hpp"
#include "runtime_save.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace land_ownership {
namespace {

constexpr size_t rows_per_record = 1024;

template<class T>
T read_number(std::string_view text) {
    T value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
        throw std::runtime_error("Invalid land violation record.");
    return value;
}

std::string_view take(std::string_view& text, char delimiter) {
    const auto separator = text.find(delimiter);
    if (separator == text.npos) throw std::runtime_error("Incomplete land violation record.");
    const auto value = text.substr(0, separator);
    text.remove_prefix(separator + 1);
    return value;
}

void append_volume(std::string& row, double volume) {
    char number[48]{};
    const auto result = std::to_chars(number, number + sizeof(number), volume,
                                      std::chars_format::general, std::numeric_limits<double>::max_digits10);
    if (result.ec != std::errc{}) throw std::runtime_error("Could not save a land violation volume.");
    row.append(number, result.ptr);
}

}

void WorkWindow::record(uint32_t tick, uint32_t cell, ParcelId parcel, double volume, bool denied) {
    if (!std::isfinite(volume) || std::abs(volume) < negligible_volume) return;
    const auto found = cells.find(cell);
    if (found == cells.end()) {
        if (!denied) return;
        if (id.empty()) {
            id = new_save_identity(false).id;
            started = tick;
        }
        cells.emplace(cell, Change{parcel, volume});
        return;
    }
    auto& before = found->second.volume;
    if (!denied) volume = before > 0 ? std::clamp(volume, -before, 0.0) : std::clamp(volume, 0.0, -before);
    before += volume;
    if (std::abs(before) < negligible_volume) cells.erase(found);
}

bool WorkWindow::due(uint32_t tick) const {
    return !id.empty() && tick - started >= fine_window_ticks;
}

double WorkWindow::assess(const FineRates& rates) const {
    struct Totals { double cut = 0; double fill = 0; };
    std::map<ParcelId, Totals> totals;
    for (const auto& [cell, change] : cells) {
        auto& parcel = totals[change.parcel];
        if (change.volume < 0) parcel.cut -= change.volume;
        else parcel.fill += change.volume;
    }
    double amount = 0;
    for (const auto& [parcel_id, parcel] : totals) amount += rates.assess(parcel.cut) + rates.assess(parcel.fill);
    return (std::min)(fine_limit, amount);
}

std::vector<std::string> WorkWindow::save(uint64_t site_key) const {
    std::vector<std::string> rows;
    if (id.empty()) return rows;
    const std::string prefix = std::string(work_record_prefix) + std::to_string(site_key) + ':' + id + ':' +
        std::to_string(started) + ':';
    rows.push_back(prefix + "cells:");
    size_t count = 0;
    for (const auto& [cell, change] : cells) {
        if (count != 0 && count % rows_per_record == 0) rows.push_back(prefix + "cells:");
        auto& row = rows.back();
        row += std::to_string(cell) + '/' + std::to_string(change.parcel) + '/';
        append_volume(row, change.volume);
        row += ',';
        ++count;
    }
    return rows;
}

void WorkWindow::restore(uint64_t site_key, std::string_view row) {
    if (row.substr(0, work_record_prefix.size()) != work_record_prefix)
        throw std::runtime_error("Unsupported land violation record.");
    row.remove_prefix(work_record_prefix.size());
    if (read_number<uint64_t>(take(row, ':')) != site_key)
        throw std::runtime_error("The land violation record belongs to another site.");
    const auto saved_id = take(row, ':');
    const auto tick = read_number<uint32_t>(take(row, ':'));
    if (saved_id.size() != save_id_length || saved_id.find_first_not_of("0123456789abcdef") != saved_id.npos ||
        (!id.empty() && (saved_id != id || tick != started)))
        throw std::runtime_error("Conflicting land violation records.");
    id = std::string(saved_id);
    started = tick;
    if (take(row, ':') != "cells") throw std::runtime_error("Unknown land violation record.");
    for (size_t count = 0; !row.empty(); ++count) {
        if (count == rows_per_record) throw std::runtime_error("Too many cells in a land violation record.");
        const auto cell = read_number<uint32_t>(take(row, '/'));
        const auto parcel = read_number<ParcelId>(take(row, '/'));
        const auto volume = read_number<double>(take(row, ','));
        if (parcel <= 0 || !std::isfinite(volume) || std::abs(volume) < negligible_volume ||
            !cells.emplace(cell, Change{parcel, volume}).second)
            throw std::runtime_error("Invalid land violation cell.");
    }
}

void JobSiteChanges::record(uint32_t cell, Change edit) {
    if (!std::isfinite(edit.depth) || std::abs(edit.depth) < negligible_volume) return;
    const auto [found, inserted] = cells.try_emplace(cell, edit);
    auto& change = found->second;
    if (!inserted && change.parcel == edit.parcel) change.depth += edit.depth;
    else if (!inserted) change = edit;
    if (std::abs(change.depth) < negligible_volume) cells.erase(found);
}

std::vector<LO_JobRepair> JobSiteChanges::inspect(const std::set<ParcelId>& parcels) const {
    constexpr double height_tolerance = 0.05;
    constexpr double deep_change = 0.25;
    constexpr double deep_area_tolerance = 1.0;
    struct Quantities { double remove = 0; double refill = 0; };
    struct Patch { LO_JobRepair repair{}; Quantities deep_area; };
    std::map<ParcelId, Quantities> totals;
    std::map<std::pair<ParcelId, uint32_t>, Patch> patches;
    for (const auto& [cell, change] : cells) {
        const double depth = std::abs(change.depth);
        if (depth <= height_tolerance || !parcels.count(change.parcel)) continue;
        const double area = change.size * change.size;
        const double volume = (depth - height_tolerance) * area;
        auto& total = totals[change.parcel];
        const auto center = change.center;
        const double half = change.size / 2.0;
        const LO_Point min{center.x - half, center.z - half}, max{center.x + half, center.z + half};
        const auto [it, inserted] = patches.try_emplace({change.parcel, change.block},
            Patch{{change.parcel, min, max, 0, 0}, {}});
        auto& patch = it->second;
        auto& repair = patch.repair;
        if (!inserted) {
            repair.min = {(std::min)(repair.min.x, min.x), (std::min)(repair.min.z, min.z)};
            repair.max = {(std::max)(repair.max.x, max.x), (std::max)(repair.max.z, max.z)};
        }
        if (change.depth > 0) {
            repair.remove_m3 += volume;
            total.remove += volume;
            if (depth > deep_change) patch.deep_area.remove += area;
        } else {
            repair.refill_m3 += volume;
            total.refill += volume;
            if (depth > deep_change) patch.deep_area.refill += area;
        }
    }
    std::vector<LO_JobRepair> repairs;
    for (auto& [key, patch] : patches) {
        const auto& total = totals.at(key.first);
        auto& repair = patch.repair;
        if (total.remove <= job_volume_tolerance && patch.deep_area.remove < deep_area_tolerance) repair.remove_m3 = 0;
        if (total.refill <= job_volume_tolerance && patch.deep_area.refill < deep_area_tolerance) repair.refill_m3 = 0;
        if (repair.remove_m3 > 0 || repair.refill_m3 > 0) repairs.push_back(repair);
    }
    return repairs;
}

int64_t legacy_job_penalty(const LO_JobRepair* repairs, uint32_t count, double volume_allowance, void*) {
    if (!count) return 0;
    struct Volumes { double remove = 0; double refill = 0; };
    std::map<ParcelId, Volumes> volumes;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& repair = repairs[i];
        auto& parcel = volumes[repair.parcel];
        parcel.remove += repair.remove_m3;
        parcel.refill += repair.refill_m3;
    }
    double excess = 0;
    for (const auto& [parcel, volume] : volumes) {
        excess += (std::max)(0.0, volume.remove - volume_allowance);
        excess += (std::max)(0.0, volume.refill - volume_allowance);
    }
    return static_cast<int64_t>(std::clamp(std::round(excess * 250.0), 500.0, fine_limit));
}

std::vector<std::string> JobSiteChanges::save(uint64_t site_key) const {
    std::vector<std::string> rows;
    const auto prefix = std::string(job_repair_prefix) + std::to_string(site_key) + ':';
    size_t count = 0;
    for (const auto& [cell, change] : cells) {
        if (count++ % rows_per_record == 0) rows.push_back(prefix);
        auto& row = rows.back();
        row += std::to_string(cell) + '/' + std::to_string(change.parcel) + '/' + std::to_string(change.block);
        for (const auto value : {change.center.x, change.center.z, change.size, change.depth}) {
            row += '/';
            append_volume(row, value);
        }
        row += ',';
    }
    return rows;
}

void JobSiteChanges::restore(uint64_t site_key, std::string_view row) {
    if (row.substr(0, job_repair_prefix.size()) != job_repair_prefix)
        throw std::runtime_error("Unsupported job-site repair record.");
    row.remove_prefix(job_repair_prefix.size());
    if (read_number<uint64_t>(take(row, ':')) != site_key)
        throw std::runtime_error("The job-site repair record belongs to another site.");
    for (size_t count = 0; !row.empty(); ++count) {
        if (count == rows_per_record) throw std::runtime_error("Too many cells in a job-site repair record.");
        const auto cell = read_number<uint32_t>(take(row, '/'));
        Change change{read_number<ParcelId>(take(row, '/')), read_number<uint32_t>(take(row, '/')),
                      {read_number<double>(take(row, '/')), read_number<double>(take(row, '/'))},
                      read_number<double>(take(row, '/')), read_number<double>(take(row, ','))};
        if (change.parcel <= 0 || !std::isfinite(change.center.x) || !std::isfinite(change.center.z) ||
            !std::isfinite(change.size) || change.size <= 0 || !std::isfinite(change.depth) ||
            !cells.emplace(cell, change).second)
            throw std::runtime_error("Invalid job-site repair cell.");
    }
}

}
