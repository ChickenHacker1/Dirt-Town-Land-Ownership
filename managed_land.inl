// Save Manager owns native checkpoint hooks. Only the game thread can access this session.
const SMApiWithLaunch* manager = nullptr;
decltype(SMApiWithSite::fail_site) report_failure = nullptr;
thread_local std::optional<Session> live_land;
thread_local std::string checkpoint_data;
constexpr uint32_t land_version = 2;

bool starts(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

std::string_view line(std::string_view& bytes) {
    const auto end = bytes.find('\n');
    if (!end || end == bytes.npos || end > max_record_size)
        throw std::runtime_error("Invalid parcel record length.");
    const auto row = bytes.substr(0, end);
    if (row.find('\0') != row.npos || row.find('\r') != row.npos)
        throw std::runtime_error("Invalid parcel record.");
    bytes.remove_prefix(end + 1);
    return row;
}

bool current_site(uintptr_t site) {
    if (!manager || !session || session->blocked || session->active.site != site || !single_player(site)) return false;
    SMContext ctx{};
    ctx.size = sizeof ctx;
    return manager->base.context(&ctx) == SM_OK && ctx.ready && ctx.role == SM_SOLO &&
        session->session_id == ctx.session && session->playthrough == ctx.playthrough;
}

int32_t validate_land(const SMRecord* r, void*) try {
    if (!r || !r->module_id || strcmp(r->module_id, mod_id) || !r->key || !r->bytes ||
        !r->length || r->length >= 131072 || r->version != land_version) return SM_INVALID;
    const std::string_view key(r->key);
    std::string_view bytes(static_cast<const char*>(r->bytes), r->length);
    if (r->scope == SM_PROFILE && starts(key, "claim."))
        return bytes.size() == 32 && bytes.find_first_not_of("0123456789abcdef") == bytes.npos ? SM_OK : SM_INVALID;
    if (r->scope == SM_PLAYTHROUGH && starts(key, "fine."))
        return bytes == "paid" ? SM_OK : SM_INVALID;
    if (r->scope == SM_PLAYTHROUGH && key == "purchases")
        return starts(bytes, purchase_prefix) && bytes.size() <= max_record_size ? SM_OK : SM_INVALID;
    if (r->scope == SM_PLAYTHROUGH && key == "titles") {
        return starts(line(bytes), "land_ownership:1:") && starts(line(bytes), save_resale_prefix) &&
               bytes.empty() ? SM_OK : SM_INVALID;
    }
    if (r->scope != SM_CHECKPOINT || key != "parcels") return SM_INVALID;
    while (!bytes.empty()) {
        const auto row = line(bytes);
        if (!starts(row, save_identity_prefix) && !starts(row, save_resale_prefix) && !starts(row, purchase_prefix) &&
            !starts(row, "land_ownership:1:") && !starts(row, work_record_prefix) &&
            !starts(row, job_repair_prefix)) return SM_INVALID;
    }
    return SM_OK;
} catch (...) { return SM_INVALID; }

int32_t migrate_land(const SMRecord* old, SMVisitor emit, void* sink, void*) {
    if (!old || old->version != 1 || old->scope != SM_CHECKPOINT || !emit) return SM_INVALID;
    auto row = *old;
    row.version = land_version;
    return validate_land(&row, nullptr) == SM_OK ? emit(&row, sink) : SM_INVALID;
}

int32_t restore_land(const SMRecord* row, void*) try {
    if (validate_land(row, nullptr) != SM_OK || row->scope != SM_CHECKPOINT) return SM_INVALID;
    checkpoint_data.assign(static_cast<const char*>(row->bytes), row->length);
    return SM_OK;
} catch (...) { return SM_IO_ERROR; }

struct Payment {
    const char* id;
    uintptr_t site;
    double before, after;
    bool applied = false;
};
thread_local Payment* payment = nullptr;

int32_t land_effect(const char* id, int32_t check_only, void*) {
    // Native credits have no durable operation ID. Never repeat an ambiguous debit.
    if (!payment || !id || strcmp(id, payment->id)) return SM_RECOVERY;
    if (payment->applied) return SM_OK;
    if (check_only) return SM_RECOVERY;
    if (!current_site(payment->site) || !std::isfinite(payment->after)) return SM_MISSING;
    auto& credits = *reinterpret_cast<double*>(payment->site + balance_offset);
    if (credits != payment->before) return SM_MISSING;
    credits = payment->after;
    payment->applied = true;
    return SM_OK;
}

void block_land(const char* message) {
    if (!session || session->blocked) return;
    session->blocked = true;
    session->active.storage = nullptr;
    session->active.problem = message;
    if (api->Log) api->Log(mod_id, "Parcel runtime unavailable: %s", message);
    SMContext ctx{};
    ctx.size = sizeof ctx;
    const bool active = manager->base.context(&ctx) == SM_OK && ctx.ready;
    if (report_failure && report_failure(session->session_id.c_str(), mod_id, message) == SM_OK && active && api->Toast)
        api->Toast("Land Ownership blocked payments and saving. Check Save Manager recovery.");
}

LO_Result transact_land(SMRecord* rows, uint32_t count, double before = 0, double after = 0) {
    if (payment || !session || !session->durable_id || !current_site(session->active.site)) return LO_UNAVAILABLE;
    char id[SM_ID_CAPACITY]{};
    if (manager->base.generate_id(id) != SM_OK) return LO_UNAVAILABLE;
    Payment pending{id, session->active.site, before, after};
    if (before != after) payment = &pending;
    struct Clear { ~Clear() { payment = nullptr; } } clear;
    const SMTransaction tx{sizeof tx, session->session_id.c_str(), id, payment ? mod_id : nullptr, rows, count};
    const auto result = manager->base.commit(&tx);
    if (result == SM_OK && (!payment || pending.applied)) return LO_OK;
    if (result == SM_CONFLICT || result == SM_RECOVERY || pending.applied || result == SM_OK) {
        block_land("Parcel records changed or need verification.");
    }
    return result == SM_CONFLICT ? LO_CONFLICT : LO_PROFILE_SAVE_FAILED;
}

SMRecord purchase_record(const std::string& data) {
    return {mod_id, "purchases", SM_PLAYTHROUGH, land_version, session->purchase_revision,
            data.data(), uint32_t(data.size())};
}

LO_Result save_titles(SavedOwnership owned, SavedOwnership resale, double before = 0, double after = 0,
                      const std::string& claim = {}, ParcelId purchase = 0) {
    const auto seed = session->active.seed;
    const auto data = encode_ownership(seed, owned) + "\n" + encode_resale(seed, resale) + "\n";
    SMRecord rows[3]{{mod_id, "titles", SM_PLAYTHROUGH, land_version, session->revision, data.data(), uint32_t(data.size())}};
    uint32_t count = 1;
    if (!claim.empty()) rows[count++] = {mod_id, claim.c_str(), SM_PROFILE, land_version, 0,
                                          session->playthrough.data(), uint32_t(session->playthrough.size())};
    SavedOwnership purchases;
    std::string history;
    if (session->purchases_pending || (purchase && !session->active.purchases.count(purchase))) {
        purchases = session->active.purchases;
        if (purchase) purchases[purchase] = true;
        history = encode_purchases(seed, purchases);
        rows[count++] = purchase_record(history);
    }
    const auto result = transact_land(rows, count, before, after);
    if (result == LO_OK) {
        ++session->revision;
        session->ownership.swap(owned);
        session->resale.swap(resale);
        if (!history.empty()) {
            ++session->purchase_revision;
            session->active.purchases.swap(purchases);
            session->purchases_pending = false;
        }
    }
    return result;
}

std::optional<MarketState> read_market(uintptr_t site, const Parcel& parcel, uint64_t seed) {
    if (!current_site(site) || seed != session->active.seed) return {};
    const auto title = session->ownership.find(parcel.id);
    MarketState state{title == session->ownership.end() ? parcel.starts_player_owned : title->second, 0, 0};
    if (!read_native(site + balance_offset, state.balance) || !read_native(site + tick_offset, state.tick) ||
        !std::isfinite(state.balance)) return {};
    const auto permission = session->resale.find(parcel.id);
    if (permission != session->resale.end()) state.resale_override = permission->second;
    return state;
}

LO_Result commit_market(uintptr_t site, const Parcel& parcel, uint64_t seed, MarketState before,
                        LO_Action action, double balance) try {
    const auto now = read_market(site, parcel, seed);
    if (!now) return LO_UNAVAILABLE;
    if (now->owned != before.owned || now->balance != before.balance || now->tick != before.tick ||
        now->resale_override != before.resale_override) return LO_CONFLICT;
    const bool owner = resulting_owner(action);
    if (!session->durable_id) {
        if (balance != before.balance) return LO_CASH_UNAVAILABLE;
        if (action == LO_BUY) {
            session->active.purchases[parcel.id] = true;
            session->purchases_pending = true;
        }
        session->ownership[parcel.id] = owner;
        return LO_OK;
    }
    auto owned = session->ownership;
    owned[parcel.id] = owner;
    return save_titles(std::move(owned), session->resale, before.balance, balance, {},
                       action == LO_BUY ? parcel.id : 0);
} catch (...) { return LO_PROFILE_SAVE_FAILED; }

LO_Result write_resale(uintptr_t site, const Parcel& parcel, uint64_t seed, std::optional<bool> allowed) try {
    const auto now = read_market(site, parcel, seed);
    if (!now || !session->durable_id) return LO_UNAVAILABLE;
    if (now->resale_override == allowed) return LO_ALREADY_SET;
    auto resale = session->resale;
    if (allowed) resale[parcel.id] = *allowed;
    else resale.erase(parcel.id);
    return save_titles(session->ownership, std::move(resale));
} catch (...) { return LO_PROFILE_SAVE_FAILED; }

LO_Result charge_fine(uintptr_t site, const std::string& key, double amount) try {
    if (!current_site(site) || !session->durable_id || !session->identity) return LO_CASH_UNAVAILABLE;
    if (session->read_only_profile && session->read_only_profile->classes.count(
        "land_ownership:fine1:" + session->identity->id + ":" + key)) return LO_ALREADY_SET;
    auto receipt = "fine." + key;
    const auto rc = manager->base.read(mod_id, SM_PLAYTHROUGH, receipt.c_str(),
        [](const SMRecord*, void*) -> int32_t { return SM_OK; }, nullptr);
    if (rc == SM_OK) return LO_ALREADY_SET;
    if (rc != SM_MISSING) return LO_PROFILE_SAVE_FAILED;
    if (amount == 0) return LO_OK;
    double balance = 0;
    if (!read_native(site + balance_offset, balance) || !std::isfinite(balance - amount) || amount < 0 ||
        std::abs(balance - (balance - amount) - amount) > 0.005) return LO_BALANCE_RANGE;
    SMRecord row{mod_id, receipt.c_str(), SM_PLAYTHROUGH, land_version, 0, "paid", 4};
    return transact_land(&row, 1, balance, balance - amount);
} catch (...) { return LO_PROFILE_SAVE_FAILED; }

LO_Result charge_job_penalty(uintptr_t site, int32_t mission, double amount) try {
    return charge_fine(site, "job-" + std::to_string(mission), amount);
} catch (...) { return LO_PROFILE_SAVE_FAILED; }

const RuntimeStorage terrain_storage{read_market, commit_market, false, false, nullptr, charge_job_penalty};
const RuntimeStorage profile_storage{read_market, commit_market, true, true, write_resale, charge_job_penalty};

void merge_profile(SavedOwnership& owned, SavedOwnership& resale, std::string_view id) {
    const auto& profile = *session->read_only_profile;
    const auto& current = session->active;
    for (const auto& parcel : current.parcels.entries) {
        auto owner = profile.ownership(current.seed, parcel.id, id);
        auto permission = profile.resale_override(current.seed, parcel.id, id);
        if (owner == economy::Owner::invalid || permission == economy::ResaleOverride::invalid)
            throw std::runtime_error("Conflicting legacy parcel titles or resale settings.");
        if (owner != economy::Owner::missing) owned[parcel.id] = owner == economy::Owner::owned;
        if (auto flag = economy::resale_value(permission)) resale[parcel.id] = *flag;
        else if (permission == economy::ResaleOverride::authored) resale.erase(parcel.id);
    }
}

void refresh_economy(bool allow_claim) {
    auto& current = session->active;
    if (!session->identity || !session->records_prepared || session->blocked) return;
    auto& identity = *session->identity;
    if (identity.import_legacy && session->read_only_profile && !session->revision &&
        session->read_only_profile->has_legacy_land(current.seed) &&
        !session->read_only_profile->legacy_claimed(current.seed)) {
        const auto claim = "claim." + std::to_string(current.seed);
        const auto status = manager->base.read(mod_id, SM_PROFILE, claim.c_str(),
            [](const SMRecord*, void*) -> int32_t {return SM_OK;}, nullptr);
        if (status == SM_MISSING) {
            current.storage = nullptr;
            current.market_notice = "Save a checkpoint to transfer the previous land holdings.";
            if (!session->durable_id || !allow_claim) return;
            auto owned = session->ownership, resale = session->resale;
            merge_profile(owned, resale, {});
            merge_profile(owned, resale, identity.id);
            if (save_titles(std::move(owned), std::move(resale), 0, 0, claim) != LO_OK) {
                current.market_notice = "Previous holdings have not been transferred. Check the save and retry.";
                return;
            }
        } else if (status != SM_OK) throw std::runtime_error("Could not verify previous land claims.");
    }
    identity.import_legacy = false;
    current.storage = session->durable_id ? &profile_storage : &terrain_storage;
    current.market_notice = session->durable_id ? "" : "Save a checkpoint to enable cash trades.";
}

// Older Dynamic Missions snapshots contain explicit purchase events. A title
// alone cannot distinguish a purchase from a starter or an API grant.
void restore_purchases(RuntimeSite& current) {
    const auto rc = manager->base.read(mod_id, SM_PLAYTHROUGH, "purchases",
        [](const SMRecord* row, void*) -> int32_t {
            try {
                auto& site = session->active;
                auto saved = decode_purchases(site.seed, {static_cast<const char*>(row->bytes), row->length});
                site.purchases.insert(saved.begin(), saved.end());
                session->purchases_pending = site.purchases.size() != saved.size();
                session->purchase_revision = row->revision;
                return SM_OK;
            } catch (...) { return SM_INVALID; }
        }, nullptr);
    if (rc == SM_MISSING) session->purchases_pending = !current.purchases.empty();
    else if (rc != SM_OK) throw std::runtime_error("Could not restore parcel purchases.");
    const auto legacy = manager->base.read("dynamic_missions", SM_CHECKPOINT, "state",
        [](const SMRecord* row, void*) -> int32_t {
            if (row->version != 2 || !row->length) return SM_MISSING;
            constexpr std::string_view prefix = "parcel_purchase:";
            std::string_view data(static_cast<const char*>(row->bytes), row->length);
            while (!data.empty()) {
                const auto end = data.find('\n');
                if (end == data.npos) return SM_CONFLICT;
                auto item = data.substr(0, end);
                data.remove_prefix(end + 1);
                if (!starts(item, prefix)) continue;
                ParcelId id{};
                const auto last = item.data() + item.size();
                const auto parsed = std::from_chars(item.data() + prefix.size(), last, id);
                if (parsed.ec != std::errc{} || parsed.ptr != last || id <= 0) return SM_CONFLICT;
                if (session->active.purchases.emplace(id, true).second) session->purchases_pending = true;
            }
            return SM_OK;
        }, nullptr);
    // Save Manager returns SM_INVALID when the optional provider is absent.
    if (legacy != SM_MISSING && legacy != SM_OK && legacy != SM_INVALID)
        throw std::runtime_error("Could not read previous parcel purchases.");
}

void persist_imported_purchases(bool allow_commit) {
    if (!allow_commit || !session->durable_id || !session->purchases_pending) return;
    const auto bytes = encode_purchases(session->active.seed, session->active.purchases);
    auto row = purchase_record(bytes);
    if (transact_land(&row, 1) != LO_OK) throw std::runtime_error("Could not import parcel purchase history.");
    ++session->purchase_revision;
    session->purchases_pending = false;
}

// Validate the map and its durable ledger while the manager still forbids
// transactions. Rendering bounds can become available later on the first tick.
void load_parcels(uintptr_t site) {
    auto& current = session->active;
    current.filename = site_filename(site);
    const auto root = local_root();
    if (current.filename.empty()) throw std::runtime_error("Missing site filename.");
    if (!SiteFile::is_local(current.filename, root)) {
        // Built-in and Workshop sites have no local parcel file. Keep any
        // checkpoint payload opaque and never apply it to a different map.
        session->prepared = true;
        current.problem = "Parcel trading requires a local site.";
        return;
    }
    if (!std::filesystem::is_regular_file(current.filename)) throw std::runtime_error("Missing local site file.");
    auto file = SiteFile::open(current.filename, root);
    current.seed = market_seed(file.sidecar.lexically_relative(std::filesystem::canonical(root)));
    current.parcels = std::move(file.parcels);
    session->work_rules.prepare(current);
    session->prepared = true;
    bool titles = false, resale = false, purchases = false;
    std::string_view bytes(checkpoint_data);
    while (!bytes.empty()) {
        const auto row = line(bytes);
        if (starts(row, save_identity_prefix)) {
            if (session->identity) throw std::runtime_error("Duplicate parcel identity.");
            session->identity = decode_save_identity(current.seed, row);
        } else if (starts(row, save_resale_prefix)) {
            if (resale) throw std::runtime_error("Duplicate resale permissions.");
            session->resale = decode_resale(current.seed, row);
            resale = true;
        } else if (starts(row, purchase_prefix)) {
            if (purchases) throw std::runtime_error("Duplicate parcel purchases.");
            current.purchases = decode_purchases(current.seed, row);
            purchases = true;
        } else if (starts(row, work_record_prefix)) {
            session->work_rules.window.restore(current.seed, row);
        } else if (starts(row, job_repair_prefix)) {
            current.job_changes.restore(current.seed, row);
        } else {
            if (titles) throw std::runtime_error("Duplicate parcel titles.");
            session->ownership = decode_ownership(current.seed, row);
            titles = true;
        }
    }
    if (current.parcels.entries.empty() && checkpoint_data.empty()) {
        current.storage = &terrain_storage;
        return;
    }
    if (session->work_rules.policy != WorkPolicy::fine) session->work_rules.window = {};
    const bool legacy_id = session->identity.has_value();
    if (!legacy_id) session->identity = SaveIdentity{session->playthrough, session->imported};
    for (const auto& parcel : current.parcels.entries)
        session->ownership.try_emplace(parcel.id, parcel.starts_player_owned);

    const auto rc = manager->base.read(mod_id, SM_PLAYTHROUGH, "titles",
        [](const SMRecord* row, void*) -> int32_t {
            try {
                std::string_view data(static_cast<const char*>(row->bytes), row->length);
                auto seed = session->active.seed;
                auto owned = decode_ownership(seed, line(data));
                auto permissions = decode_resale(seed, line(data));
                for (const auto& entry : owned) session->ownership[entry.first] = entry.second;
                session->resale = std::move(permissions);
                session->revision = row->revision;
                return SM_OK;
            } catch (...) { return SM_INVALID; }
        }, nullptr);
    if (rc != SM_OK && rc != SM_MISSING) throw std::runtime_error("Could not restore the current parcel ledger.");
    restore_purchases(current);
    if (session->identity->id != session->playthrough || session->identity->import_legacy) {
        session->read_only_profile = economy::read_profile(player_directory());
        if (legacy_id && rc == SM_MISSING) merge_profile(session->ownership, session->resale, session->identity->id);
    }
    session->records_prepared = true;
    refresh_economy(false);
}

int32_t prepare_land(const SMContext* ctx, void*) try {
    if (!ctx || !manager || session) return SM_INVALID;
    if (ctx->role != SM_SOLO) return SM_OK;
    uintptr_t site = 0;
    uint32_t resumed = 0;
    if (manager->launch_info(&site, &resumed) != SM_OK || !single_player(site)) return SM_UNAVAILABLE;
    auto& state = live_land.emplace();
    state.active.site = site;
    state.session_id = ctx->session;
    state.playthrough = ctx->playthrough;
    state.durable_id = ctx->checkpoint[0] != 0;
    state.imported = resumed && (!state.durable_id || !checkpoint_data.empty());
    state.runtime_scope.emplace(&state.active);
    state.work_scope.emplace(state.work_rules);
    session = &state;
    load_parcels(site);
    return SM_OK;
} catch (const std::exception& error) {
    block_land(error.what());
    return SM_CONFLICT;
} catch (...) {
    block_land("Could not validate parcel data.");
    return SM_IO_ERROR;
}

void prepare_site(uintptr_t site, bool allow_claim = true) try {
    if (!current_site(site)) return;
    auto& current = session->active;
    if (current.bounds.max.x <= current.bounds.min.x)
        if (auto bounds = map_bounds(site)) current.bounds = *bounds;
    persist_imported_purchases(allow_claim);
    if (!current.storage || (session->durable_id && current.storage == &terrain_storage)) refresh_economy(allow_claim);
} catch (const std::exception& error) {
    block_land(error.what());
}

int32_t collect_land(const SMContext* ctx, SMVisitor emit, void* sink, void*) try {
    if (!ctx || !emit) return SM_INVALID;
    std::string output;
    if (ctx->role == SM_SOLO) {
        if (!session || !current_site(session->active.site) || session->session_id != ctx->session) return SM_UNAVAILABLE;
        auto& current = session->active;
        prepare_site(current.site, false); // No nested commit while collecting a checkpoint.
        if (session->blocked) return SM_CONFLICT;
        if (session->records_prepared && session->identity) {
            output = encode_save_identity(current.seed, *session->identity) + "\n" +
                encode_ownership(current.seed, session->ownership) + "\n" +
                encode_resale(current.seed, session->resale) + "\n";
            // Free purchases before the first checkpoint have no durable ID yet.
            if (session->purchases_pending) output += encode_purchases(current.seed, current.purchases) + "\n";
            for (const auto& row : session->work_rules.window.save(current.seed)) output += row + "\n";
            for (const auto& row : current.job_changes.save(current.seed)) output += row + "\n";
        } else if (!checkpoint_data.empty()) {
            if (!session->prepared) return SM_UNAVAILABLE;
            output = checkpoint_data;
        }
    } else if (ctx->role == SM_HOST) output = checkpoint_data;
    else return SM_UNAVAILABLE;
    if (output.empty()) return SM_OK;
    if (output.size() >= 131072) {
        block_land("Parcel data exceeds the checkpoint limit.");
        return SM_INVALID;
    }
    SMRecord row{mod_id, "parcels", SM_CHECKPOINT, land_version, 0, output.data(), uint32_t(output.size())};
    return emit(&row, sink);
} catch (...) {
    block_land("Could not serialize parcel data.");
    return SM_IO_ERROR;
}

void observe_land(uint32_t event, const SMContext* ctx, const char*, void*) {
    if (event == SM_LAUNCH_REQUESTED || event == SM_LAUNCH_CANCELED || event == SM_SESSION_CLOSED) {
        session = nullptr;
        live_land.reset();
        checkpoint_data.clear();
    } else if (event == SM_CHECKPOINT_COMMITTED && session && ctx && session->session_id == ctx->session) {
        session->durable_id = true;
        if (session->identity && session->active.storage == &terrain_storage) {
            session->active.storage = &profile_storage;
            session->active.market_notice.clear();
        }
    }
}

const SMProviderWithSite land_provider{{
    sizeof(SMProviderWithSite), SM_API_VERSION, mod_id, "0.1.41", land_version,
    (1u << SM_CHECKPOINT) | (1u << SM_PLAYTHROUGH) | (1u << SM_PROFILE), nullptr,
    validate_land, restore_land, collect_land, migrate_land, observe_land, land_effect
}, prepare_land};
