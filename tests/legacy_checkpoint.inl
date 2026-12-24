// Pre-port adapter retained for the original native regression fixture.
// Build 27535554 calls memset immediately after storing the loaded credits.
void* finish_profile(void* buffer, int value, size_t size) {
    const auto result = reinterpret_cast<FinishProfile>(original_finish_profile)(buffer, value, size);
    if (installed && session && profile_available) {
        session->profile_loaded = true;
        if (session->prepared) refresh_economy(session->active.site);
    }
    return result;
}

bool valid_strings(const NativeRange& range) {
    return (range.first || !range.capacity) && range.count <= range.capacity && range.count <= max_native_strings;
}

// The game now stores element counts. Let it allocate and own each appended string.
void append_native_string(uintptr_t address, const std::string& record) {
    auto& range = *reinterpret_cast<NativeRange*>(address);
    if (!valid_strings(range) || range.count == max_native_strings)
        throw std::runtime_error("Invalid native save strings.");
    if (range.count == range.capacity) reserve_strings(&range, range.count ? 2 * range.count : 1);
    auto& row = reinterpret_cast<NativeString*>(range.first)[range.count];
    row.data = row.local;
    construct_string(&row, record.c_str(), record.size());
    ++range.count;
}

std::vector<NativeString> filter_save_strings(NativeRange range, std::vector<std::string>& records,
                                              std::string& record_error) {
    if (!valid_strings(range)) throw std::runtime_error("Invalid native save strings.");
    std::vector<NativeString> strings;
    strings.reserve(range.count);
    for (size_t i = 0; i < range.count; ++i) {
        const auto address = range.first + i * sizeof(NativeString);
        NativeString string{};
        if (!read_native(address, string)) throw std::runtime_error("Could not read the native save strings.");
        std::array<char, runtime_save_namespace.size()> prefix{};
        static_assert(job_record_namespace.size() == prefix.size());
        if (string.size < prefix.size() ||
            (copy_from(reinterpret_cast<uintptr_t>(string.data), prefix.data(), prefix.size()) &&
             std::string_view(prefix.data(), prefix.size()) != runtime_save_namespace &&
             std::string_view(prefix.data(), prefix.size()) != job_record_namespace)) {
            strings.push_back(string);
            continue;
        }
        if (string.size > max_record_size) {
            record_error = "Parcel ownership record is too large.";
            continue;
        }
        std::string record(string.size, '\0');
        if (!copy_from(reinterpret_cast<uintptr_t>(string.data), record.data(), record.size())) {
            record_error = "Could not read the parcel ownership record.";
            continue;
        }
        // Stock terrain snapshots may contain the game's full class set.
        // Profile ownership and resale permission share the credits timeline.
        if (!economy::profile_record(record)) records.push_back(std::move(record));
    }
    return strings;
}

class BorrowedStrings {
public:
    BorrowedStrings(uintptr_t address, NativeRange previous, const std::vector<NativeString>& filtered)
        : address_(address), previous_(previous) {
        const uintptr_t first = reinterpret_cast<uintptr_t>(filtered.data());
        const NativeRange view{first, filtered.size(), filtered.size()};
        std::memcpy(reinterpret_cast<void*>(address_), &view, sizeof(view));
    }
    ~BorrowedStrings() { std::memcpy(reinterpret_cast<void*>(address_), &previous_, sizeof(previous_)); }
private:
    uintptr_t address_;
    NativeRange previous_;
};

void apply_save(uintptr_t site, uintptr_t data, uintptr_t overlay, float scale, uintptr_t origin) {
    const auto apply = reinterpret_cast<Apply>(original_apply);
    if (!installed || !session || !single_player(site)) {
        apply(site, data, overlay, scale, origin);
        return;
    }
    session->active = {};
    session->work_rules = {};
    session->prepared = false;
    session->pause.map.close();
    session->loaded_site = site;
    session->loaded_records.clear();
    session->restore_error.clear();
    const auto address = data + loaded_strings_offset;
    NativeRange range{};
    std::vector<NativeString> strings;
    bool filtered = false;
    try {
        if (!read_native(address, range)) throw std::runtime_error("Could not read the saved parcel records.");
        strings = filter_save_strings(range, session->loaded_records, session->restore_error);
        filtered = strings.size() != range.count;
    } catch (const std::exception& error) {
        session->restore_error = error.what();
    }
    if (filtered) {
        const BorrowedStrings game_strings(address, range, strings);
        apply(site, data, overlay, scale, origin);
        return;
    }
    apply(site, data, overlay, scale, origin);
}

bool collect_save(uintptr_t site, uintptr_t path, uintptr_t data, void* original) {
    const auto collect = reinterpret_cast<Collect>(original);
    const bool result = collect(site, path, data);
    if (!result || !installed || !session || !single_player(site)) return result;
    try {
        if (!session->prepared || session->active.site != site) prepare_site(site);
        const auto append = [data](const std::string& record) {
            append_native_string(data + collected_strings_offset, record);
        };
        if (!session->restore_error.empty()) throw std::runtime_error(session->restore_error);
        if (session->active.site == site && session->records_prepared && session->identity) {
            const auto& current = session->active;
            auto ownership = session->ownership;
            auto resale = session->resale;
            if (current.storage) {
                for (const auto& parcel : current.parcels.entries) {
                    const auto saved = saved_owner(site, current.seed, parcel.id, session->identity->id);
                    const auto permission = effective_saved_resale(site, current.seed, parcel.id);
                    if (saved == economy::Owner::invalid || permission == economy::ResaleOverride::invalid)
                        throw std::runtime_error("Conflicting parcel titles or resale settings.");
                    if (saved != economy::Owner::missing)
                        ownership.insert_or_assign(parcel.id, saved == economy::Owner::owned);
                    if (const auto override = economy::resale_value(permission))
                        resale.insert_or_assign(parcel.id, *override);
                    else
                        resale.erase(parcel.id);
                }
            }
            append(encode_save_identity(current.seed, *session->identity));
            if (!ownership.empty()) append(encode_ownership(current.seed, ownership));
            if (!resale.empty()) append(encode_resale(current.seed, resale));
            for (const auto& record : session->work_rules.window.save(current.seed)) append(record);
            for (const auto& record : current.job_changes.save(current.seed)) append(record);
        } else if (session->loaded_site == site) {
            for (const auto& record : session->loaded_records) append(record);
        }
        return true;
    } catch (const std::exception& error) {
        api->Log(mod_id, "Save stopped to preserve parcel ownership: %s", error.what());
        return false;
    }
}

bool collect_now(uintptr_t site, uintptr_t path, uintptr_t data) {
    return collect_save(site, path, data, original_collect_now);
}

bool collect_async(uintptr_t site, uintptr_t path, uintptr_t data) {
    return collect_save(site, path, data, original_collect_async);
}

// The two native writers share the same snapshot layout. The async writer
// only reports the ID from its snapshot, without accessing the gameplay session.
template<size_t Index>
void write_checkpoint(uintptr_t data, uintptr_t timing) {
    reinterpret_cast<SaveWriter>(original_save_writers[Index])(data, timing);
    uint8_t success = 0;
    NativeRange range{};
    if (!read_native(data + save_succeeded_offset, success) || success != 1 ||
        !read_native(data + collected_strings_offset, range) || !valid_strings(range)) return;

    const std::lock_guard lock(save_completion_mutex);
    if (watched_save_id.empty() || watched_save_written) return;
    constexpr auto chars = save_identity_prefix.size() + save_id_length;
    for (size_t i = 0; i < range.count; ++i) {
        const auto address = range.first + i * sizeof(NativeString);
        NativeString row{};
        std::array<char, chars + 1> name{};
        if (!read_native(address, row) || row.size <= chars ||
            !copy_from(reinterpret_cast<uintptr_t>(row.data), name.data(), name.size())) continue;
        const std::string_view prefix(name.data(), save_identity_prefix.size());
        const std::string_view id(name.data() + save_identity_prefix.size(), save_id_length);
        if (prefix == save_identity_prefix && id == watched_save_id && name[chars] == ':') {
            watched_save_written = true;
            return;
        }
    }
}

