# Land Ownership API

Include `land_ownership_api.h` and resolve `LO_GetApi` as `LO_GetApiFn` from the loaded `land_ownership.dll` with `GetProcAddress`. Request `LO_API_VERSION_5` for parcel access. Earlier API versions still resolve to their original layouts. An unknown version returns null. A separately loaded mod may treat a missing DLL or an unavailable result as an optional integration.

## Purchase history in v11

For purchase history request `LO_API_VERSION_11` and verify the returned version, size and `visit_purchases` pointer. On the current single-player site thread, call `visit_purchases(site, visitor, user)`. The visitor receives each distinct purchased parcel ID once, including sold parcels. A successful call can return no IDs. Retry `LO_UNAVAILABLE` after site initialization. Keep the v1 subscription for subsequent purchases. The history query never broadcasts a new purchase event.

## Parcel access in v5

Land Ownership 0.1.25 adds `LO_ApiV5`. Check the returned version and table size before using it. Call access functions on the gameplay thread for the active site.

- `set_access(site, source, id, status)` adds a grant for that source when passed `LO_ACCESS_GRANTED`. Passing `LO_ACCESS_DENIED` removes that source's grant for the parcel.
- `replace_work_access(site, source, areas, count)` replaces that source's grants with the union of parcels intersecting its work areas. A zero count clears the source. Rectangles use their center, full width and depth in metres, and Dirt Town's yaw in degrees. Circles use a radius in metres, with radius zero representing a point. A shared edge or tangency alone grants no access for nonzero areas.
- `get_access(site, id, &status)` returns effective access. Permanent ownership and a grant from any source each give access. Access grants never affect purchase, resale, or ownership records.

Grants expire when the site closes or a terrain save is loaded. Dynamic Missions reconstructs its grants from active jobs on the loaded site. Land Ownership 0.1.27 also uses effective access for the player-selected Block and Fine rules on authored parcels. API v5 is unchanged.

## Temporary ownership and editor queries in v4

Land Ownership 0.1.24 adds `LO_ApiV4`. Check for version 4 and a table size of at least `sizeof(LO_ApiV4)`. The existing parcel lookups and market transactions keep using permanent ownership.

- `enumerate_map_parcels` reads a saved local map's parcel companion file, using the absolute native site filename and Dirt Town data root. Each row reports authored starting ownership and geometry. Callbacks borrow the row and its boundary.
- `replace_temporary_ownership` publishes the legacy temporary list for the active site on the gameplay thread. Land Ownership treats this list as an access grant for compatibility. Deleted or unknown IDs are skipped. An empty list clears it.
- `get_temporary_ownership` reads the temporary status of an existing parcel on the active site. Combine that status with `LO_Parcel.player_owned` when checking whether either form of ownership applies.

The site run owns temporary state. A terrain load clears the current snapshot, and the mission module reconstructs it from active jobs in the loaded save. Temporary ownership needs no profile write or terrain save record and produces no permanent ownership-change notifications.

Pass the current Dirt Town native site handle from an active single-player gameplay or pause callback on the game thread. The API is active during the supported native site run, including ordinary gameplay before the map opens. Calls from a loader initialization callback, worker thread, main menu, editor, online session, or ended run return `LO_UNAVAILABLE`. The native handle is valid only for its current run.

| Function | Result |
| --- | --- |
| `enumerate` | Calls the visitor for each authored parcel. |
| `find_by_id` | Reads the authored boundary, Value, start flag, current ownership and listing by stable parcel ID. |
| `find_at` | Finds an authored parcel at native X/Z metres. Shared boundaries and legacy overlaps resolve to the smallest parcel ID. |
| `quote` | Returns the current balance and proposed balance for an available action. |
| `buy`, `sell` | Rechecks the current ownership and offer, then runs the same transaction as the pause map. |
| `set_owned` | Grants or revokes the current player's ownership without charging or crediting money. |

The visitor's parcel and boundary pointers are borrowed for that callback only. Copy anything needed later. The listing flag reports the current policy decision. A listed parcel also needs a Value and an available cash or zero-value transaction path before a purchase can succeed.

As of Land Ownership 0.3.10, `quote(..., LO_SELL, ...)` and `sell` return `LO_RESALE_DISABLED` (13) when an owned parcel has resale disabled, including parcels with a zero or unset Value. `quote` populates its output on `LO_OK`. Resale defaults off for parcels authored to start player-owned and on for other parcels. The author can override that default. Purchase eligibility and direct grants or revocations through `set_owned` are independent of resale.

## Force a sale with v2

Land Ownership 0.3.11 adds `LO_ApiV2`. Request version 2, check the returned version and size, and cast the table pointer to `const LO_ApiV2*`. Its first member, `base`, provides all v1 functions with the same default behavior. Existing callers can keep requesting version 1.

`quote_sale(site, id, flags, &quote)` and `sell_with_flags(site, id, flags)` accept zero for ordinary resale rules. Pass `LO_SALE_FORCE_RESALE` to both to quote and sell an owned parcel despite its effective resale permission. Any unknown bits return `LO_INVALID_FLAGS` (14), even alongside the force bit. These two functions act on sales only. The pause market enforces the effective permission.

```cpp
const LO_Api* table = get_api(LO_API_VERSION_2);
if (table && table->version == LO_API_VERSION_2 && table->size >= sizeof(LO_ApiV2)) {
    const auto* land = reinterpret_cast<const LO_ApiV2*>(table);
    LO_Quote offer{};
    const LO_Result status = land->quote_sale(site, parcel_id, LO_SALE_FORCE_RESALE, &offer);
    // On LO_OK, show offer.current_balance and offer.resulting_balance.
    // When ready to commit, call land->sell_with_flags(site, parcel_id, LO_SALE_FORCE_RESALE).
}
```

The sale still requires current ownership, an authored Value, a supported gameplay session, and a valid balance. An explicit zero is valid. An unset price returns `LO_NO_VALUE`. The quote fills its output on `LO_OK`. The sale checks current terms again, uses the same economy write path as an ordinary sale, and publishes a normal `LO_SELL` event on success. The override applies to that call and leaves the authored setting in place. Check both return values and handle an older DLL by falling back to v1 for ordinary operations or disabling the forced action.

## Set resale permission with v3

Land Ownership 0.3.12 adds `LO_ApiV3`. Request version 3, check that the returned table reports version 3 and a size of at least `sizeof(LO_ApiV3)`, then cast it to `const LO_ApiV3*`. The `base` member provides the v2 functions, and `base.base` provides the v1 functions.

| Function | Result |
| --- | --- |
| `get_resale_permission(site, id, &permission)` | On `LO_OK`, fills `allowed` with the effective permission for an ordinary sale and `has_override` with whether the active save supplies that permission. Both fields are 0 or 1. |
| `set_resale_permission(site, id, allowed)` | Saves an explicit allow (1) or deny (0) for the active save, site, and parcel. Setting the same value already stored returns `LO_ALREADY_SET`. Setting a value equal to the authored default creates an override. |
| `clear_resale_permission(site, id)` | Restores the map author's current setting or its starter-based default. Returns `LO_ALREADY_SET` if there is no override. |

The calls accept owned and unowned parcels. The permission resolves from the active save's override first, then the map setting, then the starter-based default. A successful permission write preserves current credits, ownership, listing policy, and authored sidecar data. Ownership notifications are reserved for ownership changes. Earlier checkpoints in the same playthrough keep the latest confirmed permission. Explicit force flags still bypass the effective permission for a single sale.

A missing parcel returns `LO_NOT_FOUND`. A null output pointer or an allow argument above 1 returns `LO_INVALID_ARGUMENT` (15). Before the first managed checkpoint, setters return `LO_UNAVAILABLE`. Concurrent or conflicting records can return `LO_CONFLICT`. A failed managed write returns `LO_PROFILE_SAVE_FAILED` and leaves the previous permission in place.

## Ownership and persistence

`subscribe` returns a handle for ownership-change notifications, or zero if the listener could not be added. The callback runs on the gameplay thread after a successful in-session change and can query the updated owner. It receives the parcel ID, site, action and new owner. Notifications are for actual changes, including grants and revocations. Initialization, loading, failed actions and duplicate requests emit no event. Mutations from inside a change listener return `LO_UNAVAILABLE`. Keep the listener and user data alive until subscribing code calls `unsubscribe` on the game thread, before unloading the caller. Callbacks must return normally.

Land Ownership 0.1.41 uses Save Manager 0.1.9 for the playthrough ID, titles and resale overrides. The first committed checkpoint enables cash trades. Confirmed trades and resale changes are also recorded against that playthrough ID in the Save Manager transaction. This keeps changes paired with credits when an earlier checkpoint in the same playthrough is opened. **New** starts a separate ledger. The authored sidecar remains the source for geometry, Value, sale availability, and initial ownership and resale defaults.

`LO_CASH_UNAVAILABLE` indicates that the save has yet to write its first checkpoint or the managed transaction is unavailable. Eligible zero-value trades and direct grants or revocations use the next terrain checkpoint when no immediate write is available. A rejected transaction emits no ownership event. An uncertain debit requires recovery.

## Job-site inspection with v6

Land Ownership 0.1.30 adds `LO_ApiV6` for Dynamic Missions. The v1 through v5 tables keep their existing layouts and behavior. Call the v6 functions from the current local site thread.

| Function | Behavior |
| --- | --- |
| `replace_job_work` | Supplies the full active set of mission footprints. An area grants access on intersecting parcels. Areas marked `terrain_work` also authorize terrain changes within that footprint. An empty set revokes these grants. |
| `needs_job_inspection` | Reports whether a registered mission grants access on an unowned parcel. |
| `inspect_job` | Checks the registered mission on submission. `LO_OK` passes. `LO_CONFLICT` emits repair patches through a borrowed callback and marks them on the Parcels map. |

Cut and settled fill outside the active terrain footprints are recorded with the site checkpoint. Jobs on the same parcel share the repair record, and all active terrain footprints authorize work. These records use the submission tolerances and do not enter the five-minute fine window.

API v7 adds `submit_job` with legacy pricing. Call with `accepted_penalty = -1` to inspect and quote. A clean job or a job with a waived charge returns `LO_OK` with a zero charge. `LO_CONFLICT` returns the repair patches and the current penalty. Call again with the exact displayed amount to authorize payment. Land Ownership reinspects and returns an updated quote if the amount changed. A failed payment leaves the job and its repair record open. `LO_OK` permits completion, and the returned amount is the charge collected on that call. A playthrough receipt in Save Manager guards against duplicate payment if an older checkpoint is opened.

API v8 adds `submit_priced_job` with the same settlement behavior. The caller's pricing callback receives the borrowed repair patches and volume allowance for the current inspection and returns a whole-dollar charge. A zero charge waives the penalty. Use the pricing callback only to calculate a quote.

API v9 adds `job_site_mode` to distinguish `LO_JOB_SITE_TRACKED` from `LO_JOB_SITE_READ_ONLY` for previews and `LO_JOB_SITE_NO_PARCELS` for a tracked site with no authored parcels. Call on the site thread. `LO_UNAVAILABLE` indicates that the tracked site cannot currently provide ownership and inspection state. Dynamic Missions can keep the submission open until the tracked site is ready.

API v10 adds `submit_confirmed_job` for callers that need confirmation even when no money is due. With violations present, passing `-1` returns `LO_CONFLICT` and the current amount due, including zero. Resubmit with that exact quoted amount to settle the repairs. Clean inspections can still complete immediately.
