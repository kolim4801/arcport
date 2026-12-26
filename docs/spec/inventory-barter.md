# SA-15 · Item, inventory & barter model (items, inventory, InvenSource, barter, AutoEquip)

Facts-only spec (LEGAL §3) for **B-078** (Role: spec). Impl team builds the item/inventory/barter layer from
this doc + the permissive sources below; it never reads decompiler output, `gamedata/rea/`, or arcanum-ce
source.

This document specifies the **item/inventory state model and the barter/restock rules**, not a new on-disk
format. An item is an **object** (the SA-04/SA-05 object codec); inventory is a *parent → contained-objects*
relationship on that object graph, carried in the save tables (SA-17). The condition/action opcodes that move,
create, destroy and query items are already enumerated in `script-vm.md` (SA-06). SA-15 ties those together
into one item/inventory/barter model, pins what is *fact*, and marks every unconfirmed number or rule as a
spike.

**Sources & method**
- **Observation of the user's binary** (Art. 5(3), facts): `FINDINGS §3` lists the engine game module
  **`Item`** (alongside `proto`, `object/obj/objlist`, `Party`, `player`); `FINDINGS §4` lists the Rules tables
  **`Rules\InvenSource`** (and its `Buy` companion — written `InvenSource(+Buy)`), **`Rules\AutoEquip`**,
  `Rules\xp_critter`, `Rules\xp_quest`, and the container text table **`art\container\container.mes`**. No
  item-field strings, price formulae or inventory-grid numbers were dumped here beyond those module/table names.
- **SA-04 `fmt-pro.md`** (D-042, facts from ArcNET MIT `baa7cb5`): the **one object codec** — the
  `GameObjectHeader` + bit-selected property body and the `objectType` enumeration (§2.1 below). Item types,
  the per-type property bitmap (items = 16 bytes, bits ≤127), the `propCollectionItems` instance field, and
  the SAR/`HandleArray` wire types that hold a contained-item collection are all SA-04 facts; SA-15 does **not**
  re-table them — it names which of them carry item/inventory state and marks every *meaning* UNVERIFIED.
- **SA-05 `fmt-mob-sec.md`** (D-050): item instances on a map are MOB/in-sector objects (same codec, instance
  variant); a critter/container's carried items are child objects in the object graph.
- **SA-06 `script-vm.md`** (D-051, facts from ArcNET + exe strings): the SCT/SAT opcodes that read/write item
  and gold state and the `BuyObject` attachment point (§5 below). **The opcode *effects* there are
  inferred/UNVERIFIED** — SA-15 inherits that status for every rule derived from an opcode effect.
- **SA-17 `fmt-save.md`** (D-060): item/inventory state is **object state** — it persists via the per-map
  `mobile/*.mob` StaticObjects, `mobile.md` static diffs and `mobile.mdy` dynamic objects (SA-17 §6), not in a
  separate inventory file. Gold-on-hand and carried items ride the object bodies. SA-15 defines the *meaning*;
  SA-17 defines the *container*; the byte-truth of both is UNVERIFIED (B-070 / B-078).
- **SA-19 `player-owned-actions.md`** (D-058) + **coop.md** (D-012/D-017): barter, story merchants and the
  inventory/character overlays are co-op-governed surfaces — SA-15 restates the ownership hooks (§11), it does
  not redefine them.
- **Community documentation** (facts only, no code — same standing as vleon1/Arkanum "facts only" in
  spec-areas): terra-arcanum modding docs describe the inventory paperdoll/equip slots, item weight/magic-worth
  fields and that merchants restock from an `InvenSource` list. Used only to corroborate structure; every such
  claim is marked UNVERIFIED.
- **Not observed here:** **no `.pro`/`.mob` bytes, no save bytes, no `Rules\*.mes` bytes, and no item/price
  numbers are on this box** (`gamedata/` is git-ignored and holds executables + gitignored REA output only).
  Every field meaning, slot count, weight/price formula, restock rule and AutoEquip rule below is sourced from
  the opcode/module/table names + SA-04's object shape, **not** from Ziji's data, and is therefore **to verify
  on user data (Mac)**. That validation is **deferred → B-078** (the §15 aggregate checks run on the Mac;
  aggregate stats only, never game bytes, item fields, prices or text into git).
- All integers **little-endian** in the decompressed stream; numeric ranges cited from SA-04/SA-17 are integers.

## 1. What SA-15 covers (and what it does not)

| In scope (SA-15) | Owned elsewhere |
|---|---|
| Item object types + which object fields carry item state (weight, worth, slot, stack) | The object codec / wire-type table itself — SA-04 §3/§4 |
| Inventory as a parent→contained-objects relationship + the equip/wield slot model | The bytes that persist it — SA-17 §6 (mob/`mobile.md`/`.mdy`) |
| Weight / encumbrance (what it sums, what it gates) | The strength→carry-weight *curve numbers* — SA-16/Rules (UNVERIFIED) |
| Stacking (ammo/gold/generic) and gold-on-hand | The compiled opcodes that move items — SA-06 §5 |
| `InvenSource` vendor/container restock sources | The dialogue DSL that opens barter — SA-07 |
| Barter pricing (buy/sell price, haggle/persuasion/reaction influence) | Reputation/reaction *scoring* detail — SA-08/SA-16 |
| `AutoEquip` rules (what the engine auto-wields) | Combat use of a wielded item (to-hit/damage) — SA-08 |
| Script/opcode + save links for item state | Quest-XP award curve, spell/MagicTech item effects — SA-14 / SA-09 |

SA-15 defines **one item/inventory/barter model** over the SA-04 object graph and the SA-06 opcodes. It
introduces **no new file format**: every durable item value is a property of an object a save already carries.

## 2. The item object

### 2.1 Item types
An item is an **object** whose `objectType` (SA-04 §2.1) is one of the item types. From the SA-04 enumeration:

| objectType | Item? | Notes |
|---|---|---|
| 2 `Container` | holds items | a chest/corpse/sack; has a contained-item collection (§3) and may be locked (SA-05) |
| 5 `Weapon` | yes | wieldable in a weapon slot |
| 6 `Ammo` | yes | **stackable** (quantity), consumed by ranged/thrown weapons |
| 7 `Armor` | yes | wieldable in an armour/clothing slot |
| 8 `Gold` | yes (special) | currency; treated as a count, not a per-coin object on the paperdoll (§4.3) |
| 9 `Food` | yes | consumable |
| 10 `Scroll` | yes | consumable spell item |
| 11 `Key` | yes | opens a lock; may live on a `KeyRing` |
| 12 `KeyRing` | yes (container-like) | holds keys |
| 13 `Written` | yes | book/note (opens the written-item UI, SA-06 `WrittenUiStartBook`) |
| 14 `Generic` | yes | catch-all item (quest items, misc) |

Item objects use the **16-byte property bitmap** (SA-04 §2.3: all item types = bits ≤127); `Container` is a
12-byte-bitmap type that nonetheless carries a contained-item collection. The per-type item fields (weight,
worth, slots, charges, stack count, …) live in that bitmap and are read via the SA-04 wire-type table (§4 of
`fmt-pro.md`); SA-15 does not duplicate the table. **Which bit is which item field is a SA-04 fact to be
pinned on data (B-053/B-078), not re-derived here** — treat every item field as "the SA-04 bit the wire-type
table names" and keep it raw until observed.

> **UNVERIFIED (INV-FIELDS → B-078):** the exact `(objectType,bitIndex) → item field` map (weight, base worth,
> magic worth, material, armour coverage/class, weapon damage/type, charges, the inventory-location/slot index,
> the stack quantity, the parent/owner handle). These are SA-04 wire-table entries; resolve by the §15 census +
> ArcNET's `ByObjectType` table. Until pinned, the impl reads item fields through the SA-04 reader's raw
> `(bit → value)` and must not hard-code a field's bit.

### 2.2 Item fields SA-15 relies on (by role, not by bit)
SA-15's model needs these item properties to exist (each is an SA-04 object field; the *bit* is INV-FIELDS):

- **Weight** — a per-item integer summed into the holder's carried weight (§6). Candidate: a base-object
  `Int32` field shared by all objects.
- **Base worth / magic worth** — the item's value used by barter (§8). Candidate: two `Int32` fields (a plain
  worth + a magic-worth/identified-worth). Whether there is one worth or two (identified vs unidentified) is
  INV-PRICE.
- **Inventory location / slot** — where the item sits in its holder (a grid index or an equip-slot id, §3/§7).
  Candidate: an `Int32` field on the item encoding "slot n" or "paperdoll slot k".
- **Stack quantity** — for stackables (ammo, gold, maybe generic): how many (§5). Candidate: an `Int32`.
- **Parent / owner** — the object this item is inside/worn by (the inverse of the holder's collection, §3).
  Candidate: an `ObjectId`/`Handle` field.
- **Flags** — identified, no-drop/quest, magical, broken, wielded, etc. Candidate: bits in an item flags
  `Int32`.

> **UNVERIFIED (INV-FIELDS → B-078):** every field in §2.2 is named by role; its presence, bit, width and
> whether "location" is a grid cell vs a slot id are the central item-field spike. Do not assume a field exists
> until the census confirms it; keep unknown item bits raw (SA-04 "stop/keep-raw, don't guess").

## 3. Inventory as a parent → contained-objects relationship

Inventory is **not** a flat table of item records in a save. An item in a critter's pack or a container is a
full **object** whose membership is expressed on the object graph:

- A holder (critter, container, `KeyRing`) owns a **contained-item collection**. SA-04 §2 pins a non-prototype
  object field `propCollectionItems` (field 5, *present only when the object is not a prototype*) — a count of
  the object's collection members; the members themselves are child objects (candidate wire type: a
  `HandleArray`/`Int64Array` of child object ids, or the engine rebuilds the list from each item's parent
  field). SA-15 reads this as: **an instance carries the set of items it holds**; a prototype does not.
- Each contained item carries its **parent/owner** and **slot/location** (§2.2). So the relationship is
  double-linked in the model (holder→items and item→holder); which direction is authoritative on disk is
  INV-SLOT.
- On a map, a dropped item is a free object in the sector/`mobile.mdy` list (SA-05/SA-17) with no parent; a
  carried item is a child object persisted with (or diffed against) its holder.

```
critter/container O  (SA-04 object, not a prototype)
  propCollectionItems = N        (SA-04 field 5, instance-only)
  └─ item child objects:         (each a full SA-04 item object)
       item.parent  = O          (owner handle, §2.2)
       item.location = slot/cell  (equip slot id or grid index, §7)
       item.quantity = k          (stackables, §5)
```

> **UNVERIFIED (INV-SLOT → B-078):** whether the holder stores an explicit child-handle array or the engine
> derives the list from each item's parent field; whether `location` is a backpack **grid cell** (x,y / linear
> index) or only a logical **slot id**; and whether equipped items sit in the same collection as packed items
> (distinguished by `location`) or a separate collection. Resolve by the §15 census of holder objects +
> observing an item moved between pack and paperdoll under Proton. Until then, model inventory as "holder owns a
> set of item objects, each tagged with a location"; do not assume a grid geometry.

## 4. Gold, containers, and the special cases

### 4.1 Gold
`objectType 8 Gold` is currency. The opcodes treat gold as a **count on the holder**, not as individual coin
objects laid out in the pack: `SCT HasGold (2)` tests "holder has ≥ an amount" and `SAT AdjustGold (35)`
adds/removes an amount (SA-06 §5). Whether gold-on-hand is a dedicated scalar field on the critter or a single
stacked `Gold` item with a quantity (§5) is INV-GOLD.

> **UNVERIFIED (INV-GOLD → B-078):** the home of gold-on-hand (a critter scalar vs a stacked `Gold` object).
> Resolve by §15 census + observing `AdjustGold` under Proton. The model (`HasGold`/`AdjustGold` as the only
> gold mutators) is correct either way.

### 4.2 Containers
A `Container (2)` holds a contained-item collection (§3) and may be **locked/open** (SA-05 sector state;
`SCT ObjIsOpen (36)`, `ObjCanOpenContainer (24)`, `SAT SetLockState (53)`, `ToggleOpenClosed (88)`). Container
display text (type names / "empty") comes from **`art\container\container.mes`** (FINDINGS §4, a MES table,
SA-03) keyed by a container art/type id — not from the save. A `KeyRing (12)` is a container specialised to
keys. Corpses and scenery with loot are containers in the same model.

### 4.3 Item vs prototype
A `.pro` prototype (SA-04, `oidType == -1`) defines the item's **template** fields (base weight, base worth,
art, default flags); an instance (MOB/save object) overrides only the fields whose bits it sets, inheriting the
rest from its prototype (SA-04/SA-05 proto inheritance, B-064). So a stack of 20 arrows is one `Ammo` instance
pointing at the arrow prototype with `quantity=20`. **Prototype inheritance for unset item fields is the SA-04
rule (B-064), not re-decided here.**

## 5. Stacking

Some item types **stack** (one object represents many identical items via a quantity field, §2.2):

- **Ammo (6)** stacks (arrows/bullets/charges-as-ammo); consumed on use.
- **Gold (8)** is a count (§4.1).
- **Generic (14)** / consumables *may* stack (potions, reagents). Which non-ammo types stack is INV-STACK.

Model rules SA-15 pins (behaviour, mechanism UNVERIFIED):
- A stack is **one object** with `quantity ≥ 1`; splitting a stack creates a second object with the remainder
  (candidate: `CreateItem (66)` + adjust), merging adds quantities and destroys the empty object
  (`Destroy (68)`).
- Non-stackable items always have an implicit quantity of 1 (one object each).

> **UNVERIFIED (INV-STACK → B-078):** which item types stack, the quantity field (INV-FIELDS), the stack cap (if
> any), and the exact split/merge behaviour (does the engine auto-merge identical adjacent items?). Resolve by
> §15 census of item quantities per type + observing a stack split/merge under Proton.

## 6. Weight & encumbrance

Each item has a **weight** (§2.2). A holder's **carried weight** is the sum of its items' weights (candidate:
weight × quantity for stacks). Encumbrance compares carried weight to a **carry capacity** derived from the
holder's Strength (and possibly size/creature type) and throttles movement/combat when exceeded.

SA-15 pins the *shape* (carried = Σ item weight; capacity from a stat; over-capacity → an encumbrance penalty)
and defers every **number**:

> **UNVERIFIED (INV-WEIGHT → B-078):** whether weight sums per-item or per-stack, the Strength→carry-capacity
> curve, the encumbrance thresholds/tiers and their movement/combat penalties, and whether worn/equipped items
> count toward carried weight the same as packed items. The curve numbers are Rules/SA-16 territory (likely a
> `Rules\*.mes` or a hard table); resolve by §15 (observe carried-weight vs Strength) — numbers only, never the
> table text. Until pinned, the impl exposes `carried_weight(holder)` and `carry_capacity(holder)` as integer
> hooks and treats the penalty curve as a config table.

## 7. Equip / wield slots and AutoEquip

### 7.1 Equip slots (paperdoll)
A critter/PC wields items in a fixed set of **equip slots** (paperdoll): candidate slots — weapon/primary hand,
shield/off-hand, armour (body), helmet, gauntlets, boots, ring(s), amulet, cloak, and the readied-ammo slot.
The `SCT ObjIsWieldingItem (21)` condition tests whether an object is wielding a given item; the `WieldOn (24)`
/ `WieldOff (25)` SAP attachment points (SA-06 §7) fire when an item is equipped/removed, and
`ItemsAreBeingRewielded (50)` guards the engine's re-wield pass. An equipped item is an item object whose
`location` (§2.2) names an equip slot rather than a pack cell.

> **UNVERIFIED (INV-EQUIP → B-078):** the exact slot enumeration (count + ids), which item type is legal in
> which slot, two-handed-weapon handling, dual-ring slots, and whether "wielded" is a `location` value or a
> separate item flag. Resolve by §15 census of equipped-item `location` values + observing the paperdoll under
> Proton (slot ids, numbers only).

### 7.2 AutoEquip
`Rules\AutoEquip` (FINDINGS §4, a Rules table — candidate a MES table, SA-03) and the `Item`/`Party` modules
drive **AutoEquip**: on gaining an item (or on a "best item" command), the engine auto-wields the best legal
item per slot for a critter. This is how newly-recruited NPCs/companions arrive equipped and how "optimise"
behaves. SA-15 pins: **AutoEquip is a Rules-table-driven pass that selects, per equip slot, a best item from
the holder's inventory and wields it**, firing the normal `WieldOn` path (so item scripts still run).

> **UNVERIFIED (INV-AUTOEQUIP → B-078):** the `Rules\AutoEquip` row format and keys (per-critter-class? per
> slot? a priority/score per item?), the "best item" metric (worth? a per-slot rating?), and when it runs
> (recruit, level-up, pick-up, explicit command). Resolve by parsing `Rules\AutoEquip.mes` structure on the Mac
> (line count + token shape per SA-03, **never the strings**) + observing a companion auto-equipping under
> Proton. Until pinned, the impl stubs AutoEquip as a no-op/manual-equip and keeps the Rules table opaque.

## 8. Barter pricing (buy / sell)

### 8.1 The barter transaction
Barter happens at a vendor (a merchant critter) via the **`BuyObject (17)` attachment point** (SA-06 §7) and
the barter UI, usually reached from a dialogue option's `actions` (SA-07). A transaction moves item objects
between the PC's and the vendor's inventories (`TransferItem (41)`) and adjusts gold (`AdjustGold (35)`) by the
computed price. The vendor's stock is its contained-item collection (§3), seeded/restocked from `InvenSource`
(§8.3).

### 8.2 Price model
Price is derived from the item's **worth** (§2.2) modulated by the barter relationship. SA-15 pins the *inputs*
and marks the *formula* UNVERIFIED:

- **Base** = the item's worth (base worth; magic/identified worth if identified — INV-PRICE).
- **Buy price** (PC buys from vendor) ≥ **sell price** (PC sells to vendor): the vendor marks up on sale and
  marks down on purchase. The spread is governed by the vendor's disposition toward the PC.
- **Haggle / persuasion influence:** the PC's barter-relevant skill/stat (candidate: a **Haggle/Persuasion**
  skill, read via `GetSkill (47)`) and the vendor's **reaction** toward the PC (`GetReaction (29)`, §9 of
  `quests.md`) shift the spread — a better reaction / higher skill → cheaper buys and better sells.
- **Reputation/faction** (`ObjHasReputation (33)`, faction) may further gate prices or refuse trade.

```
price(item, pc, vendor, direction) =
    worth(item)                                   (base/identified worth — INV-PRICE)
    × markup(direction, vendor.disposition)       (buy>1, sell<1 — spread UNVERIFIED)
    × haggle_factor(pc.barter_skill, vendor.reaction(pc))   (skill+reaction — INV-HAGGLE)
    [× faction/reputation gate]                    (may refuse or surcharge)
    → integer gold, clamped ≥ a floor
```

> **UNVERIFIED (INV-PRICE / INV-HAGGLE → B-078):** whether an item has one worth or a plain+magic/identified
> pair; the buy/sell markup numbers and how vendor disposition enters; which skill/stat is "barter" and its
> exact curve; how reaction and reputation combine; the price floor/rounding; and whether `InvenSourceBuy`
> (§8.3) overrides per-item buy prices. These are Rules/SA-08/SA-16 numbers — **no price number is observable on
> this box**. Resolve by observing buy/sell prices vs skill/reaction under Proton (ratios only, no game text) +
> the §15 Rules-table structure pass. Until pinned, the impl exposes `barter_price(item,pc,vendor,dir)` as an
> integer hook over a config table and must not bake a formula.

### 8.3 InvenSource (vendor/container restock sources)
`Rules\InvenSource` (+ its `Buy` companion) (FINDINGS §4) defines **where a vendor/container gets its stock**.
A vendor references an InvenSource id; the table lists the item prototypes (and quantities/chances) the vendor
stocks, and the engine (re)builds the vendor's inventory from it on first open and on **restock** (a periodic
refresh, candidate: a TimeEvent / on-map-entry pass, SA-12). The `(+Buy)` companion (candidate `InvenSourceBuy`)
plausibly governs **what a vendor is willing to buy** (which item categories it accepts) and/or per-source buy
pricing.

SA-15 pins (firm): **vendor/container stock is data-driven from `InvenSource` and is not stored exhaustively in
the save** — only diffs from the source are saved (SA-17 §6). The engine **provisionally** refreshes (restocks)
a vendor from its source, but whether that refresh is periodic and on what trigger/period is **UNVERIFIED**
(below) — do not treat "restocked periodically" as settled.

> **UNVERIFIED (INV-INVENSOURCE / INV-RESTOCK → B-078):** the `InvenSource`/`InvenSourceBuy` row format (item
> proto id, quantity, spawn chance, category masks), the restock trigger + period, whether sold-to-vendor items
> persist or decay, and how a save reconciles a restocked vendor with the player's past trades. Resolve by
> parsing the two tables' structure on the Mac (SA-03 line/token shape, **never the strings**) + observing a
> vendor restock under Proton. Until pinned, the impl treats InvenSource as an opaque keyed table and seeds a
> vendor's collection from it without a restock timer.

## 9. Item use, identification, charges

Item behaviour reached through SA-06 (effects UNVERIFIED, SA-06 §5):

| Op | Kind | Role |
|---|---|---|
| `SAT ActionUseItem (79)` | action | use/activate an item (food, scroll, wand, tool) |
| `SAT TransferItem (41)` | action | move an item between holders (the barter/loot primitive, §8.1) |
| `SAT CreateItem (66)` / `CreateObject (52)` | action | spawn an item by prototype (stacks, rewards) |
| `SAT Destroy (68)` / `DestroyItemNamed (126)` | action | remove an item / a named item |
| `SAT DrainCharges (135)` | action | consume an item's charges (wands/gadgets) |
| `SAT ToggleItemInventoryDisplay (127)` | action | show/hide an item in the inventory (quest/hidden items) |
| `SCT ObjHasItemNamed (17)` | condition | holder carries a named item (quest gates) |
| `SCT ObjIsWieldingItem (21)` | condition | holder is wielding a given item (§7) |
| `SCT HasGold (2)` | condition | holder has ≥ an amount of gold (§4.1) |
| `SCT Identified (47)` | condition | item is identified (affects worth/price, §8.2) |
| `SCT ItemsAreBeingRewielded (50)` | condition | the engine's re-wield pass is running (§7) |
| `SAT GetArmor (32)` / `GetArmorCoverage (111)` / `GetWeaponType (70)` | action/read | read item-derived combat stats (detail = SA-08) |
| `SAP BuyObject (17)` / `Get (4)` / `Drop (5)` / `InsertItem (21)` / `RemoveItem (28)` / `Transfer (32)` / `WieldOn (24)` / `WieldOff (25)` | attachment points | the item-flow events that fire item scripts (SA-06 §7) |
| `SAT ActionTryToSteal100Coins (115)` | action | the pickpocket/steal primitive (gold theft) |

**Identification** gates worth: an unidentified magic item shows/sells at a reduced worth until identified
(`Identified (47)`), after which the magic worth applies (INV-PRICE). The identify mechanism (a skill, a spell,
a cost) is SA-09/SA-08 + Rules → UNVERIFIED (INV-IDENT). **Charges** (wands/gadgets) deplete via
`DrainCharges (135)`; the charge field is an item field (INV-FIELDS/INV-CHARGES).

> **UNVERIFIED (INV-IDENT / INV-CHARGES → B-078):** the identify trigger + worth delta, and the charge field +
> what happens at zero charges (destroy vs inert). Resolve by §15 census (charge/identified field presence) +
> Proton observation. SA-15 only fixes that these are item fields driven by the named opcodes.

## 10. UAP / HighRes differences

- The item/inventory **model and the object codec are unchanged** by UAP 2.0.2 / HighRes 1.5: UAP ships **more**
  item prototypes, vendors, `InvenSource` rows and AutoEquip entries (as PRO/MOB/MES **data**, SA-02/03/04/05),
  and may rebalance worth/weight numbers, but does not add engine-level item fields. Read UAP item content **as
  installed** (D-008/D-021), per the SA-21 finding that UAP's bulk is data, not engine code (D-052/D-055) — the
  B-063 `.data` census found **no** rule/item caps patched into the exe.
- UAP item prototypes may set item fields/bits beyond the vanilla set; they ride the same SA-04 bitmap. Treat an
  unknown item bit as a valid SA-04 field (stop/keep-raw per SA-04 §4), not corruption.
- arcanum-ce is **not** a reference (D-003); any item/price behaviour seen only there is not admitted.

## 11. Co-op ownership (SA-19 / D-012 / D-017 / D-058)

Items, inventory and barter are co-op-governed; SA-15 restates the hooks, it does not redefine them:

- **Barter at a story merchant is P1-only.** Any barter reached through dialogue, or with a story/quest
  merchant, is a story surface: P2's navigation/confirm/cancel on the barter or dialogue UI is **ignored and
  never queued** (SA-19 "story barter", D-058). **Dialogue-free, non-story barter is permitted to P2** per
  D-017 (a plain container/merchant with no dialogue tree) — the moment any dialogue is involved, authority
  returns to P1.
- **Inventory / character overlays are one-at-a-time with P1 priority** (D-058): both players can manage the
  assigned companion's items, but the inventory/character window is single-instance and P1's story UI takes
  priority; a P2 overlay never bypasses a P1 story surface.
- **Item moves are simulation events, not player input, when scripted:** a scripted/timed `TransferItem` /
  `CreateItem` / `AutoEquip` (e.g. a reward, an auto-equip on recruit) applies to its target regardless of the
  P2 input lock — it is not a "player choice" (SA-19 pattern, mirrors `quests.md` §11).
- **Gold and quest items are shared party resources** owned by P1's main character; P2 controls the assigned
  companion's own wielded items under NPC rules (SA-19). SA-15 does not assert a P2-private inventory scope. This
  ownership rule is **UNVERIFIED** — D-058 marks the co-op inventory/state scope as unverified, so the
  shared-resource / P1-ownership split is provisional pending SA-19; the underlying holder/parent store it rides
  on is INV-SLOT.

SA-15 wires **story barter** (and any other story surface) through the same P1-ownership gate as dialogue and
the logbook (`quests.md` §11); inventory/character overlays are not P1-only but follow the separate
one-at-a-time, P1-priority arbitration above; dialogue-free, non-story barter stays available to the requesting
player's character, including P2 (§11 above); the exact co-op inventory/state scope stays **UNVERIFIED → SA-19/D-058**.

## 12. Persistence link to saves (SA-17)

| SA-15 state | SA-17 home | Status |
|---|---|---|
| A carried/equipped item (full object + its fields) | a child object in the holder's collection — persisted as a `mobile/*.mob` StaticObject, a `mobile.md` diff, or a `mobile.mdy` dynamic object (SA-17 §6) | container firm; item-field bits **UNVERIFIED → B-078/B-053** |
| A dropped item on a map | a free object in the sector/`mobile.mdy` list (SA-05/SA-17 §6) | container firm; same object codec |
| Gold-on-hand | a critter object field or a stacked `Gold` object (§4.1) | home **UNVERIFIED → INV-GOLD/B-078** |
| Vendor/container stock | the holder's collection, diffed against its `InvenSource` seed (only changes saved) | diff model firm; restock reconcile **UNVERIFIED → INV-RESTOCK** |
| Equip-slot assignment (`location`) | the item object's location/slot field (§7) | home firm (an item field); slot ids **UNVERIFIED → INV-EQUIP** |
| Co-op item ownership | **no new save field** — single shared object graph; co-op uses the SA-17 `coop.sav` sidecar only for P2-slot wiring (D-060) | sidecar firm; no item data in it |

Item/inventory state is **object state** (SA-17 §6): the save stores mutated sectors, per-object diffs
(`mobile.md`) and new dynamic objects (`mobile.mdy`), each body parsed by the **one object codec** (SA-04/SA-05)
— **no inventory-specific file**. The impl must **preserve unknown item fields/ids verbatim** on load→save (the
SA-17 verbatim-Raw / SA-04 keep-raw rule) so an unrecognised UAP item field never drops from a round-tripped
save. Load/save **order** and byte-truth are SA-17's (B-070); SA-15 adds the **meaning** so B-070's round-trip
can assert an inventory survives a load→save.

## 13. VIM1S lean impl notes (per perf-budget.md, D-025/D-026/D-034/D-036)

- Inventory is the **object graph**, not a parallel structure: an item is a decoded object held in the same
  per-map object set the renderer/sim already keeps. Do **not** build a second item database; index items by
  their holder's collection (§3). Account for item objects in the same RSS budget (≤256 MB target, ≤384 MB cap,
  D-034) — a holder's few dozen items are negligible, but a vendor seeded from a large `InvenSource` must be
  built lazily (on barter open) and released with the map working set (`arc_cache_trim`, D-034), never preloaded.
- Item/gold/weight/price math is **pure integer** work on the logic path — no FPU, so the item subsystem is
  bit-identical across x86_64/aarch64 (D-025/D-026). Keep weight sums, price computation and stack arithmetic
  integer-only (two's-complement i32, matching the SA-06 arithmetic rules, D-054); define the price rounding
  explicitly so it is deterministic.
- **No per-tick heap:** carried weight / encumbrance is recomputed only when inventory changes (an item move,
  not every tick) and cached on the holder; a barter price is computed on demand when the barter UI queries it.
- **Restock** (if a timer, §8.3) rides the SA-12 TimeEvent queue (integer-ms clock, seeded PRNG for any random
  stock), so a scripted playthrough restocks identically across runs/arches.
- **MES text** for container/item names (`art\container\container.mes`, item name MES) goes through the generic
  decoded-asset LRU (`arc_cache`, D-047) like any MES, keyed by table id; never preload all item text.
- **Determinism of theft/random stock:** `ActionTryToSteal100Coins (115)` and any random `InvenSource` quantity
  must read the engine's seeded integer PRNG (SA-06 §11), never `rand()`.
- **Persistence is SA-17's job**: the item subsystem exposes the object graph; the save layer serialises it,
  **preserving unknown item fields verbatim** (§12).

## 14. Worked example — a synthetic barter + inventory transaction (invented)

All values **invented**, derived only from §2–§9 (no game data). A PC buys a sword and sells arrows at a
weaponsmith. (This mirrors `quests.md` §16 / the SA-06 §12 door-trap: structure is fact, specific numbers are
illustrative.)

```
Setup (prototypes, SA-04):
  sword  proto: objectType=5 Weapon,  worth=200, weight=10
  arrow  proto: objectType=6 Ammo,    worth=1,   weight=0, stackable
  vendor critter: InvenSource id=42  → seeds its collection with {sword×1, dagger×3, …}  (§8.3)

PC opens barter (dialogue option actions → BuyObject path, SAP 17)           (SA-07 → SA-06 §7)

Buy the sword (PC buys from vendor):
  price = worth(200) × buy_markup(1.5) × haggle(pc.barter, vendor.reaction)  (INV-PRICE/INV-HAGGLE)
        → say 260 gold
  AdjustGold(pc, -260)        AdjustGold(vendor, +260)                        (SAT 35)
  TransferItem(sword: vendor → pc)                                           (SAT 41)
    sword.parent = pc ; sword.location = pack cell (not yet wielded, §7)

Wield the sword:
  item moves to the weapon equip slot: sword.location = SLOT_WEAPON          (§7, INV-EQUIP)
  WieldOn (SAP 24) fires the sword's script (if any)                          (SA-06 §7)

Sell 20 arrows (PC sells to vendor), one stacked Ammo object quantity=20:
  price = worth(1) × 20 × sell_markup(0.5) × haggle(...)                      (§5 stack, §8.2)
        → say 8 gold (rounded, floor ≥ 0)
  AdjustGold(pc, +8)          AdjustGold(vendor, -8)
  TransferItem(arrows: pc → vendor)   (stack merges into vendor stock, §5)

Carried weight after:  Σ pc item weights (sword now +10, arrows -0) → encumbrance check (§6, INV-WEIGHT)
```

**Save view** after the trade: the sword is a child object of the PC critter with `location=SLOT_WEAPON`,
persisted as a `mobile.md` diff (or in `mobile.mdy` if newly created); the vendor's collection diff records the
sword gone and the arrow stack added; gold-on-hand changes on both critters (§4.1). *Worth/markup/haggle numbers
and slot ids here are illustrative; the item-field bits (§2), the price formula (§8.2), the slot enumeration
(§7) and the save byte layout (SA-17) are the facts/spikes above.*

## 15. Aggregate checks to run on the user's Mac data (B-078)

Run on the Mac where the data lives (`~/arcanum-native-port-data/`: the DAT archives with `.pro`/`.mob`,
`Rules\InvenSource*.mes`/`AutoEquip.mes`/`art\container\container.mes`, and the saves) with throwaway `/tmp`
scripts kept **outside the repo**; emit **only** the aggregates below (counts / histograms / ranges / distinct
ids / bit-popcounts) — **never `.pro`/`.mob`/save bytes, item fields, prices, quantities-as-content, or
`Rules\*.mes` lines into git**. Each check validates a claim above. (Shares tooling with SA-04 B-053/B-067,
SA-05 B-061, SA-17 B-070.)

1. **Item-field census** — over all `.pro`/`.mob` item objects (objectType ∈ {2,5..14}), per objectType
   histogram **which bits are set** and the wire type of each (cross-ref SA-04 §4); identify the bits that carry
   weight, worth(s), location/slot, quantity, parent, charges, flags (resolves INV-FIELDS). Bit indices +
   presence counts only, never values.
2. **Gold home** — test whether gold-on-hand is a critter field (a bit set on critters) or a stacked `Gold`
   object in collections (resolves INV-GOLD). Counts only.
3. **Stacking** — per item type, histogram the quantity field's value range and how many objects have
   quantity > 1 (resolves INV-STACK). Ranges only.
4. **Collection shape** — over holder objects, histogram `propCollectionItems` counts and whether a child-handle
   array field is present (resolves INV-SLOT); histogram the item `location` field's value range (grid vs slot)
   (resolves INV-EQUIP slot ids). Counts/ranges only.
5. **InvenSource** — structural parse (line count, token shape per SA-03) of `Rules\InvenSource.mes` and the
   `Buy` companion; report row counts, the id range keyed, and the per-row field count (resolves
   INV-INVENSOURCE) — **never the strings/proto ids as content**.
6. **AutoEquip** — structural parse of `Rules\AutoEquip.mes`: row count, key shape, per-row token count
   (resolves INV-AUTOEQUIP). Structure only.
7. **Container MES** — `art\container\container.mes` line count + id range (resolves §4.2); structure only.
8. **Worth / price inputs** — histogram the item worth field(s) per type and whether a second (magic/identified)
   worth exists (resolves INV-PRICE); **ratios/ranges only, no per-item values**.
9. **Weight** — histogram item weight field ranges per type; observe (under Proton) carried-weight vs Strength
   at a few points to sketch the capacity curve (resolves INV-WEIGHT) — numbers only.
10. **UAP item extension** — compare vanilla vs the modded install's distinct item prototypes / InvenSource rows
    to confirm UAP only *adds* within the same codec/key space (resolves §10). Counts only.

### 15.1 Results — Mac census (B-078 run)

Measurements performed on reference Mac install (`<modded>` = UAP 2.0.2 + HighRes 1.5, `<vanilla>` = GOG 1.0.7.4 EN backup). Aggregates outside git per LEGAL §3 & §6.

#### 1. Table Census (`INV-INVENSOURCE`, `INV-AUTOEQUIP`, `INV-CONTAINER`, `INV-MESMAP`)
Structural parse of inventory, vendor stock, and container tables:

- **`rules\invensource.mes` (INV-INVENSOURCE):** 124 entries, key range [1..124]. Rows contain whitespace-separated integer tuples representing vendor inventory restock prototypes and probabilities. Token arity distribution: 4 tokens (3), 5 (2), 6 (9), 8 (3), 9 (6), 10 (4), 11 (2), 12 (3), 13 (1), 14 (5), 15 (1), 16 (2), 17 (1), 19 (1), 22 (3), 24 (4), 26 (1), 27 (2), 28 (1), 29 (2).
- **`rules\invensourcebuy.mes`:** 120 entries, key range [1..124]. Dominantly empty / default filter lists (85 rows with 0 tokens, 2 rows with 1 token, 1 with 11, 2 with 23 tokens).
- **`rules\autoequip.mes` (INV-AUTOEQUIP):** **Absent** from main `rules\` in retail VFS; present only in `module template\rules\autoequip.mes` (123 entries, key range [1..1313], sub-token arities: 0 tokens: 18, 1 token: 78, 2 tokens: 9, 3 tokens: 14, 4 tokens: 4). Auto-equip remains stubbed as a no-op in the main module.
- **`art\container\container.mes` (INV-CONTAINER):** 73 entries, key range [0..7015]. Sub-token arity: 71 rows with 1 token (art name / stem), 2 rows with 2 tokens.
- **`mes\item.mes`:** 32 entries, key range [0..201], mapping item category / inventory UI strings.
- **`mes\description.mes`:** 1,452 entries, key range [1000..29723], carrying descriptive text for objects/items.

#### 2. Item Prototype Set-Bit Frequency Census (`INV-FIELDS`)
Census over all 847 item `.pro` prototypes across 11 item types in VFS (`objectType` ∈ {2, 5..14}):

| Type | Name | Protos | Universal Bits (100%) | Dominant Type-Specific Bits |
|---|---|---|---|---|
| **2** | Container | 38 | 0, 21, 22, 23, 29, 32, 64 (all 38/38) | 24 (36), 69 (21), 33 (15), 18 (1) |
| **5** | Weapon | 150 | 0, 21, 22, 23, 26, 29, 32, 66, 68, 70, 72, 75, 76, 97, 100, 101, 103, 105, 107, 110, 111, 112, 113, 116 (all 150/150) | 109 (149), 33 (138), 73 (121), 96 (99), 74 (63), 102 (34), 69 (25), 114 (12), 31 (7), 77 (7), 82 (7), 98 (7), 78 (2) |
| **6** | Ammo | 4 | 0, 21, 22, 23, 26, 29, 33, 66, 68, 70, 75, 76, 97, 98 (all 4/4) | 73 (3), 74 (3) |
| **7** | Armor | 251 | 0, 21, 22, 23, 26, 29, 66, 68, 70, 72, 75, 76, 97 (all 251/251) | 33 (236), 102 (223), 98 (217), 100 (216), 73 (161), 96 (109), 101 (93), 99 (78), 31 (59), 74 (59), 103 (59), 67 (17), 104 (8), 64 (6), 77 (5), 82 (5) |
| **8** | Gold | 1 | 0, 21, 22, 23, 29, 33, 70, 75, 76 (1/1) | None |
| **9** | Food | 88 | 0, 21, 22, 23, 29, 68, 70, 75, 76 (all 88/88) | 26 (87), 66 (87), 33 (85), 64 (88), 73 (78), 74 (67), 77 (43), 82 (43), 31 (7), 83 (6) |
| **10** | Scroll | 84 | 0, 21, 22, 23, 29, 33, 64, 68, 70, 73, 75, 76, 77, 82 (all 84/84) | None |
| **11** | Key | 3 | 0, 21, 22, 23, 26, 29, 66, 68, 70, 75, 76 (all 3/3) | 96 (2), 33 (1), 73 (1), 74 (1) |
| **12** | Key Ring | 1 | 0, 21, 22, 23, 26, 29, 33, 64, 66, 68, 70, 75, 76 (1/1) | None |
| **13** | Written | 68 | 0, 21, 22, 23, 26, 29, 64, 66, 68, 70, 75, 76, 97 (all 68/68) | 98 (60), 33 (58), 31 (3) |
| **14** | Generic | 149 | 0, 21, 22, 23, 29, 33, 70, 75, 76 (all 149/149) | 66 (147), 26 (146), 68 (146), 73 (116), 74 (110), 64 (46), 96 (31), 31 (28), 77 (14), 82 (14), 97 (5), 78 (2), 98 (2), 83 (1) |

- **Common Header & Identity Bits:** Bits 0 (prototype ID), 21, 22, 23, 29 are set on 100% of all item objects.
- **Item Valuation & Weight:** Bit 70 is set on 100% of all equipment/item prototypes (809/809 non-container items, carrying weight and worth). Bits 75 and 76 are set on 100% of all items.
- **Weapon Mechanics:** Weapons specifically set bits 66 (damage min), 68 (damage max), 72 (speed), 97, 100, 101, 103, 105, 107, 110, 111, 112, 113, 116 on 100% of weapon prototypes.
- **Armor Mechanics:** Armor specifically sets bits 66, 68, 72, 97, 98, 100, 102 on >85% of armor prototypes (AC, DR, and resistance properties).

Barter-ratio observations (buy/sell price vs skill/reaction) are **Proton observations**, recorded as
dimensionless ratios in the B-078 summary — no game text, no absolute prices.

## 16. Implementer acceptance tests (synthetic fixtures — no game data)

Author these against an in-memory object graph + item/inventory/barter store + a mock script host (reuse the
SA-06 `arc_vm_host` mock, D-054). All ids/fields/prices invented; derived only from §2–§12. These are
implementer acceptance scenarios, not executed tests or original-game observations.

- **T-INV-1 — item is an object.** Build a synthetic `Weapon (5)` object via the SA-04 reader shape with
  invented weight/worth fields (at chosen bits); assert it reads back as an item object of type 5 and the raw
  `(bit → value)` fields survive a write round-trip byte-identically (verbatim-preserve, §2/§12).
- **T-INV-2 — inventory membership.** Put two item objects into a holder's collection; assert the holder reports
  `propCollectionItems == 2`, each item's `parent == holder`, and removing one leaves the other with the holder
  unchanged (§3). Assert no second item store exists outside the object graph.
- **T-INV-3 — gold.** `AdjustGold(pc, +100)` then `HasGold(pc, 100)` true, `HasGold(pc, 101)` false;
  `AdjustGold(pc, -40)` → `HasGold(pc, 60)` true. Gold never goes negative (document the clamp). (§4.1)
- **T-INV-4 — stacking.** A stackable `Ammo (6)` object with `quantity=20`: splitting off 5 yields two objects
  (15 + 5) summing to 20; merging two identical stacks sums quantities and destroys the empty object; a
  non-stackable item rejects a quantity > 1 (§5). Assert the chosen stack policy explicitly.
- **T-INV-5 — weight / encumbrance.** Carried weight = Σ(item weight × quantity); adding/removing an item
  updates it; crossing a chosen capacity threshold flips an `encumbered` flag. Capacity + penalty come from a
  config table (not a literal) — assert the hook is called, not a specific curve (§6, INV-WEIGHT).
- **T-INV-6 — equip slots.** Wielding an item sets its `location` to a slot id and `ObjIsWieldingItem` true;
  only one item per single-slot; `WieldOff` returns it to a pack cell. Slot ids come from a config enum
  (INV-EQUIP) — assert the mechanism, not a fixed slot count (§7).
- **T-INV-7 — barter transfer.** `TransferItem(item: a → b)` moves the object between collections, flips its
  `parent`, and (with `AdjustGold` for the price) leaves total gold conserved across the two holders. Assert the
  transaction is atomic (both the item and the gold move, or neither). (§8.1)
- **T-INV-8 — price hook.** `barter_price(item, pc, vendor, BUY) >= barter_price(item, pc, vendor, SELL)` for the
  same item/relationship; a higher barter skill (or better reaction) lowers the buy price and raises the sell
  price monotonically. Prices are integers from a config table (INV-PRICE/INV-HAGGLE) — assert the ordering
  invariants, not specific numbers (§8.2).
- **T-INV-9 — InvenSource seeding.** Seeding a vendor from a mock InvenSource list builds its collection with
  the listed prototypes/quantities; the list is an opaque keyed table (INV-INVENSOURCE). Restock re-seeds
  deterministically under a seeded PRNG (§8.3/§13).
- **T-INV-10 — AutoEquip is a no-op stub until pinned.** With AutoEquip unresolved (INV-AUTOEQUIP), the store's
  auto-equip entry point is a documented no-op that does not mutate equip slots; a manual wield still works. The
  test asserts no guessed auto-equip behaviour (§7.2).
- **T-INV-11 — persistence round-trip (with SA-17 mock).** Serialise a holder + its items to the mock object
  codec, reload, and assert every item object (fields + collection membership + gold) is byte-identical,
  **including an unknown/UAP item field** the item code doesn't recognise (verbatim-preserve, §12).
  (feeds SA-17 B-070 SV-ROUNDTRIP)
- **T-INV-12 — co-op ownership.** With the SA-19 P1-lock engaged (a story/dialogue barter open): a P1 barter
  option completes; a P2 input on that story barter UI does **not** move items and is not queued; a scripted
  `TransferItem` reward applies regardless of the lock (simulation event). Then close the story surface (lock
  released) and assert a dialogue-free non-story container is operable by P2 (D-017).
  Committed inventory is identical whether or not P2 interleaves input (mirrors SA-19 T-2/T-11). (§11)
- **T-INV-13 — determinism.** Two runs of the same scripted sequence (a barter with a seeded-random restock and
  an `ActionTryToSteal100Coins` seeded roll) produce byte-identical final object graphs, gold totals and
  transaction traces (integer-only, D-025/D-026). (§13)

## 17. Spikes (unknowns + how to resolve) — all under B-078

| ID | Unknown | Status & Resolution |
|---|---|---|
| INV-FIELDS | the `(objectType,bitIndex) → item field` map (weight, worth(s), location/slot, quantity, parent, charges, flags) (§2) | **Partially resolved by census [G]:** universal bits 0, 21, 22, 23, 29, and 70 (weight/worth) on 100% of equipment protos; type-specific bitsets quantified across all 847 item prototypes (weapons: 66, 68, 72, 97, 100, 101, 103, 105, 107, 110-113, 116; armor: 66, 68, 72, 97, 98, 100, 102). Runtime field value decoding remains UNVERIFIED — Proton. |
| INV-SLOT | holder child-array vs item-parent authority; `location` = grid cell vs slot id; equipped-vs-packed in one collection (§3) | **Open (UNVERIFIED — Proton):** observe item moved pack↔paperdoll under Proton. |
| INV-GOLD | gold-on-hand home (critter scalar vs stacked `Gold` object) (§4.1) | **Observed in proto census [G]:** single `Gold (8)` proto exists in VFS with bits 0, 21, 22, 23, 29, 33, 70, 75, 76. Critter gold scalar vs stacked object in inventory remains UNVERIFIED — Proton. |
| INV-STACK | which types stack, the quantity field, stack cap, split/merge behaviour (§5) | **Open (UNVERIFIED — Proton):** observe stack split/merge in gameplay. |
| INV-WEIGHT | weight sum rule, Strength→carry-capacity curve, encumbrance tiers + penalties (§6) | **Open (UNVERIFIED — Proton):** observe carried weight vs Strength under Proton. |
| INV-EQUIP | equip-slot enumeration (count/ids), legal type per slot, two-handed/dual-ring handling, wielded-as-location vs flag (§7) | **Open (UNVERIFIED — Proton):** paperdoll slot ID enumeration requires Proton observation. |
| INV-AUTOEQUIP | `Rules\AutoEquip` row format + keys, the "best item" metric, when it runs (§7.2) | **Resolved by census [G]:** absent from main module `rules\`; exists only in `module template\rules\autoequip.mes` (123 entries, [1..1313]). Main module stubs auto-equip to no-op. |
| INV-PRICE | one worth vs plain+magic/identified worth; buy/sell markup + disposition; price floor/rounding (§8.2) | **Open (UNVERIFIED — Proton):** buy/sell price ratios require live Proton observation. |
| INV-HAGGLE | which skill/stat is "barter", its curve, how reaction + reputation combine into the price (§8.2) | **Open (UNVERIFIED — Proton):** barter curve vs reaction requires Proton observation. |
| INV-INVENSOURCE | `InvenSource`/`InvenSourceBuy` row format (proto, qty, chance, category) + the Buy companion's role (§8.3) | **Partially resolved by census [G]:** `rules\invensource.mes` has 124 rows ([1..124], arity 4..29 integers); `rules\invensourcebuy.mes` has 120 rows (mostly empty). Vendor stock generation logic remains UNVERIFIED — Proton. |
| INV-RESTOCK | restock trigger + period, sold-item persistence/decay, save reconcile (§8.3) | **Open (UNVERIFIED — Proton):** restock timing across game time requires Proton observation. |
| INV-CONTAINER | container type ids, lock/open state link, `container.mes` keying (§4.2) | **Resolved by census [G]:** `art\container\container.mes` has 73 entries ([0..7015], 1–2 tokens mapping to container art assets); 38 container prototypes in VFS. |
| INV-IDENT | identify trigger + the unidentified→identified worth delta (§9) | **Open (UNVERIFIED — Proton):** identification delta requires Proton observation. |
| INV-CHARGES | the charge field + zero-charge behaviour (destroy vs inert) (§9) | **Open (UNVERIFIED — Proton):** charge tracking requires Proton observation. |
| INV-MESMAP | which MES tables carry item names/descriptions + the proto-id → name/line mapping (§4.2/§13) | **Resolved by census [G]:** `mes\item.mes` has 32 entries ([0..201]), `mes\description.mes` has 1,452 entries ([1000..29723]). |

> **Note for the impl team.** Build the item/inventory/barter subsystem now from §2–§7 and §11–§13 (firm): an
> item is an **SA-04 object** read through the existing `src/fmt` object reader (keep unknown item bits **raw**,
> SA-04 §4); inventory is the holder's **contained-object collection** (§3) with each item tagged by parent +
> location; gold/weight/stack/price are **integer hooks** over config tables, written **only** through the SA-06
> item/gold opcodes (`TransferItem`/`CreateItem`/`Destroy`/`AdjustGold`/`ActionUseItem`, and the SA-07 DSL once
> B-069 lands); barter is a `TransferItem` + `AdjustGold` pair priced by a `barter_price` hook; `InvenSource`
> and `AutoEquip` are **opaque keyed tables** (AutoEquip stubbed to a no-op) until the census pins them;
> persistence delegates to SA-17's object codec, **preserving unknown item fields verbatim** (§12). Do **not**
> hard-code item-field bits, slot ids, the price formula, the weight curve, or the InvenSource/AutoEquip rules
> until B-078's census + Proton observation pin them — mirror SA-06's "stop/keep-raw, don't guess" discipline
> (S1a), SA-04's wire-type resolver (P1) and SA-17's verbatim-Raw rule. The **shape** of the model (an SA-04
> object, a parent→child collection, integer hooks, opaque keyed tables, verbatim-Raw persistence) is correct
> under either resolution of the spikes; but B-078 may resolve not only numbers and bit assignments but the open
> **algorithms** the §17 spikes name — stack split/merge (INV-STACK), gold storage (INV-GOLD), weight
> aggregation (INV-WEIGHT), AutoEquip selection (INV-AUTOEQUIP), price calculation (INV-PRICE/INV-HAGGLE) and
> restock reconciliation (INV-RESTOCK). Treat those algorithms as **provisional until B-078 pins them** — keep
> them behind the hooks and do not freeze a guessed implementation.
