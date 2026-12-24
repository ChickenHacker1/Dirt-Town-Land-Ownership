#include "native_work.hpp"
#include "runtime.hpp"

#include <modloader.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

namespace land_ownership::work {
namespace {

constexpr char mod_id[] = "land_ownership";
constexpr uintptr_t terrain_offset = 0x3978;
constexpr uintptr_t tick_offset = 0x174BC;
constexpr uintptr_t grain_placement_flags_offset = 0x265C0;
constexpr uint32_t cut_layers = 0x90B990;
constexpr uint32_t cut_edit = 0x914620;
constexpr uint32_t fill_edit = 0x9149C0;
constexpr uint32_t ground_height_data = 0x8F9FB0;
constexpr uint32_t grain_placement_test = 0x8FB0B0;
constexpr uint32_t settle_grains = 0xF1BA80;
constexpr uint32_t native_allocate = 0x1CFA9F0;

struct Column {
    float base;
    uint32_t properties[3];
    float layers[4];
};
static_assert(sizeof(Column) == 32);

struct FillCell { uint32_t index; int32_t sheet; uint32_t local; };

template<class T>
struct Range { T* begin; size_t count, capacity; };

template<class T>
T field(uintptr_t address, size_t offset) {
    return *reinterpret_cast<const T*>(address + offset);
}

using ReadColumn = const Column* (*)(uintptr_t, uint32_t);
using Allocate = Column* (*)(size_t);
using CutLayers = void (*)(uintptr_t, uint32_t, Range<Column>*);
using CutEdit = void (*)(uintptr_t, uint32_t, const Column*);
using FillEdit = void (*)(uintptr_t, const FillCell*, const Column*);
using GrainTest = bool (*)(uintptr_t, uint32_t);
using Settle = void (*)(uintptr_t);

const MLApi* api = nullptr;
bool installed = false;
ReadColumn read_column;
Allocate allocate;
thread_local Site* current = nullptr;

std::array<void*, 2> original_cut_layers{};
std::array<void*, 3> original_cut_edit{};
std::array<void*, 2> original_fill_edit{};
std::array<void*, 3> original_grain_test{};
void* original_settle;

struct Settlement {
    std::vector<std::pair<uint8_t*, uint8_t>> flags;
    ~Settlement() { for (const auto& [flag, value] : flags) *flag = value; }
};
thread_local Settlement* settlement = nullptr;

struct Target {
    ParcelId parcel = 0;
    bool denied = false;
    double area = 0;
    uint32_t tick = 0;
    bool inspect = false;
    uint32_t block = 0;
    Point center{};
    double size = 0;
};

Target target(uintptr_t terrain, uint32_t cell) {
    if (!installed || !current || !current->land ||
        (current->policy == WorkPolicy::allow && current->land->job_terrain.empty()) ||
        current->areas.empty() || terrain != current->land->site + terrain_offset) return {};
    const auto width = field<uint32_t>(terrain, 0x9C);
    const auto height = field<uint32_t>(terrain, 0xA0);
    const double size = field<float>(terrain, 0xAC);
    if (width == 0 || width > 65535 || height == 0 || height > 65535 || uint64_t(cell) >= uint64_t(width) * height ||
        !std::isfinite(size) || size <= 0) return {};
    const auto tick = field<uint32_t>(current->land->site, tick_offset);
    const uint32_t x = cell % width, z = cell / width;
    const double origin_x = field<int32_t>(terrain, 0xBC), origin_z = field<int32_t>(terrain, 0xC0);
    const Point point{(origin_x + x + 0.5) * size, (origin_z + z + 0.5) * size};
    const Point block_start{(origin_x + (x / 32) * 32) * size, (origin_z + (z / 32) * 32) * size};
    const Bounds block_bounds{block_start, {block_start.x + size * 32, block_start.z + size * 32}};
    const uint32_t block = z / 32 * ((width + 31) / 32) + x / 32;
    try {
        if (const auto* area = current->area(tick, block, block_bounds, point)) {
            const auto id = area->parcel->id;
            bool inspect = false;
            if (area->job_access) {
                const auto& footprints = current->land->job_terrain.at(id);
                inspect = std::none_of(footprints.begin(), footprints.end(),
                    [point](const auto& shape) { return shape.contains(point); });
            }
            return {id, area->denied, size * size, tick, inspect, block, point, size};
        }
    } catch (const std::exception& error) {
        if (!current->measurement_warning && api->Log)
            api->Log(mod_id, "Could not check parcel work access: %s", error.what());
        current->measurement_warning = true;
    }
    return {};
}

bool blocked(const Target& work) {
    if (!work.denied || current->policy != WorkPolicy::block) return false;
    if (!current->blocked_at || work.tick - *current->blocked_at >= 3 * 60) {
        current->blocked_at = work.tick;
        if (api->Toast) api->Toast("You need permission to work on this parcel.");
    }
    return true;
}

bool measured(const Target& work, uint32_t cell) {
    return work.parcel && current->policy == WorkPolicy::fine &&
        (work.denied || current->window.cells.count(cell) != 0);
}

double surface(const Column* column) {
    if (!column) return NAN;
    double height = column->base;
    for (const auto layer : column->layers) height += layer;
    return height;
}

void observe(const Target& work, uint32_t cell, double before, double after) {
    try {
        const bool waiting = !current->window.id.empty();
        current->window.record(work.tick, cell, work.parcel, (after - before) * work.area, work.denied);
        if (!waiting && !current->window.id.empty() && api->Toast)
            api->Toast("Unauthorized land work. Restore the affected ground within 5 minutes to avoid a fine.");
    } catch (const std::exception& error) {
        if (current->measurement_warning) return;
        current->measurement_warning = true;
        if (api->Log) api->Log(mod_id, "Could not measure unauthorized land work: %s", error.what());
    }
}

void observe_job(const Target& work, uint32_t cell, double before, double after) {
    try {
        current->land->job_changes.record(cell, {work.parcel, work.block, work.center, work.size, after - before});
    } catch (const std::exception& error) {
        current->land->job_measurement_failed = true;
        if (!current->measurement_warning && api->Log)
            api->Log(mod_id, "Could not record job-site terrain: %s", error.what());
        current->measurement_warning = true;
    }
}

template<size_t I>
void check_cut_layers(uintptr_t terrain, uint32_t cell, Range<Column>* layers) {
    reinterpret_cast<CutLayers>(original_cut_layers[I])(terrain, cell, layers);
    if (layers->count != 0 || !current || current->policy != WorkPolicy::block ||
        !blocked(target(terrain, cell))) return;
    // The tool's native preflight skips a column with sheet layers. Provide a
    // single placeholder in this scratch list so the tool backs out before
    // changing the ground or crediting the bucket with material.
    if (layers->capacity == 0) {
        layers->begin = allocate(sizeof(Column));
        layers->capacity = 1;
    }
    layers->begin[0] = {};
    layers->count = 1;
}

template<size_t I>
void apply_cut(uintptr_t terrain, uint32_t cell, const Column* column) {
    const auto work = target(terrain, cell);
    if (blocked(work)) return;
    const bool fine = measured(work, cell);
    const bool track = fine || work.inspect;
    const double before = track ? surface(read_column(terrain, cell)) : 0;
    reinterpret_cast<CutEdit>(original_cut_edit[I])(terrain, cell, column);
    if (track) {
        const double after = surface(read_column(terrain, cell));
        if (fine) observe(work, cell, before, after);
        if (work.inspect) observe_job(work, cell, before, after);
    }
}

const Column* fill_column(uintptr_t terrain, const FillCell& cell) {
    if (cell.sheet < 0) return read_column(terrain, cell.index);
    const auto width = field<uint32_t>(terrain, 0x9C);
    const auto block = (cell.index / width / 32) * field<uint32_t>(terrain, 0xA4) + (cell.index % width / 32);
    const auto* sheets = field<const Range<uint32_t>*>(terrain, 0x238);
    const auto* columns = field<const Column*>(terrain, 0x270);
    if (!sheets || !columns || cell.local >= 1024) return nullptr;
    const auto& range = sheets[block];
    if (!range.begin || static_cast<size_t>(cell.sheet) >= range.count) return nullptr;
    return columns + size_t(range.begin[cell.sheet]) * 1024 + cell.local;
}

template<size_t I>
void apply_fill(uintptr_t terrain, const FillCell* cell, const Column* column) {
    const auto work = target(terrain, cell->index);
    if (blocked(work)) return;
    const bool fine = measured(work, cell->index);
    const bool track = fine || work.inspect;
    const double before = track ? surface(fill_column(terrain, *cell)) : 0;
    reinterpret_cast<FillEdit>(original_fill_edit[I])(terrain, cell, column);
    if (track) {
        const double after = surface(fill_column(terrain, *cell));
        if (fine) observe(work, cell->index, before, after);
        if (work.inspect) observe_job(work, cell->index, before, after);
    }
}

template<size_t I>
bool check_grain_placement(uintptr_t terrain, uint32_t cell) {
    const bool native = reinterpret_cast<GrainTest>(original_grain_test[I])(terrain, cell);
    if (!settlement || !blocked(target(terrain, cell))) return native;
    if constexpr (I == 0) return true;
    // These two native checks let specially marked grains settle on otherwise
    // restricted cells. Restore that exemption byte when this batch returns.
    auto* flags = field<uint8_t*>(current->land->site, grain_placement_flags_offset);
    if (!flags || flags[cell] == 0) return true;
    try {
        settlement->flags.emplace_back(flags + cell, flags[cell]);
        flags[cell] = 0;
    } catch (const std::exception&) {
        return native;
    }
    return true;
}

void update_settlement(uintptr_t site) {
    if (!installed || !current || !current->land || current->policy != WorkPolicy::block ||
        current->land->site != site) {
        reinterpret_cast<Settle>(original_settle)(site);
        return;
    }
    Settlement flags;
    struct Restore {
        Settlement* previous;
        ~Restore() { settlement = previous; }
    } restore{std::exchange(settlement, &flags)};
    reinterpret_cast<Settle>(original_settle)(site);
}

template<size_t N>
bool matches(const MLApi& loader, uintptr_t rva, const std::array<uint8_t, N>& bytes) {
    return std::memcmp(loader.game + rva, bytes.data(), bytes.size()) == 0;
}

}

void Site::prepare(RuntimeSite& site) {
    *this = {};
    if (!installed) return;
    land = &site;
    site.job_monitoring = true;
    policy = site.parcels.work_policy;
    rates = site.parcels.fine_rates;
    if (site.parcels.entries.empty()) return;
    areas.reserve(site.parcels.entries.size());
    for (const auto& parcel : site.parcels.entries) {
        if (parcel.boundary.empty()) continue;
        Bounds bounds{parcel.boundary.front(), parcel.boundary.front()};
        for (const auto point : parcel.boundary) {
            bounds.min.x = (std::min)(bounds.min.x, point.x);
            bounds.min.z = (std::min)(bounds.min.z, point.z);
            bounds.max.x = (std::max)(bounds.max.x, point.x);
            bounds.max.z = (std::max)(bounds.max.z, point.z);
        }
        areas.push_back({&parcel, bounds, {}});
    }
}

const Site::Area* Site::area(uint32_t tick, uint32_t block, Bounds block_bounds, Point point) {
    auto found = block_areas.find(block);
    if (found == block_areas.end()) {
        std::vector<size_t> candidates;
        for (size_t index = 0; index < areas.size(); ++index) {
            const auto& bounds = areas[index].bounds;
            if (bounds.min.x <= block_bounds.max.x && bounds.max.x >= block_bounds.min.x &&
                bounds.min.z <= block_bounds.max.z && bounds.max.z >= block_bounds.min.z) candidates.push_back(index);
        }
        found = block_areas.emplace(block, std::move(candidates)).first;
    }
    const Area* matched = nullptr;
    for (const auto index : found->second) {
        auto& entry = areas[index];
        if (!entry.bounds.contains(point) || !contains(entry.parcel->boundary, point)) continue;
        if (entry.checked_at != tick || entry.job_work_revision != land->job_work_revision) {
            entry.checked_at = tick;
            entry.job_work_revision = land->job_work_revision;
            entry.denied = false;
            entry.job_access = false;
            if (const auto state = land->read(*entry.parcel)) {
                entry.denied = !land->has_access(entry.parcel->id, state->owned);
                entry.job_access = !state->owned && !land->temporary_ownership.count(entry.parcel->id) &&
                    land->job_terrain.count(entry.parcel->id);
            }
        }
        if (!entry.denied) return &entry;
        if (!matched) matched = &entry;
    }
    return matched;
}

Scope::Scope(Site& site) : previous_(std::exchange(current, &site)) {}
Scope::~Scope() { current = previous_; }

bool install(const MLApi& loader) {
    constexpr std::array<uint8_t, 12> saved_registers{0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x55,0x57,0x56,0x53};
    if (!matches(loader, cut_layers, saved_registers) || !matches(loader, cut_edit, saved_registers) ||
        !matches(loader, settle_grains, saved_registers) ||
        !matches(loader, fill_edit, std::array<uint8_t,13>{0x57,0x56,0x53,0x48,0x83,0xEC,0x30,0x8B,0x7A,0x04,0x44,0x8B,0x0A}) ||
        !matches(loader, ground_height_data, std::array<uint8_t,12>{0x57,0x56,0x53,0x4C,0x8B,0x89,0x58,0x08,0x00,0x00,0x89,0xD0}) ||
        !matches(loader, grain_placement_test, std::array<uint8_t,12>{0x48,0x8B,0x81,0xE8,0x05,0x00,0x00,0x4C,0x8B,0x89,0xE0,0x05}) ||
        !matches(loader, native_allocate, std::array<uint8_t,12>{0x53,0x48,0x83,0xEC,0x20,0xB8,0x01,0,0,0,0x48,0x85})) return false;

    const struct Hook { uint32_t call, function; void* replacement; void** original; } hooks[]{
        {0x108BD7E, cut_layers, reinterpret_cast<void*>(&check_cut_layers<0>), &original_cut_layers[0]},
        {0x1088EC9, cut_layers, reinterpret_cast<void*>(&check_cut_layers<1>), &original_cut_layers[1]},
        {0x108BE7B, cut_edit, reinterpret_cast<void*>(&apply_cut<0>), &original_cut_edit[0]},
        {0x10890F2, cut_edit, reinterpret_cast<void*>(&apply_cut<1>), &original_cut_edit[1]},
        {0x108A023, cut_edit, reinterpret_cast<void*>(&apply_cut<2>), &original_cut_edit[2]},
        {0xF1FE47, fill_edit, reinterpret_cast<void*>(&apply_fill<0>), &original_fill_edit[0]},
        {0xF1AB3C, fill_edit, reinterpret_cast<void*>(&apply_fill<1>), &original_fill_edit[1]},
        {0xF12536, grain_placement_test, reinterpret_cast<void*>(&check_grain_placement<0>), &original_grain_test[0]},
        {0xF1EF3D, grain_placement_test, reinterpret_cast<void*>(&check_grain_placement<1>), &original_grain_test[1]},
        {0xF1869D, grain_placement_test, reinterpret_cast<void*>(&check_grain_placement<2>), &original_grain_test[2]},
        {0xF226A3, settle_grains, reinterpret_cast<void*>(&update_settlement), &original_settle},
    };
    for (const auto& hook : hooks) {
        if (!loader.HookCall(mod_id, hook.call, hook.function, hook.replacement, hook.original)) return false;
    }
    api = &loader;
    read_column = reinterpret_cast<ReadColumn>(loader.game + ground_height_data);
    allocate = reinterpret_cast<Allocate>(loader.game + native_allocate);
    installed = true;
    return true;
}

}
