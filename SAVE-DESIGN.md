# Land Ownership 0.1.41 save design

Save Manager 0.1.9 owns the native checkpoint hooks and session identity. Land Ownership exports a version 2 provider. Only a ready single-player session on a local site can use the market. Host checkpoints carry the saved parcel payload unchanged.

## Parcel state

Save Manager restores provider snapshots, then Land Ownership checks the local site identity, titles, purchase history, repairs and fines before Cash Control opens the wallet. Terrain display bounds can arrive later. Import writes wait until the session is ready. A fatal parcel error also suspends an active session through Save Manager. Opening a different career creates a fresh session.

The authored sidecar supplies parcel geometry, listing terms and initial ownership. The checkpoint record `parcels` holds the site key, land identity, title and resale snapshots, fine window and job repairs. Starting New gets a distinct playthrough. Temporary mission grants expire at close.

Before the first confirmed checkpoint, free title changes stay in the next snapshot and paid trades wait. The playthrough record `titles` holds the latest committed ownership and resale permissions. Its revision takes precedence over terrain snapshots. A stale revision rejects the change before the debit. Each work window or job penalty has a separate `fine.` receipt. Managed credits commit alongside the change. Native global credits depend on Dirt Town's profile saves. An uncertain effect requires recovery and must never be charged again.

## Migration

The playthrough record `purchases` holds a site-bound set of parcel IDs. A first buy adds its ID in the title transaction, including a buy priced at zero. Resale, grants, revocations and starting titles do not alter that set. A free purchase before the first checkpoint travels in the parcel snapshot until the durable playthrough can receive it.

When loading a previous career, Land Ownership merges explicit `parcel_purchase` entries from the restored Dynamic Missions v2 checkpoint. Opening a checkpoint with this evidence once restores purchase history for older checkpoints of that playthrough. A title alone provides no proof of purchase.

Save Manager removes legacy parcel rows from native classes, ignores profile copies in terrain and passes checkpoint records to the provider. The provider reads scoped legacy titles, overrides and fine receipts from the original profile. The first eligible managed playthrough to adopt older shared titles commits a profile claim and its ledger in one transaction. New games skip adoption. Continue from the managed copy after import.

Run Save Manager's tests/run-land.cmd after its core tests and all provider builds. The legacy native fixture stays isolated under tests and exercises the old serialization paths for regression coverage.
