// Pre-port adapter retained for the original native regression fixture.
economy::Owner saved_owner(uintptr_t site, uint64_t seed, ParcelId parcel, std::string_view save_id) {
    if (session->profile_loaded) return economy::ownership(site, seed, parcel, save_id);
    return session->read_only_profile ? session->read_only_profile->ownership(seed, parcel, save_id) :
        economy::Owner::missing;
}

economy::ResaleOverride saved_resale(uintptr_t site, uint64_t seed, ParcelId parcel, std::string_view save_id) {
    if (session->profile_loaded) return economy::resale_override(site, seed, parcel, save_id);
    return session->read_only_profile ? session->read_only_profile->resale_override(seed, parcel, save_id) :
        economy::ResaleOverride::missing;
}

economy::ResaleOverride effective_saved_resale(uintptr_t site, uint64_t seed, ParcelId parcel) {
    auto resale = saved_resale(site, seed, parcel, session->identity->id);
    if (resale == economy::ResaleOverride::missing) {
        const auto baseline = session->resale.find(parcel);
        if (baseline != session->resale.end())
            resale = baseline->second ? economy::ResaleOverride::allowed : economy::ResaleOverride::denied;
    }
    return resale;
}

std::optional<MarketState> read_market(uintptr_t site, const Parcel& parcel, uint64_t seed) {
    if (!session || !session->identity || session->active.site != site || session->active.seed != seed ||
        !single_player(site)) return {};
    const auto baseline = session->ownership.find(parcel.id);
    MarketState state{baseline == session->ownership.end() ? parcel.starts_player_owned : baseline->second, 0.0, 0};
    if (!read_native(site + balance_offset, state.balance) || !read_native(site + tick_offset, state.tick) ||
        !std::isfinite(state.balance)) return {};
    const auto owner = saved_owner(site, seed, parcel.id, session->identity->id);
    if (owner == economy::Owner::invalid) return {};
    if (owner != economy::Owner::missing) state.owned = owner == economy::Owner::owned;
    const auto resale = effective_saved_resale(site, seed, parcel.id);
    if (resale == economy::ResaleOverride::invalid) return {};
    state.resale_override = economy::resale_value(resale);
    return state;
}

LO_Result commit_market(uintptr_t site, const Parcel& parcel, uint64_t seed, MarketState before,
                        LO_Action action, double balance) {
    const bool owner = resulting_owner(action);
    const auto latest = read_market(site, parcel, seed);
    if (!latest) return LO_UNAVAILABLE;
    if (latest->owned != before.owned || latest->balance != before.balance || latest->tick != before.tick ||
        latest->resale_override != before.resale_override)
        return LO_CONFLICT;
    try {
        if (session->profile_loaded && session->durable_id) {
            const auto& id = session->identity->id;
            const auto current = economy::ownership(site, seed, parcel.id, id);
            return economy::commit(site, seed, parcel.id, id, current, owner, balance, player_directory());
        }
        if (balance != before.balance) return LO_CASH_UNAVAILABLE;
        if (saved_owner(site, seed, parcel.id, session->identity->id) != economy::Owner::missing) return LO_UNAVAILABLE;
        session->ownership.insert_or_assign(parcel.id, owner);
        return LO_OK;
    } catch (const std::exception& error) {
        api->Log(mod_id, "Could not commit parcel ownership: %s", error.what());
        return LO_UNAVAILABLE;
    }
}

LO_Result write_resale(uintptr_t site, const Parcel& parcel, uint64_t seed, std::optional<bool> allowed) {
    if (!session || !session->profile_loaded || !session->durable_id || session->active.site != site || session->active.seed != seed ||
        !single_player(site)) return LO_UNAVAILABLE;
    try {
        if (!allowed) {
            const auto state = read_market(site, parcel, seed);
            if (!state) return LO_UNAVAILABLE;
            if (!state->resale_override) return LO_ALREADY_SET;
        }
        return economy::commit_resale(site, seed, parcel.id, session->identity->id, allowed, player_directory());
    } catch (const std::exception&) {
        api->Log(mod_id, "Could not verify the player profile for a resale permission change.");
        return LO_PROFILE_SAVE_FAILED;
    }
}

LO_Result charge_job_penalty(uintptr_t site, int32_t mission, double amount) {
    if (!session || session->active.site != site || !session->identity || !session->profile_loaded ||
        !single_player(site)) return LO_CASH_UNAVAILABLE;
    const auto& save_id = session->identity->id;
    const auto receipt = "job-" + std::to_string(mission);
    if (amount == 0) return economy::work_fine_paid(site, save_id, receipt) ? LO_ALREADY_SET : LO_OK;
    return economy::charge_work_fine(site, save_id, receipt, amount, player_directory());
}

const RuntimeStorage terrain_storage{read_market, commit_market, false, false, nullptr, charge_job_penalty};
const RuntimeStorage profile_storage{read_market, commit_market, true, true, write_resale, charge_job_penalty};

void watch_save_completion(std::string_view id) {
    const std::lock_guard lock(save_completion_mutex);
    watched_save_id = id;
    watched_save_written = false;
}

bool saved_checkpoint(std::string_view id) {
    const std::lock_guard lock(save_completion_mutex);
    return watched_save_written && watched_save_id == id;
}

void refresh_economy(uintptr_t site) {
    auto& current = session->active;
    if (!session->identity || current.site != site || !current.problem.empty() || current.parcels.entries.empty() || session->legacy_failed) return;
    const auto& identity = *session->identity;
    if (!session->durable_id) session->durable_id = saved_checkpoint(identity.id);

    if (profile_available && !session->profile_loaded) return;
    if (session->awaiting_legacy_checkpoint && !session->durable_id) return;
    try {
        if (identity.import_legacy && !session->legacy_checked) {
            auto profile = economy::read_profile(player_directory());
            if (!profile.legacy_claimed(current.seed) && profile.has_legacy_land(current.seed)) {
                if (!session->durable_id) {
                    current.storage = nullptr;
                    session->awaiting_legacy_checkpoint = true;
                    current.market_notice = "Save a checkpoint to move the previous land holdings into this save.";
                    return;
                }
                if (session->profile_loaded) {
                    const auto result = economy::claim_legacy(site, current.seed, identity.id,
                                                              current.parcels, player_directory(), profile);
                    if (result != LO_OK) {
                        current.storage = nullptr;
                        current.market_notice = "Previous land holdings could not be transferred. Reopen the save to retry.";
                        session->legacy_failed = true;
                        return;
                    }
                } else {
                    current.market_notice = "The profile writer is required to transfer previous land holdings.";
                    session->legacy_failed = true;
                    return;
                }
            }
            session->legacy_checked = true;
            if (!profile_available) session->read_only_profile = std::move(profile);
        }
        if (!profile_available && !session->read_only_profile)
            session->read_only_profile = economy::read_profile(player_directory());
        current.storage = session->profile_loaded && session->durable_id ? &profile_storage : &terrain_storage;
        current.market_notice = session->profile_loaded && !session->durable_id
            ? (save_observer_available ? "Save a checkpoint to enable cash trades." :
                "Open a saved checkpoint to enable cash trades.") : "";
    } catch (const std::exception& error) {
        current.storage = nullptr;
        current.problem = error.what();
        api->Log(mod_id, "Could not prepare the land save economy: %s", error.what());
    }
}

void prepare_site(uintptr_t site) {
    if (!session || !single_player(site)) return;
    if (session->prepared && session->active.site == site) {
        if (!session->durable_id || !session->active.storage) refresh_economy(site);
        return;
    }
    session->active = {};
    session->work_rules = {};
    session->active.site = site;
    session->prepared = true;
    session->records_prepared = false;
    session->pause.map.close();
    if (const auto bounds = map_bounds(site)) session->active.bounds = *bounds;
    else {
        session->active.problem = "The current site map could not be read.";
        return;
    }

    auto& current = session->active;
    try {
        const auto root = local_root();
        current.filename = site_filename(site);
        auto file = SiteFile::open(current.filename, root);
        current.seed = market_seed(file.sidecar.lexically_relative(std::filesystem::canonical(root)));
        current.parcels = std::move(file.parcels);
        session->work_rules.prepare(current);
        if (!session->restore_error.empty()) throw std::runtime_error(session->restore_error);
        if (session->loaded_site != site) session->loaded_records.clear();

        session->identity.reset();
        session->ownership.clear();
        session->resale.clear();
        session->read_only_profile.reset();
        session->legacy_checked = session->legacy_failed = session->awaiting_legacy_checkpoint = false;
        bool has_baseline = false;
        bool has_resale = false;
        for (const auto& record : session->loaded_records) {
            if (record.compare(0, save_identity_prefix.size(), save_identity_prefix) == 0) {
                if (session->identity) throw std::runtime_error("This save has duplicate land identities.");
                session->identity = decode_save_identity(current.seed, record);
            } else if (record.compare(0, save_resale_prefix.size(), save_resale_prefix) == 0) {
                if (has_resale) throw std::runtime_error("This save has duplicate parcel resale records.");
                session->resale = decode_resale(current.seed, record);
                has_resale = true;
            } else if (record.compare(0, work_record_prefix.size(), work_record_prefix) == 0) {
                if (session->work_rules.policy == WorkPolicy::fine)
                    session->work_rules.window.restore(current.seed, record);
            } else if (record.compare(0, job_repair_prefix.size(), job_repair_prefix) == 0) {
                current.job_changes.restore(current.seed, record);
            } else {
                if (has_baseline) throw std::runtime_error("This save has duplicate parcel ownership records.");
                session->ownership = decode_ownership(current.seed, record);
                has_baseline = true;
            }
        }
        session->durable_id = session->identity.has_value();
        if (!session->identity && !current.parcels.entries.empty())
            session->identity = new_save_identity(session->loaded_site == site);
        watch_save_completion(session->identity && !session->durable_id ? session->identity->id : std::string_view{});
        for (const auto& parcel : current.parcels.entries)
            session->ownership.try_emplace(parcel.id, parcel.starts_player_owned);
        if (session->ownership.size() > max_saved_ownership) throw std::runtime_error("This save has too many parcel records.");
        session->records_prepared = true;
        refresh_economy(site);
    } catch (const std::exception& error) {
        current.problem = error.what();
        api->Log(mod_id, "Parcel runtime unavailable: %s", error.what());
    }
}

int run_site(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f,
             uintptr_t g, uintptr_t h, uintptr_t i, uintptr_t j, uintptr_t k, uintptr_t l,
             uintptr_t m, uintptr_t n, uintptr_t o, uintptr_t p, uintptr_t q) {
    const auto run = reinterpret_cast<Run>(original_run);
    if (!installed || session) return run(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q);
    Session current;
    struct SessionScope {
        explicit SessionScope(Session& value) { session = &value; }
        ~SessionScope() { session = nullptr; }
    } lifetime(current);
    const RuntimeScope runtime(&current.active);
    const work::Scope work_scope(current.work_rules);
    return run(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q);
}

