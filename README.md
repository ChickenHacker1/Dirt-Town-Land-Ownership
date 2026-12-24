# Land Ownership 0.1.41

This single-player beta uses Save Manager 0.1.9 for gameplay. Install both ZIPs together with hot reload off. Keep the older Land Ownership, Linked Saves and New Save Settings disabled. The editor remains available independently.

## Changes in 0.1.41

- Validate saved parcel records against the site before the wallet opens. Invalid records pause payments, trades and saves for this session. See Save Manager recovery for details. Sites without parcel rules still work.

## Changes in 0.1.40

- Purchases now stay recorded across earlier checkpoints and resale. Dynamic Missions 0.1.77 uses this history for parcel requirements. A zero-price buy counts. Starter land and grants do not.
- For older careers, load a managed checkpoint that recorded the purchase in Dynamic Missions once. A title by itself cannot establish how the parcel was acquired.

## Changes in 0.1.39

- Preview fines while editing map rules. Try any volume without writing it to the map. The preview uses the same rounding and cap as gameplay.

## Changes in 0.1.38

- Save Manager now collects titles, permissions, pending work and job repairs. The former land checkpoint and profile writers are retired.
- Purchases, sales and penalties use the active wallet. Cash Control 0.3.5 commits managed credits together with parcel changes. Global credits still rely on Dirt Town's own profile saves.
- Hosts carry saved land data without trading. Guests cannot change titles.

Author parcels directly on the terrain in Dirt Town's site editor. The **Parcels** button sits next to **Mission** in the bottom toolbar. Starting ownership is an authored value for a fresh playthrough. New parcels start with the checkbox clear.

## Use the pause map

In a single-player local site, pause and choose **Parcels** at the top-left of the Escape map. If that map is hidden, the button appears on an available minimap or near the top-right of the Escape card. The expanded view uses Dirt Town's own site map texture for roads and contours, and redraws native map annotations in the same world coordinates as the parcel outlines. The base texture uses the same resolution Dirt Town generates for Escape. If that texture is unavailable, the map uses a simple terrain relief. Drag to pan, scroll to zoom, and select a parcel on the map to see its details. **Back** or Esc returns to the pause screen. Green outlines show your parcels. Gold outlines show listed parcels with an authored value. A pause view outside the tracked site run can browse authored parcels with read-only access.

Each new save starts from the map author's **Starts player-owned** settings. Parcels and resale overrides belong to that playthrough. **New** creates a separate land ledger, and **Continue** restores the selected save's ledger. Checkpoints created during the same playthrough share the latest confirmed trades. The first successful checkpoint enables cash trades. Unowned **Always for sale** parcels stay listed. **Occasionally for sale** uses a stable 25% chance in each block of 36,000 saved gameplay ticks. Reopening the map or reloading the same point keeps the same offers.

The buy and sell price is the authored **Value**, including an explicit zero. Select a parcel and confirm the trade after checking the balance preview. An owned parcel with a value and **Allow resale** enabled can be sold under any sale policy. Its configured policy applies once it is unowned. A parcel with resale disabled cannot be sold. An unset Value is unavailable for transactions. Before the first managed checkpoint, paid trades are unavailable. Save a checkpoint to keep eligible zero-value trades and direct changes.

Other mods can query parcels, trade them, grant or revoke ownership, subscribe to ownership changes, or explicitly force a protected sale through API v2. API v3 also lets mods read, set, and clear save-specific resale permissions. The pause market uses an override when present. See the [Land Ownership API](LAND-OWNERSHIP-API.md).

Parcel details show **Access granted** or **Access denied**. Player-owned parcels have access. Blue outlines mark unowned parcels with an access grant. Dynamic Missions grants access automatically where active jobs intersect parcels and revokes it when those jobs complete or are abandoned. Selling a parcel still requires permanent ownership. Access grants are tracked for the current site run and expire when the site closes or reloads.

With Dynamic Missions 0.1.46 or later, job access lets players restore spill or cuts outside the job's terrain objectives. The ground is inspected when they submit the job. Small changes pass inspection. Repairs from the latest evaluation appear in orange on the **Parcels** map. The five-minute fine setting applies to unrelated unauthorized work.

Players can settle outstanding site damage with **Submit and pay**. Dynamic Missions 0.1.50 and later lets map authors configure job pricing in the Mission Editor. Land Ownership checks the terrain and records the payment when confirmed.

## Unauthorized land work

In the map editor, open the **Parcels** tool and expand **Unauthorized work (map)**. Select **Allow**, **Block**, or **Fine**. The policy is saved in the map's Land Ownership sidecar and applies on the next site load. Maps without an authored policy use **Allow**. Ownership and active access grants authorize work, and land outside parcel outlines is open for work.

- **`allow`** is the default and leaves terrain work unrestricted.
- **`block`** prevents digging and settled deposits on unauthorized ground. Loose material can still fall from a vehicle. The game can keep that material loose or settle it on adjoining ground that allows work.
- **`fine`** starts a five-minute gameplay timer when the first unauthorized terrain change is measured. At the check, the default allowance is 3 m³ of unrepaired cutting and 3 m³ of unrepaired fill per parcel. Returning affected ground cells toward their original elevation reduces the amount. With the defaults, 4 m³ of remaining cut costs $500 and 8 m³ costs $5,000. The fine draws from the native balance and can leave it negative. Pending work and its timer are saved with the terrain. Save Manager records paid fines per playthrough to prevent repeat charges after reload.

Selecting **Fine** in the editor shows **Volume tolerance**, **Base fine**, and **Volume for 10× fine**. Press Enter or click away to save each field. The base fine applies up to the first cubic metre over the tolerance. Each additional configured volume multiplies the fine by ten. Any single check is capped at $100,000.

Under **Penalty preview**, compare the tolerance, the first cubic metre over it and larger volumes. Enter **Test volume** to check a specific amount. For example, at the default rates, 6 m³ of unrepaired cut on one parcel costs $1,581. Cut and fill are assessed separately on each parcel. The $100,000 cap covers the combined charge for the check.

## Upgrade an existing save

Back up the entire profile. Test on a copy and save to a new slot before trading. Continue from that managed slot. Reopening the original unmanaged save can create a different playthrough. The first successfully checkpointed older playthrough on each site adopts the old shared titles and resale overrides. Later upgrades on the same site retain their own terrain-saved ownership and the map's starting settings. Starting **New** leaves previous holdings and the balance intact.

## Use the Parcels tool

1. With Dirt Town closed, put `Land-Ownership-0.1.41.zip` and `Save-Manager-0.1.9.zip` in `mods` beside `dirttown.exe`. Leave both zipped and disable previous versions.
2. Open a saved local site in the native editor and select **Parcels** beside **Mission**. The Parcels panel opens in the upper left with the native editor appearance. Drag its title bar to move it. Existing outlines appear on the terrain. Green marks parcels that start player-owned, blue marks the others, and gold marks the current selection.
3. Select **New parcel** and click the terrain to place corners. The preview snaps to existing parcel edges and gives their corners a larger capture area and priority. Once the draft is valid, its first corner gains a ring. Move the pointer into the ring to preview the closing edge, then click to save. **Finish parcel** also saves the outline. **Undo corner** removes your last point and **Cancel** drops the draft.
4. Click inside a parcel or choose it from the panel list to select it. Drag a visible corner dot to reshape the parcel, or drag inside away from the dots to move the whole outline. Corner drags snap to nearby parcel edges and give nearby corners priority. The preview stays at a valid position when the drag would cross another parcel or make an invalid outline. Whole parcels stop or slide at their neighbors. When facing edges are close enough, the moving edge can shift to close the gap and share the neighbor's line. Release over valid terrain to save the shown outline. Releasing over a panel or away from valid terrain cancels the drag.
5. Choose **Edit boundary** to insert, remove, or adjust several corners before saving. Click an edge to insert a corner, or select a corner and use **Remove corner**. **Apply boundary** saves the shown outline. Use **Starts player-owned** to set starting ownership. **Delete** asks for confirmation.
6. With a parcel selected, enter its optional **Value** in whole game-currency units and click **Set value** or press Enter. Zero is a valid value. **Clear** removes the value. Choose **Never for sale**, **Occasionally for sale**, or **Always for sale** under **Sale availability**. Parcels default to **Never for sale** and an unset value. **Allow resale** defaults off for parcels that start player-owned and on for other parcels. Turn it off to protect a parcel intended as a gift. Changing the checkbox saves an explicit choice that survives changes to starting ownership. The setting leaves Value and sale availability independent.
7. Close the panel, click **Parcels** again, or choose a stock tool to leave parcel editing. Finish or apply the active draft first. Save native site changes with Dirt Town's **Save** button.

**Show parcels** beside **Parcels** keeps saved outlines visible while the tool is closed. It starts checked each time you enter the site editor and stays set as you switch tools. The Parcels tool always shows its editing outlines, handles, and draft previews while it is active.

In the Parcels panel, Tab focuses a selector. Press Enter to open it, use the arrow keys to move through the options, and press Enter to choose or Esc to dismiss.

Committed parcel changes save automatically. If the panel reports **Unsaved parcels**, use **Retry save** before leaving the site. Parcels can meet at edges or points. The editor rejects overlapping areas as well as crossed, doubled-back, and zero-area boundaries. Existing overlaps load as saved. Select the parcel in the list and move or reshape it to clear the overlap. Each parcel supports up to 64 corners, and each site supports up to 256 parcels.

## Map files

An editable local site lives at `%APPDATA%\Dirt Town\<profile>\sites\<site>\<site>.toml`. Its parcels live beside it in `<site>.land-ownership.toml`. Keep both files together when copying or distributing a map. If you rename the native site and its folder, give the companion file the same new stem.

The mod uses format 1 companion files. Each entry has an `id`, a `starts_player_owned` flag, and an ordered `boundary` of `[x, z]` points in native meters. The closing edge is implicit. Optional fields are `value` (a non-negative whole number), `sale_availability` (`never`, `occasionally`, or `always`), and `allow_resale` (a Boolean). When `allow_resale` is absent, the parcel allows resale only if it does not start player-owned. Moves and boundary edits preserve IDs and metadata, and deleted IDs stay retired within their site.

## Compatibility and build

The native hooks target Dirt Town 0.2.0 public game ID `8bc760ee0dcf` (Steam build `27535554`). The mod uses the SDK's checked call hooks. Unsupported game builds leave the tool inactive. The isolated editor fixture covers direct corner drags, **Edit boundary**, whole-parcel movement, snapping, and metadata.

From an x64 Visual Studio developer prompt, run `build.cmd`, followed by `tests\run-editor-roundtrip.cmd` and `tests\run-runtime-market.cmd`. Pass the SDK folder as the first argument to override the default Steam path. Both tests accept the game executable as their second argument and map it privately. The managed transaction tests run through Save Manager's tests/run-land.cmd after building its core tests and all four providers. The legacy runtime test also checks wrapping in a separate fixture DLL that borrows its host's scaled ImGui fonts and frame.
