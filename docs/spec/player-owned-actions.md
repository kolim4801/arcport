# SA-19 — Player-owned actions

Role: spec. B-037. Ownership decision: D-058.

## Sources and limits

This document uses [FINDINGS §7](../re/FINDINGS.md#7-networking),
[the engine co-op plan](../plan/coop.md), [co-op rule 3](../COUCH-COOP-PLAN.md#rules-ziji-d-012),
and [the SA-19 scope](../plan/spec-areas.md). Method: read the recorded
networking facts and apply the approved local co-op rules in plain words.
No game data, decompiler output, or arcanum-ce source was opened.

FINDINGS records 14 packet types, naming skill training, tech, spell buy,
curse state, quest unbotch, lagging and recovered. It also records multiplayer
module/map loading paths. It does not provide the complete packet list,
recipients, effects, or the original ownership checks. Those details are
**UNVERIFIED** (spikes SA19-S1–SA19-S3 below). Packet labels establish categories to
investigate; they do not establish that a companion may buy training or spells.
The ownership rules below are local co-op requirements, not claims about
original network behaviour. Original TCP multiplayer remains out of scope.

## Ownership and UI rules

P1 controls the main character and all story choices. P2 controls only the
companion assigned by P1; without an assigned companion P2 spectates.
Movement, attacks, skills and items follow the controlled character, subject
to the visibility leash and turn ownership. Companion XP and level-up retain
NPC rules; co-op does not grant PC progression privileges.

A story UI is shared and visible to both players, but only P1 may open,
navigate, confirm, cancel or close it. P2 input is ignored there, including
shortcuts and attempts to act through the covered world. Ignored actions
must not be queued for execution after the UI closes. This is an input
lockout; it does not introduce a new simulation pause rule. The global
break remains available to either player, with the existing real-time and
turn-based semantics.

Inventory and character overlays open for the requesting player's character,
one at a time, with P1 priority. The other player sees the same overlay but
cannot operate it. A P1 story UI takes priority over a P2 personal overlay;
P2 cannot use that overlay to bypass the story lockout. Closing a story UI
restores normal routing without replaying blocked input.

| Category | Who decides or owns the result | What the other player sees | Story/UI lockout |
|---|---|---|---|
| Skill training | P1 decides any trainer dialogue or story purchase. P2 may use existing companion skills; training eligibility and any dialogue-free training purchase for a companion are **UNVERIFIED**, SA19-S2. | Both see the shared trainer UI and any visible result for the affected character. | Any dialogue is P1-only. An unverified purchase route must not grant P2 a new progression privilege. |
| Tech | The meaning of the recorded tech category is **UNVERIFIED**, SA19-S2. Existing companion skills/items remain P2 actions; any story choice is P1's. | Both see the shared world or active character overlay; the exact tech result is **UNVERIFIED**. | Dialogue/story route locks out P2. Personal inspection uses the one-overlay rule; the label alone authorizes no purchase or development change. |
| Spell buy | P1 decides any dialogue or story purchase. Companion buying eligibility and a dialogue-free route are **UNVERIFIED**, SA19-S2. Using an already available companion ability follows character ownership. | Both see the shared purchase UI and visible result on the affected character. | Dialogue is P1-only; no new P2 buying permission is inferred from the packet label. |
| Curse state | A state change belongs to the affected character; neither player gains a manual state-edit choice. Any dialogue choice that causes or removes it belongs to P1. Exact effects and scope are **UNVERIFIED**, SA19-S2. | Both see any visible effect or the affected character's displayed state; original feedback is **UNVERIFIED**. | Automatic state changes are not player input and are not suppressed by the P2 input lock. Any associated story UI is P1-only. |
| Quest unbotch | P1 owns any player choice that restores a failed quest. Automatic quest changes remain simulation events. Exact scope is **UNVERIFIED**, SA19-S2. | Both see the shared quest UI and any visible quest update. | P2 cannot choose, confirm or cancel the quest change, including through a shortcut. |
| Lagging | This is a recorded network-status category, not an established character action. Neither local player receives a gameplay choice from it. | No original network status UI is required for local co-op; original feedback is **UNVERIFIED**, SA19-S3. | No story choice or new lockout is inferred. Local break and device removal keep their existing rules. |
| Recovered | As for lagging: no local gameplay choice is established by the recorded network label. | Same shared local session; original feedback is **UNVERIFIED**, SA19-S3. | No implied resume, story confirmation or transfer of ownership. |
| Multiplayer module/map loading paths | The relationship of these network loading paths to local player choices is **UNVERIFIED**, SA19-S3. They are recorded separately from packet types. | Original network-loading feedback is **UNVERIFIED**, SA19-S3; local co-op uses its shared session UI. | No local UI behaviour is inferred from these paths. Independently, the co-op plan assigns travel and save/load to P1 and transitions the party together. |
| Remaining unnamed packet types | **UNVERIFIED**, SA19-S1: the source does not enumerate all 14. No additional P2 permission is established. | Feedback is **UNVERIFIED** until the categories are documented. | Apply the established story boundary; do not implement an unknown operation by guessing. |

The following categories come directly from the co-op plans rather than an
inferred packet list:

| Category | Who decides | What the other player sees | Story/UI lockout |
|---|---|---|---|
| Dialogue and quest choices | P1, including dialogue initiated by interaction with P2's companion. | The shared dialogue/quest screen and P1's selection. | All P2 navigation, selection, confirm, cancel and close inputs are ignored. |
| Story NPC barter | P1. | The shared barter screen and resulting transaction. | P2 cannot move goods, change quantities, accept or cancel. |
| Non-story merchant barter without dialogue | The requesting character's player, only for a transaction the character is otherwise permitted to make. | The same shared barter screen and visible transaction result. | Any dialogue transfers the decision to P1 before a story choice can commit. Simultaneous barter-modal arbitration is **UNVERIFIED**, SA19-S4; retain P1 authority at the story boundary. |
| World map travel | P1. | The shared map, selected destination and transition. | P2 cannot open, navigate, confirm, cancel or close travel UI. |
| Save/load | P1. | The shared save/load screen and resulting session. | P2 cannot open it, change slots, overwrite, load, cancel or close it. |
| Inventory and character inspection | Requesting player for their controlled character; one overlay, P1 priority. | The same overlay for that character. | The other player cannot operate it; story UI takes priority. Progression still follows NPC rules. |
| Companion assignment and wait here | P1 assigns out of combat; wait here releases the slot from P2. | Shared party UI or visible party result; P2 spectates when unassigned. | P2 cannot reassign a slot or retain control after release. |
| Movement, attack, skills, items and end turn | The controlled character's player, within visibility and turn rules. | The shared world and character action. | P2 cannot use these inputs to act through a story UI; end turn belongs to the character's owner. |
| Global break | Either player, with the existing break/resume rules. | Shared pause/break state. | Remains available during the input lockout; never counts as a story confirm/cancel. |

## Follow-up spikes

- **SA19-S1 — UNVERIFIED: complete category inventory.** A future spec-role spike
  must expand FINDINGS §7 with the complete 14-type inventory and plain-word
  meanings, using allowed facts or observation. Reconcile the named categories
  with the total rather than assuming one label per type. Do not fill gaps
  from decompiler output in this task.
- **SA19-S2 — UNVERIFIED: progression and state scope.** Observe the original on
  a disposable copy/save, leaving the handheld original untouched. Establish
  who can receive training and spell purchases, what tech means, whether
  companion NPC progression allows each operation, and whether curse/quest
  changes affect one character or shared story state. Record facts and visible
  outcomes only, including how dialogue gates each route. Feed SA-09, SA-14,
  SA-15 and SA-16 as appropriate; no new P2 privilege until verified.
- **SA19-S3 — UNVERIFIED: network status and loading semantics.** Determine whether
  lagging/recovered are purely transport notifications and which loading paths
  correspond to story operations. Document any gameplay effect separately
  from network behaviour; do not add TCP support to local co-op.
- **SA19-S4 — UNVERIFIED: competing merchant modals.** Resolve simultaneous
  dialogue-free barter requests and competition with personal overlays in
  SA-15/co-op planning. Verify that entering any dialogue always gives P1
  authority, without committing a transaction from P2's pending input.

These spikes remain open under B-037's review follow-ups; this document does
not report them as completed observations.

## Synthetic acceptance tests — T-list

These are implementer acceptance scenarios, not executed tests or original-game
observations. Use invented characters, a dummy quest, two fake input devices,
a fake merchant and synthetic state; no game assets or saves. Record UI owner,
selected option, transaction counts, quest state, travel target and save/load
requests before/after each action. For every story surface, compare a run with
P1 input alone against the same run with interleaved P2 input: committed story
results must match. Run relevant routing cases in real-time and turn-based.

- **T-1 — Dialogue.** P1 opens a dummy two-choice dialogue. P2 tries navigation,
  confirm, cancel, close and a world interaction. Both players see the same UI;
  focus, choice and world state remain unchanged. P1 can select and close it.
- **T-2 — Quest and unbotch.** A dummy failed quest offers restoration and a
  separate quest choice. P2's UI inputs and direct quest shortcuts change
  neither state. P1's confirmation changes the chosen quest exactly once.
- **T-3 — Story barter.** With a dummy story NPC, P2 attempts item transfer,
  quantity change, purchase, accept and cancel. Goods and funds are unchanged;
  P1 completes exactly one permitted transaction on the shared screen.
- **T-4 — Travel.** P2 attempts to open the world map from the world, then
  navigate/confirm/cancel/close P1's open map. No destination or transition
  changes. P1 selects a destination; the whole party transitions once.
- **T-5 — Save/load.** P2 tries open, slot navigation, overwrite, load and
  cancel, both through menus and shortcuts. No save/load request occurs and
  P1's screen stays open. P1 can issue one synthetic save or load request.
- **T-6 — Personal overlay priority.** P2 opens the assigned companion's
  inventory/character overlay. P1 cannot accidentally edit it as their own.
  P1's own overlay request wins, leaving only one active overlay; P2 cannot
  edit P1's character. P1 opening dialogue takes priority, and P2 cannot
  reopen a personal overlay or commit an item action through it.
- **T-7 — Merchant-to-dialogue boundary.** P2 may complete an otherwise valid
  dialogue-free dummy merchant transaction. When the next interaction opens
  dialogue, only P1 selects it; P2's pending confirm cannot buy goods or select
  a dialogue answer. Repeat with training and spell-buy story surfaces.
- **T-8 — No delayed actions.** Repeat T-1–T-5 with P2 holding confirm,
  movement or cancel across closure. Blocked presses and repeats are not
  replayed in the world or next UI. A fresh P2 action after release follows
  ordinary character ownership and turn rules.
- **T-9 — Break exception.** During each story surface, either player triggers
  the existing global break and resumes. No dialogue selection, quest change,
  transaction, travel or save/load occurs as a side effect of the break key.
- **T-10 — Slot loss and reconnect.** Remove P2's slot or device during a
  story UI, then reconnect. P2 retains no story authority, stale confirmation
  is discarded, and an unassigned P2 spectates. Only P1 can assign a companion
  out of combat before fresh P2 character actions resume.
- **T-11 — State events and unknown categories.** A synthetic automatic curse
  or quest update still applies to its designated target while story input
  is locked. P2 cannot manually edit those states. An unclassified purchase
  request grants no new companion ability; it stays unresolved for the spike.
- **T-12 — Routing coverage.** Repeat T-1–T-5 for each supported P2 input
  route, including cursor, menu actions and shortcuts, and simultaneous P1/P2
  confirms. P1 commits once; P2 never commits or closes a story operation.
  Outside story UI, P2 can again perform permitted companion actions on
  their turn; single-player routing is unchanged when co-op is disabled.
