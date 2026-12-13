# Authoring JSON Raid Strategies

How to write boss tactics as **JSON** that the `json-raid` strategy loads and
**live-reloads** with no rebuild/restart. This is the experimental, opt-in layer
described in `RAID_AI_JSON_PLAN.md`. The hand-tuned C++ strategies are untouched;
JSON runs *instead of* them only while you toggle it on for a test.

**Goal:** express as much raid AI as possible in JSON, so future boss strategies
are authored as data, not C++. Reach for a generic shape first; drop to C++ only
for genuinely irreducible mechanics (phase clocks, multi-actor relays — see
"Hard limits").

See also: `RAID_AI_PATTERNS.md` (shape vocabulary) and `RAID_AI_INVENTORY.md`
(per-raid class→shape lookup).

> **Mental model:** a rule is `trigger → [actions]`. The **trigger** decides
> *who* (role) and *when* (boss engaged + optional phase). The **actions** decide
> *what* (move/attack), in priority order. Both trigger and actions are generic,
> parameterized shapes — or a by-name reference to existing C++.

---

## Where files live

- Drop `*.json` in the directory the worldserver reads at runtime. Default:
  **`<worldserver-cwd>/raid_strategies/`** (i.e. `server/raid_strategies/`).
- Override with `RaidJson.Dir = some/path/` in any loaded `.conf`.
- The loader merges **all** `*.json` in the directory into one rule set. Every
  rule is **auto-scoped to its file's `boss`** (see "Boss scoping" below), so
  loading every boss at once is fine — one boss's rules never fire in another's
  room.
- Standard JSON (no `//` comments). You can stash notes in an unused key like
  `"_comment"` — the loader ignores keys it doesn't use.

### Boss scoping (automatic — you don't author it)

The whole catalog is loaded at once, so without scoping a boss-agnostic trigger
fires in the wrong room. Two were doing exactly that: `manual_engage` (keyed only
on the global `.rjson pull` flag + role) and Level-1 named gates like
`"has attackers"` (attacker-count ≥ 1, no boss notion). At Gluth they fired
Thaddius's `move_to_target → feugen` and Noth's `tank_adds → plagued *` for every
off-tank — all failing every tick and crowding out the bot's real Gluth job.

The loader wraps **every** resolved trigger (shapes *and* Level-1 names, rules
*and* `suppress`) in an internal `json scoped` trigger keyed on the file's `boss`.
A rule only fires while that boss is the **active boss** for the bot, which you set
**explicitly** with `.rjson pull <boss>` (see below). `encounter_active` still does
its own internal boss detection on top; scoping extends the *selection* guarantee
to the triggers that had none (`manual_engage`, Level-1 names like
`"has attackers"`). **You author nothing for this** — just give every file a
top-level `boss` (a file with none stays unscoped/global).

Why explicit selection and not proximity/threat inference (the first attempt):
an idle swap tank standing off the boss, and a non-targetable boss (Thaddius during
his adds phase — `UNIT_FLAG_NON_ATTACKABLE`, so no threat and easily out of a
proximity scan), both made presence-inference silently gate the rules **off** and
the bots went inert. Naming the fight is unambiguous. The single swap point if you
ever want a different resolver is `JsonBossActive()` in `JsonStrategyTriggers.cpp`.

**The pull selects the active boss.** `.rjson pull <boss>` (e.g.
`.rjson pull thaddius`) — or `.rjson pull` with a **selectable** boss targeted —
records that boss as active for all your bots; **only that boss's rules run**, and
it satisfies `manual_engage`'s engage check so tanks run in. A non-targetable boss
must be named. Unknown/unloaded boss → an error listing the known bosses (no silent
no-op). `.rjson stop`/`off` clears the selection. So the flow is `.rjson on` (attach
json mode, bots idle) → `.rjson pull <boss>` (that fight goes live).

---

## Commands (GM / console)

| Command          | What it does                                                                 |
|------------------|------------------------------------------------------------------------------|
| `.rjson status`  | Source dir, file/rule/error counts, how many of your bots run it.            |
| `.rjson reload`  | Re-read every JSON file, rebuild the rule set, re-init your json-raid bots.   |
| `.rjson on`      | For your bots: strip their C++ instance strategy, add `json-raid` (A/B swap). Announces "type `.rjson pull` …" in party/raid. |
| `.rjson off`     | For your bots: remove `json-raid`, restore the proper C++ instance strategy. Also clears the active boss / engage flag.  |
| `.rjson pull <boss>` | **"Call the pull" AND select the active boss.** `.rjson pull thaddius` (by name) or `.rjson pull` with a selectable boss targeted. ONLY that boss's rules activate (every other boss's stay inert); also flags your bots engaged so `manual_engage` rules fire. Errors (lists known bosses) if the boss has no loaded strategy. Announces in party/raid. |
| `.rjson stop`    | Clear the active boss / engage flag — re-arm before the next pull, or abort one. |

Tuning loop: `.rjson on` → `.rjson pull <boss>` → edit JSON → `.rjson reload` → re-pull. No build.

---

## Schema

```jsonc
{
  "name": "anubrekhan",          // label (diagnostics only)
  "boss": "anub'rekhan",         // default boss NAME for triggers/targets below
  "rules": [
    {
      "trigger": <TRIGGER>,         // exactly one
      "actions": [ <ACTION>, ... ]  // one or more, each with its own priority
    }
  ],
  "suppress": [ ... ]              // optional: data-driven multipliers (see "Suppress")
}
```

`priority` is the offset added to `ACTION_RAID`; **higher wins the tick**, defaults
to `1`. A rule may list several actions at different priorities — they fall through
in order (an action that returns "nothing to do" yields to the next-lower one the
same tick). Mirror the C++ convention: survival/phase movement high (`+3`), add
pickup / spread mid (`+2`), plain attack low (`+1`).

---

## Level 3 — reusable tactics

In a `rules` array, use a tactic **in place of** a trigger/actions pair. Mix the two
forms in the same file. The loader expands each tactic at load time, before boss
scoping and action resolution. The generated rules occupy its position and any
generated suppressions follow the explicit suppressions. Unknown tactic fields
or invalid geometry reject the file. Never leave the equivalent legacy rules
in place. Older binaries cannot load these entries.

```json
{
  "boss": "example",
  "rules": [
    {"tactic": "synchronize", "targets": ["left", "right"], "range": 35, "below": 30, "margin": 4},
    {"tactic": "isolate", "aura": "mark", "priority": 8,
     "groups": [{"role": "melee,!tank", "distance": 20, "angle": 0.3, "guard_melee": true}]}
  ]
}
```

Supply local observations, geometry and thresholds. Times are milliseconds,
points are `[x, y]`, names are strings, target lists are arrays of unique names,
and group filters follow the usual roles and classes. All tactics except
`synchronize` and `kite_pack` accept a required `priority` on the tactic or, for
`hazard_route`, on each phase.

| Tactic | Inputs and behavior |
|---|---|
| `synchronize` | Give at least two `targets`, `range`, `below` and `margin` in health percentage points. Non-healers pick the nearest linked target without boss fallback. Suppresses assists and throttles damage casts on a lower-health **member of this set** while another is ahead. Existing damage, auto-attacks and pets can continue. Optional `pull_range` adds tank pickup on fresh targets. `separate: true` also suppresses cross-group healing and resurrection approaches. |
| `kite_pack` | Give `add`, `center`, `radius`, `clearance`, `max_deviation` smaller than the radius, activation `range`, rescue `min_hp_pct` and `posts` with `class` and `at`. Paladin and druid off-tanks use class-specific rescue, pickup and parking actions with a shared moving orbit. One post per class. Optional `clockwise` defaults to true. |
| `intercept` | Give `add`, `min_hp_pct`, `radius`, `post_priority` and DPS `posts` with `class`, `at` and optional `split`. Each post attempts an incoming tag, then returns to station. Hunters and mages have default `spells` and `range`. Supply both for other classes. |
| `isolate` | Give `aura` and `groups` with `role` and optional `class`. Use `at` and `radius` for a held drop point, or `distance` and `angle` in radians behind the boss. `guard_melee: true` suppresses pursuit and assists while marked. The leader supplies the safe region. The action does not test surrounding hazards. |
| `rotate` | Give `stations`, `z`, `tolerance`, `first_at`, `interval` and `groups`. Each group has `role`, optional `delay` added to the first transition, optional one-time `intro` indices and either repeated `loop` indices or a zero-based `start` in the station cycle. Manual engagement supports `split`. Optional `after` changes the gate to the absence of named targets and supports `class` instead of split. Optional `targets` with `range` enables nearest-target attack between moves. These are fixed duties without automatic relief. |
| `hazard_route` | Give ordered `stations`, `z`, `tolerance`, `signal` and `phases`. Each phase specifies `present`, `role`, `first_at`, `interval`, `hold` and `priority`. Walk the lane back and forth without repeating endpoints. Set `reverse: true` to start at the far end. Detect the aura or cast. Generate movement conflict suppressions from the hold policy, including generic AoE avoidance, only for that phase. |
| `take_cover` | Automatic form uses cast `signal`, `window_ms`, `cover_aura`, `offset`, `spread`, `count` and `priority`. The alternative explicit form takes `signal`, `window_ms`, `move_at`, `fallback`, `z`, `tolerance`, `priority` and `groups` with `role`, optional `class`, `stage` and optional `allow_casts`. Add `cover_aura` and `offset` together to seek summoned cover after staging. |
| `focus_adds` | Give `after_aura`, `role`, `targets` and `range`. Prefer the closest eligible attacker while the named boss aura and cast are absent, including before the first application. Existing attack fallback applies. Optional `replace` names the selectors to suppress instead of standard assists. `single_target: true` additionally blocks six common area casts. It is a soft restriction. |
| `raid_triage` | Give `hp_pct` and `count`. Healers use a shared fast group-heal spell list on the lowest raid member with a 1.2s claim. |

### Temporary cover

Use the automatic form for a volley that creates visible, solid objects owned by the caster.
One entry expands to one cast trigger and one action for the whole raid. Set `spread` to
1–20 yards between slots and `count` to the number of simultaneous blockers expected (1–40).
The first execution snapshots the local raid formation. Each eligible member gets its own slot.
Each observed cast refreshes the trigger window. Allow time through the impact. A short
window or overestimated count can leave the raid exposed.

Once enough blockers appear, the bot tests ground height and line of sight along the ray
from a point `offset` yards beyond each blocker (0.5–15 yards) to the caster. This assumes
the effect originates at the observed caster. The bot picks the nearest verified point,
pauses melee and defends the route. A player with `cover_aura` yields while immobilized.
Healers can cast from the protected position. After seeing cover, loss of viable blockers
releases the assignment. A verified endpoint cannot guarantee an unobstructed route.
Use only one simultaneous automatic formation per raid. It assumes roughly level ground.

The explicit form moves to its authored fallback when cover has yet to appear.
It retains its per-group timing and casting semantics. Fixed routes without a marker use
their authored points throughout.

The underlying `timed_safe_zone` supports a zero-based `repeat_from` pattern
index. Earlier elements execute once. Its clock starts at first execution per
bot, resets on a new pull epoch or a 30s idle gap and is not a shared phase
clock. The optional `members_only` gate on `target_hp_ahead` requires the
current target to match a token in `others`. Omit both for legacy behavior.

## Level 2 — generic shapes (the callable surface)

### Trigger shape `encounter_active` (→ `JsonEncounterActiveTrigger`)
The universal condition. Active while the boss is engaged, optionally narrowed by
role and phase. **Evaluated per bot**, so one rule fans out correctly.

| Field          | Type    | Default     | Meaning                                                        |
|----------------|---------|-------------|----------------------------------------------------------------|
| `boss`         | string  | file `boss` | Creature name to detect (`"find target"`, matched by name).    |
| `role`         | string  | (all)       | Comma-list, OR semantics (see role tokens below).              |
| `class`        | string  | (all)       | Comma-list of class names, AND-ed with `role`: `warrior, paladin, hunter, rogue, priest, deathknight` (or `dk`), `shaman, mage, warlock, druid`. Targets a class-specific job — e.g. `role:ranged, class:"mage,hunter"` for the Gluth chow kiters. |
| `detect`       | string  | `threat`    | How the boss is located. `threat` = the find-target / threat list. `nearest` = a **proximity scan** (`"nearest npcs"`, ~sight range), which is **threat-independent** — it fires for a bot that never threatens the boss (a kiter / off-tank who only ever touches the adds). Everyone who actually fights the boss can stay on the default. |
| `boss_aura`    | string  | (none)      | Phase gate: an aura **on the boss**, by name (e.g. `locust swarm`). |
| `aura_present` | bool    | true        | `true`: only when the aura is up. `false`: only when it's down. |
| `include_cast` | bool    | true        | Also treat the phase as active while the boss is **casting** a spell of the same name — so the raid reacts at cast-start, not after the aura lands. Set `false` to gate strictly on the aura. |
| `self_aura`    | string  | (none)      | Phase gate on an aura **on the bot itself** (e.g. `mutating injection`) — the self-debuff case `boss_aura` can't cover (Mutating Injection runner, Thaddius polarity, Festergut spore). Checked with `HasAura(name, bot)`. |
| `self_aura_present` | bool | true   | `true`: only while the bot carries `self_aura`. `false`: only while it does not (e.g. the "injection cleared, re-stack" default). |

```json
{ "shape": "encounter_active", "role": "maintank", "boss_aura": "locust swarm", "aura_present": true }
{ "shape": "encounter_active", "role": "ranged,healer", "self_aura": "mutating injection", "self_aura_present": true }
```

**Role tokens:** `all`, `maintank`, `offtank`, `offtank1`, `offtank2`, `offtank3`,
`tank`, `notmaintank`, `nontank`, `ranged`, `melee`, `healer`, `dps`. Combine with
commas, e.g. `"ranged,healer"`. `offtank1/2/3` are the 1st/2nd/3rd **assist tanks**
(by index) — use them to give one off-tank a different job than the others (e.g.
`offtank1` does a tank swap on the boss while `offtank2,offtank3` tank adds).

> **The predicates OVERLAP — comma is OR, prefix `!` to EXCLUDE (AND).** `IsMelee`
> is literally `!IsRanged`, so a melee **tank** *and* a melee-spec **healer** both
> read as `melee`; likewise a healer can read as `melee`. A bare `"melee"` rule
> therefore also catches the tanks — on Thaddius this made the **main tank** match
> both `maintank` (→ left add) and `melee` (→ right add) and oscillate through the
> center. Write **"melee DPS only" as `"melee,!tank,!healer"`**. Positive tokens are
> OR-ed (≥1 must match); each `!token` is a hard exclusion AND-ed in. A list of only
> exclusions (`"!tank"`) matches anyone tripping none of them. When you split a raid
> across two targets by role, make the role sets provably disjoint or one bot will be
> pulled two ways.

### Trigger shape `pre_cast_window` (→ `JsonPreCastWindowTrigger`)
Fires in the short window *before* a boss's **periodic** cast, so externals /
defensives can be pre-applied and carry through the hit — the case reactive
healing can't cover because the raid (healers included) is stunned, e.g.
Maexxna's 40s Web Spray. The boss exposes no readable timer, so this **predicts**
from a fixed cadence and **re-anchors** every time the cast is actually observed,
staying locked to the real rhythm instead of drifting. Evaluated per bot, with
its own predicted clock.

| Field          | Type        | Default      | Meaning                                                              |
|----------------|-------------|--------------|----------------------------------------------------------------------|
| `boss`         | string      | file `boss`  | Creature name to detect (engaged gate; resets the clock when gone).  |
| `spell`        | string\|int | (none)       | Anchor cast for re-anchoring — name or spell id. Observed as the boss mid-cast **or** its aura already on the bot (reliable for instant casts). Omit for a pure clock. |
| `interval`     | int (ms)    | **required** | Cadence between casts.                                               |
| `first_at`     | int (ms)    | `interval`   | Offset of the first cast from combat start.                          |
| `lead`         | int (ms)    | `4000`       | Open the window this long *before* the predicted cast.               |
| `tail`         | int (ms)    | `6000`       | Hold the window open this long *after* (covers a delayed cast).      |
| `require_aura` | string      | (none)       | Optional phase gate: only fire while this aura is on the boss (e.g. `frenzy`). |
| `role`         | string      | (all)        | Optional role filter (same comma-list tokens as `encounter_active`). |

```json
{ "shape": "pre_cast_window",
    "boss": "maexxna", "spell": 29484, "interval": 40000, "first_at": 40000,
    "lead": 4000, "tail": 6000, "require_aura": "frenzy", "role": "maintank,healer" }
```

> **Trigger fields go at the trigger top level — NOT in a `"params"` object.**
> Only *action* shapes nest tunables under `params`; trigger shapes
> (`encounter_active`, `pre_cast_window`) read their fields directly off the
> trigger object. Wrapping a trigger in `params` makes the loader miss every
> field — e.g. `interval` reads back as `0` → `pre_cast_window needs a non-zero
> 'interval' (ms)`.

Pair it with class-spell / external actions (by name) that self-gate on
knowability + cooldown, so listing several under one rule fires exactly the ones
the present bots can cast — same idiom as Four Horsemen's "opening defensive".

### Trigger shape `adds_near` (→ `JsonAddsNearTrigger`)
Fires while at least `count` living creatures matching `add` are within `range` of
the bot (`of: self`) or the boss (`of: boss`). Detection is a **proximity scan**
(`"nearest npcs"`), so it is **threat-independent** — it sees adds (and the boss)
a bot has no aggro on, the gate the threat-based `encounter_active` can't give
kiters / off-tanks. Use it to gate add-control actions (snares / AoE-threat) and
count-based switches (e.g. *"start kiting once ≥ 6 chow pile on me"* → a higher-
priority orbit rule whose trigger is `count: 6`, with the hold rule below it).

| Field   | Type        | Default | Meaning                                                            |
|---------|-------------|---------|--------------------------------------------------------------------|
| `add`   | string\|int\|array | **req** | Add name(s)/entry id(s) to count. An **array is a union** — a unit matching ANY token counts (e.g. `["stalagg","feugen"]`). Same encoding as `target_hp_ahead`'s `others`. **Not** a global "is any add alive" gate: this scan is **sight-range (`SightDistance`, 100y) AND LOS-filtered**, so it goes false for a bot that has lost LOS to every match even though one is still alive across the room. A true phase gate that must not flicker for far/LOS-blocked bots needs a **threat-based** Level-1 trigger (e.g. `thaddius phase pet`); see `Naxxramas/BossNotes/Thaddius.md`. |
| `range` | float       | `0`     | Max distance from the reference point (`0` = anywhere in sight).   |
| `count` | int         | `1`     | Minimum number within range for the trigger to fire.               |
| `of`    | string      | `self`  | Reference point for `range`: `self` (the bot) or `boss`.           |
| `role`  | string      | (all)   | Optional role filter (same tokens as `encounter_active`) so only e.g. off-tanks react. |
| `class` | string      | (all)   | Optional class filter (same tokens as `encounter_active`), AND-ed with `role`. |
| `boss`  | string      | file `boss` | Boss name (required when `of: boss`).                          |

```json
{ "shape": "adds_near", "add": "zombie chow", "range": 9.0, "count": 6, "of": "self", "role": "offtank" }
{ "shape": "adds_near", "add": ["stalagg", "feugen"], "count": 1 }
```

### Trigger shape `aggro_by` (→ `JsonAggroByTrigger`)
`adds_near` **plus a victim filter**: fires while at least `count` living creatures
matching `add`, within `range` of the bot, are **currently attacking the bot**
(`GetVictim() == bot`). The precise *"this add has actually turned on ME"* gate
that `adds_near` (a pure proximity scan) can only approximate — a chow merely
**passing by** en route to the boss trips `adds_near` but **not** `aggro_by`. Like
`adds_near` the enumeration is a sight-range proximity scan, so it is
**threat-independent** (it sees adds the bot has no aggro on — e.g. Gluth's chow,
which are never `SetInCombatWithZone`). Measured **from the bot only** (no
`of:boss`). Built for the **Gluth peel-and-drag**: a gate-camping kiter attacks the
fresh Zombie Chow, and the instant the chow's victim flips to the kiter this fires
the drag-to-OT rule (a high-priority `stack_point` at the off-tank anchor). It
**auto-releases** when an off-tank out-threats and the chow's victim changes — so
the kiter falls straight back to its camp rule with no latch to manage (the handoff
*is* the trigger going inactive).

| Field   | Type        | Default | Meaning                                                            |
|---------|-------------|---------|--------------------------------------------------------------------|
| `add`   | string\|int\|array | **req** | Add name(s)/entry id(s) whose victim to check. Array = union (any token). |
| `range` | float       | `0`     | Max distance from the bot (`0` = anywhere in sight).               |
| `count` | int         | `1`     | Minimum number on the bot for the trigger to fire.                 |
| `role`  | string      | (all)   | Optional role filter (same tokens as `encounter_active`).          |
| `class` | string      | (all)   | Optional class filter, AND-ed with `role`.                         |

```json
{ "shape": "aggro_by", "add": "zombie chow", "range": 20.0, "role": "ranged", "class": "mage" }
```

> **Pair it with a "walk home" camp rule that OUTRANKS the peel.** On Gluth the
> kiter's camp `stack_point` sits **above** its peel `attack` in priority, so after
> a drag it always returns to its own gate (the camp wins until parked, then yields
> so the peel fires) instead of re-peeling the chow it just handed the off-tank at
> the center. The drag rule (this trigger) outranks both. See `gluth.json`.

### Trigger shape `is_alive` (→ `JsonIsAliveTrigger`)
The flicker-free **phase gate**: fires on the alive/dead state of named creatures
read from the bot's **threat list** (`find target`). Because it's **threat-based**
it has **no LOS and no range cap** — it never flickers for a bot standing far away
or with line of sight broken, which is exactly what `adds_near` (a sight+LOS
proximity scan) *cannot* guarantee. Use it for "are we still in this phase" gates
(e.g. "either Thaddius add alive" → run the add-phase rules + suppress) and, with
`present:false`, the inverse ("adds down → switch to the boss").

| Field     | Type        | Default | Meaning                                                                 |
|-----------|-------------|---------|-------------------------------------------------------------------------|
| `targets` | string\|array | **req** | Creature name(s). Matched by **NAME** against the threat list — entry ids are **not** supported here (use a name). |
| `present` | bool        | `true`  | `true`: fire while the alive condition holds. `false`: fire while it does not (adds dead). |
| `match`   | string      | `any`   | `any` = ≥1 of `targets` alive; `all` = every one alive.                  |
| `role`    | string      | (all)   | Optional role filter (same tokens as `encounter_active`).               |

> **CAVEAT — threat-scoped, not map-wide.** `find target` only sees creatures the
> bot **threatens**, so a mob a bot never engaged reads as not-alive. Fine for
> "we're fighting these adds" gates (everyone damaging/healing builds threat); it
> is **not** a global "alive anywhere on the map" check. If a future fight needs
> that, add a `detect:"map"` mode (a map-wide lookup) — not built yet.

```json
{ "shape": "is_alive", "targets": ["stalagg", "feugen"] }
{ "shape": "is_alive", "targets": ["stalagg", "feugen"], "present": false }
```

### Trigger shape `target_hp_ahead` (→ `JsonTargetHpAheadTrigger`)
Fires while the bot's **current target** is at/below `below` HP% **and** at least
one **other** named creature is `margin` HP% (or more) **higher**. The
cross-target HP compare a single-target gate can't do: the **death-sync throttle**
for twin adds that must die together (Thaddius's Feugen + Stalagg). Pair it with a
`suppress` rule listing the **`@damage`** category token (below) to zero the bot's
damage casts while *its* add is too far ahead, so the other catches up — the data
form of `ThaddiusGenericMultiplier`'s `≤40% / ≥3%` clamp. The `others` are located
by a **proximity scan** (`"nearest npcs"`), so it is **threat-independent**: a bot
reads both adds' HP even though it only ever threatens the one it tanks/DPSes. The
bot's own current target is excluded from `others`, so naming both adds is fine.
Evaluated per bot (it reads *that* bot's target), so the bots on the **ahead**
(lower-HP) add throttle while the bots on the behind add keep hitting.

| Field    | Type        | Default | Meaning                                                                 |
|----------|-------------|---------|-------------------------------------------------------------------------|
| `others` | string\|int\|array | **req** | Creature name(s)/entry id(s) to compare the bot's current target against. |
| `margin` | float       | `0`     | Throttle only when an `other` is this many HP% **above** the bot's target. |
| `below`  | float       | `100`   | Only throttle once the bot's target is at/below this HP% (the execute-range gate; `100` = always). |

```json
{ "shape": "target_hp_ahead", "others": ["feugen", "stalagg"], "margin": 3, "below": 40 }
```

### Trigger shape `target_victim` (→ `JsonTargetVictimTrigger`)
Fires while the bot's **current target** is being hit by a **bot** group member whose
role matches `role` (default `tank`) — i.e. *"my target is already handled by a
\<role\>."* Built for **`suppress`**: zero `"taunt spell"` while a tank's add is
already on **another tank**, so two tanks never taunt off each other during a
Magnetic-Pull-style swap (the boss's threat-swap re-assigns them on its own). The
taunt still fires to grab an add back from a DPS/healer — that victim isn't a tank,
so this stays inactive. A human / non-bot victim reads as "not handled" (inactive),
so the taunt can still recover the add. Evaluated per bot (reads *that* bot's target).

| Field  | Type   | Default | Meaning                                                       |
|--------|--------|---------|---------------------------------------------------------------|
| `role` | string | `tank`  | Victim role to match (same tokens as `encounter_active`, incl. `!`). |

```json
"suppress": [
  { "trigger": { "shape": "target_victim", "role": "tank" }, "actions": ["taunt spell"] }
]
```

### Trigger shape `manual_engage` (→ `JsonManualEngageTrigger`)
The **"call the pull"** gate. Fires while the bot's owner has issued **`.rjson pull`**
(an in-memory engage flag), `role` matches, and (if `add` is set) that add is alive
within `range`. Lets the raid leader kick off the engage *on command* — e.g. main
tank on one add, off-tank on the other — instead of waiting for combat. `.rjson stop`
(or `.rjson off`) clears the flag.

> **Hand-off is in the `move_to_target` ACTION, not here.** The pull stays active in
> combat on purpose; `move_to_target` latches once a bot **reaches** its add and then
> yields, so the in-combat AI takes over (see that shape). Do **not** gate this
> trigger on `IsInCombat()` — a bot flagged in combat *early* (an off-tank taunting,
> or anyone caught by AoE while still on the ramp) would lose its climb action and
> hand off to a C++ action that can't climb, getting stuck at the bottom. Latching on
> *reached* keeps it climbing until it's actually up. So you don't need `.rjson stop`
> after a clean pull. Corollary: **give pull rules no `attack` action** (especially
> healers) — let `move_to_target` climb, then the in-combat AI engages the nearest add
> / parks ranged at the anchor; a fixed `attack` here just fights the combat AI (e.g.
> drags a tank back to its original add after a swap).

**Pairing with the climb (`move_to_target`).** For a low→high platform engage,
drive the climb with a higher-priority **`move_to_target`** action on the same rule:
it walks the bot **toward the live add's Unit**, which paths up the ramp on its own
(see that shape — a fixed `(x,y,z)` point does *not* climb; it dives into the hazard
below). The `attack` then fires on arrival. So the modern Thaddius pull is fully
autonomous (no human leading); see `thaddius.json`.

**Choose who starts combat.** Set `"wait_for_combat": true` on a
`move_to_target` action to pause outside the creature's aggro radius.
Use an arrival `distance` inside that radius. The bot resumes when its
target enters combat. Leave the option off for the puller (the default).
For linked enemies, even the second tank can wait for the first tank's
pull. For example, engaging Stalagg also puts Feugen in combat.

**`range` (legacy / assignment gate).** An earlier workaround for the climb gated
the engage on proximity so a bot stayed silent and just **followed you up the ramp**
until you led it within `range` of its `add`. `move_to_target` supersedes that for
the *climb* itself, but `range` is still useful as a pure **assignment gate** (only
break off to *this* add once near it) and it **auto-hands-off on a knockback/pull**:
yanked out of `range`, the bot falls through to the in-combat rules (e.g. the
Level-1 nearest-pet positioning), which retarget it.

| Field   | Type        | Default | Meaning                                                                 |
|---------|-------------|---------|-------------------------------------------------------------------------|
| `add`   | string\|int | (none)  | Only fire while this add is **alive** (proximity scan, threat-independent). The per-add assignment key; also stops the rule once the add dies. |
| `range` | float       | `0`     | With `add`: only fire within this many yards of it (`0` = any distance in sight). Set it so bots follow you up first and break off near their add. |
| `role`  | string      | (all)   | Role filter (same tokens as `encounter_active`, incl. `!` exclusions) — give MT vs OT different adds. |
| `split` | string      | (none)  | `"i/n"`: divide the **bots** matching `role` into `n` contiguous groups (by stable group order) and fire only for the `i`-th. Sends **one role to two targets** — e.g. healers `split:"1/2"` → left add, `split:"2/2"` → right — which a single role token can't. Humans aren't counted, so the bots divide evenly; dead bots still count (sides don't reshuffle on a death). |

```json
{ "trigger": { "shape": "manual_engage", "add": "stalagg", "role": "maintank", "range": 25.0 },
  "actions": [ { "shape": "attack", "params": { "targets": "stalagg", "detect": "nearest" }, "priority": 1 } ] }

{ "trigger": { "shape": "manual_engage", "role": "healer", "split": "2/2" },
  "actions": [ { "shape": "move_to_target", "params": { "target": "feugen", "detect": "nearest", "distance": 5.0 }, "priority": 3 } ] }
```

### Action shapes

| Shape             | Class                       | `params`                                  | Behavior |
|-------------------|-----------------------------|-------------------------------------------|----------|
| `orbit_point` | `JsonOrbitPointAction` | `x, y, radius, segments, clockwise`, optional `interval` or `kite` | Circle a fixed center. Set `interval` in ms to pause between steps, or set `kite` to steer around moving enemies. Omit both for a continuous fixed orbit. |
| `stack_point`     | `JsonStackPointAction`      | `x, y, radius`, `hold` (bool), `z` (optional) | Move to (x,y) and stay within `radius` (tight raid stack). **`hold:true`** = once parked, *own the tick* (stand still) instead of yielding — stops a bot parked **off** the boss with no current job (e.g. a Gluth off-tank between chow waves) from falling through to generic combat and running at the boss. **`z`** = an explicit anchor height for an **elevated** spot (Thaddius add platforms): moves in 3D so the bot climbs instead of yielding on the floor below. Omit both for a plain ground stack. |
| `spread`          | `JsonSpreadAction`          | `radius`, `min_interval` (ms, default 3000) | Move away from the nearest **other ranged/healer** within `radius`. Ignores the melee/tank stack and repositions at most once per `min_interval` so casters aren't interrupted. Yields when clear. |
| `attack`          | `JsonAttackAction`          | `targets` (name/entry, string or array), `boss` (fallback, default file `boss`), `detect` (`threat`\|`nearest`), `select` (`lowest_hp`\|`nearest`), `sticky` (bool, default true), `max_hp_pct`, `max_range` | Pick one creature to attack — the lowest-HP / nearest match from `targets`, falling back to `boss` when none are alive. **`detect`** = `threat` scans the attacker/threat list (default); `nearest` scans nearby NPCs so **off-threat** objects are visible (Web Wrap cocoons, un-aggroed adds). **`select`** = `lowest_hp` (default when `detect:threat`) is "kill adds first"; `nearest` (default when `detect:nearest`) is closest-first. **`max_hp_pct`** / **`max_range`** (both default `0` = off) filter the candidate set to adds at/below that HP% and/or within that many yards — so `{targets:"zombie chow", max_hp_pct:10, max_range:35}` self-gates to the Decimate burn (chow are only candidates while at 5%, else it falls back to `boss`), no separate phase trigger needed. **`sticky`** (default `true`) keeps the bot on its current match until it dies — no cast-cancel thrash when two candidates' "best" flips tick-to-tick. **`sticky:false`** re-picks the best every tick: use it with `select:nearest` so a tank yanked to the other add by **Magnetic Pull** swaps to the now-nearest add instead of running back to its original target (Thaddius). Matches by name **or** entry id; yields when already on target. To just focus one creature (e.g. the boss), name it in `targets`. Merges the former `attack_target`, `attack_priority` (`threat`+`lowest_hp`) and `attack_nearest` (`nearest`+`nearest`). |
| `move_to_target`  | `JsonMoveToTargetAction`    | `target` (name/entry, string or array), `detect` (`nearest`\|`threat`, default **`nearest`**), `distance` (yd, yield threshold, default 0), `boss` (fallback, default file `boss`), `then` (swap-recovery set, string or array) | Path to a live named creature's **actual position** (the nearest match) via an **exact-waypoint** `MoveTo` — the generic "run to the add / boss" primitive, and the only reliable **elevated-platform climb**. The trap it sidesteps: a normal `MoveTo` to any `(x,y,z)` (fixed point *or* a live unit) routes through `SearchForBestPath`, which **discards your Z** and re-snaps the destination to the **shortest-path** surface — from the floor that's the hazard *under* the platform, so bots walk across it to the spot below the target and never climb (the Thaddius pull bug; confirmed in-game — bots stuck at z≈292 while the add sat at z≈312, then dragged it down once aggroed). `move_to_target` passes `exact_waypoint=true`, keeping the target's literal Z, so recast routes **up the ramp** to the platform poly (still a real navmesh path). `detect` defaults to **`nearest`** (a proximity scan) — unlike `attack` — because the use case is reaching something the bot doesn't threaten yet (the `.rjson pull`). **Reached-latch:** it *holds* the tick while climbing (so nothing drags it off the ramp), and the instant it gets within `distance` it **latches and yields every tick thereafter** — handing positioning to the in-combat AI even as the add moves (a healer's add walking, a tank thrown by Magnetic Pull). It re-arms only when the bot is **out of combat AND far** from the target (a wipe / fresh pull), so the latch survives the whole engagement. Latching on *reached* (not "in combat") matters: a bot flagged in combat early while still climbing keeps climbing instead of stalling. Emits a throttled `[RaidJson][move_to_target]` debug line per bot in `Playerbots.log` (`reached=1` = handed off; watch the bot's Z **rise toward the target's** during the climb). **`boss` fallback hazard:** when no named target is alive it falls back to `boss` (default = the **file boss**), and since the rule's trigger can stay active into later phases (e.g. `manual_engage` runs the whole encounter), that fallback makes the pull keep walking bots toward the *boss* after the add dies — on Thaddius this fought the polarity `stack_point` at equal relevance and produced a "run back and forth, can't hold the charge spot" bug. For a pure pull-to-add rule that should go **inert** once its add dies, set **`"boss": ""`** to disable the fallback (no target ⇒ yields). **`then` (Magnetic-Pull swap recovery):** the permanent in-combat latch is wrong for a tank that gets *flung off its platform* by a swap — the in-combat C++ `MoveTo` can't climb back, so it's stranded out of taunt range (Thaddius: seen at z≈338 above Stalagg) and its add runs loose. Set `then` to the add set the tank may be thrown across (e.g. `["stalagg","feugen"]`): after the **first** reach the rule re-paths to the **nearest** of `then` (the add it landed on, not its original), and the latch **re-arms in combat** when the bot is flung **> distance+40** away so it re-climbs via exact-waypoint, reaches, and hands back. The named `target` still drives the *first* climb so the initial role split holds; both reset on a real wipe (out of combat + far). Omit `then` (default) for healers/ranged/melee that never get pulled — they keep the permanent latch. |
| `tank_adds`       | `JsonTankAddsAction`        | `add`, `boss` (default file `boss`)       | Off-tank (assist-tank #0) gathers every living add named `add` and drags it onto the main tank / boss. attack → taunt → reposition. |
| `tank_swap`       | `JsonTankSwapAction`        | `aura` (debuff name), `stacks` (default 1), `boss` (default file `boss`), `detect` (`threat`\|`nearest`), `watch` (`victim`\|`maintank`) | **A16 stacking-debuff tank rotation** — a self-contained 2-tank swap. Wire it on **both** swap tanks (e.g. `maintank` and `offtank1`). For each: **if I'm the active tank** (the boss is on me) it holds the boss and *yields to my own rotation* so I tank + go ham; **if I'm the off tank** it **stands ready and does NOT attack the boss** (owns the tick, so no premature pull-aggro) until the watched tank carries `stacks`+ of `aura` (Mortal Wound, Crunch Armor, Gormok Impale, …), then it taunts and takes over. Taunt is `DoSpecificAction("taunt spell")` which **force-runs** the class taunt regardless of relevance, so a `suppress` of `"taunt spell"` (to stop a relieved tank auto-taunting back) doesn't block the swap. **`watch`** = `victim` (default): gate on the boss's **current victim** → symmetric ping-pong, each tank takes over when the other hits the cap (Gluth Mortal Wound, Kologarn, Festergut, AQ40). `maintank`: gate on the designated **main tank**, and only the **primary relief tank (assist #0)** acts, so one off-tank covers while the MT detoxes and the rest keep their own job. `detect:nearest` lets a swap tank that isn't currently on the boss still locate him. |
| `snare_area` | `JsonSnareAreaAction` | `spells` (ordered array), `add` (name or entry), `target`, `range`, `boss`, `min_hp_pct`, `max_hp_pct` | Try the first castable spell, yielding to movement when none is available. Use `self` for a trap or nova when an add is nearby, `nearest` for the closest add, or `cluster` for the add with the most neighbors within 10 yards. These measure range from the bot. See [Kiting a pack](#kiting-a-pack) for `leak` and `loose`. |
| `position_vs_boss`| `JsonPositionVsBossAction`  | `anchor` (`radial_out`\|`behind`\|`front`\|`left`\|`right`), `distance`, `angle_offset`, `only_if_closer`, `boss` | Move to a single spot defined **relative to the boss** (A3/A4). `radial_out` = straight out along the boss→bot bearing (back off wherever you stand); the facing modes = a bearing off the boss's **orientation** (`behind`=+π, `front`=0, `left`=+π/2, `right`=−π/2) plus `angle_offset` (extra radians). `only_if_closer:true` yields once already ≥ `distance` away (a "maintain range" check). Generic form of Grobbulus's move-away (`radial_out`+`only_if_closer`) and go-behind (`behind`+`angle_offset`); also Onyxia move-to-side, Yogg face-away, etc. |
| `timed_safe_zone` | `JsonTimedSafeZoneAction`   | `zones` (array of `[x,y]`), `pattern` (array of zone indices), `z`, `first_at` (ms), `interval` (ms), `hold` (bool), `cast_while_moving` (bool), `tolerance` (default 5.0) | **A6 eruption dance** as data. The room has fixed safe `zones`; on a deterministic clock one zone after another is the only safe spot. Predicts the current safe zone (`pattern[k]` where `k` counts eruptions from `first_at`/`interval`) and stands on it. The generic form of `HeiganDanceAction`. `hold:true` = own the tick even when parked (tight cadence, no casting); `hold:false` = yield once parked so rotations run between eruptions. `cast_while_moving:true` = while **en route**, yield the tick so the bot's rotation fires INSTANTS as it relocates (the engine refuses cast-time spells while moving, so only instants come out) — **requires a `suppress` rule** (below) zeroing the movement-hijackers, else they grab the yielded tick. Per-bot clock auto-anchors on first run and re-anchors after a long idle gap (the rule going dormant across the *other* phase), so gate each phase with its own rule + cadence. |

```json
{ "shape": "stack_point",     "params": { "x": 3272.49, "y": -3476.27, "radius": 4.0 }, "priority": 3 }
{ "shape": "spread",          "params": { "radius": 8.0, "min_interval": 3000 }, "priority": 2 }
{ "shape": "attack",          "params": { "targets": "anub'rekhan" }, "priority": 1 }
{ "shape": "attack",          "params": { "targets": "crypt guard", "boss": "anub'rekhan" }, "priority": 1 }
{ "shape": "attack",          "params": { "targets": 16486, "detect": "nearest", "boss": "maexxna" }, "priority": 2 }
{ "shape": "move_to_target",  "params": { "target": "stalagg", "detect": "nearest", "distance": 3.0 }, "priority": 3 }
{ "shape": "tank_adds",       "params": { "add": "crypt guard", "boss": "anub'rekhan" }, "priority": 2 }
{ "shape": "timed_safe_zone", "params": { "zones": [[2756.0,-3704.0],[2794.9,-3668.1]], "pattern": [3,2,1,0,1,2], "z": 276.54, "first_at": 7000, "interval": 4000, "hold": true }, "priority": 32 }
{ "shape": "orbit_point",     "params": { "x": 3281.23, "y": -3310.38, "radius": 35.0, "segments": 8, "clockwise": true, "interval": 15000 }, "priority": 3 }
{ "shape": "position_vs_boss","params": { "anchor": "radial_out", "distance": 18.0, "only_if_closer": true }, "priority": 2 }
{ "shape": "position_vs_boss","params": { "anchor": "behind", "distance": 24.0, "angle_offset": 0.3927 }, "priority": 2 }
{ "shape": "snare_area",      "params": { "spells": ["Frost Nova","Arcane Explosion","Frost Trap"], "add": "zombie chow", "target": "self", "range": 10.0 }, "priority": 2 }
{ "shape": "snare_area",      "params": { "spells": ["Concussive Shot","Cone of Cold"], "add": "zombie chow", "target": "leak", "boss": "gluth" }, "priority": 2 }
{ "shape": "tank_swap",       "params": { "aura": "mortal wound", "stacks": 3, "boss": "gluth", "detect": "nearest", "watch": "victim" }, "priority": 5 }
{ "shape": "tank_swap",       "params": { "aura": "crunch armor", "stacks": 3 }, "priority": 3 }
```

> **Priority note for `timed_safe_zone` (and any movement shape that must beat
> avoid-aoe):** the generic `"avoid aoe"` action sits at `ACTION_EMERGENCY = 90`,
> above `ACTION_RAID` (60). To win the relevance race outright, wire survival
> movement at **`priority ≥ 31`** (offset on `ACTION_RAID`=60 → relevance ≥ 91 >
> 90). The loader does not clamp priority. A shape that holds the tick while it
> owns movement then beats everything below 91. When you instead want the shape to
> **yield** (e.g. `cast_while_moving`), priority alone isn't enough — yielding
> re-exposes the hijackers — so pair it with a `suppress` rule (below).

---

## Kiting a pack

Use a fixed center in an open, level area that healers can cover. With
`kite` set, each movement decision compares five destinations on the next arc
and estimates the closest approach of each engaged, matching creature for up to
1.5 seconds. A creature chasing the bot counts twice as much as one crossing
its path. The regular pathfinder handles the selected move.

```json
{
  "trigger": { "shape": "adds_near", "role": "offtank", "add": "zombie chow", "range": 38 },
  "actions": [{
    "shape": "orbit_point", "priority": 6.4,
    "params": { "x": 3292, "y": -3154, "radius": 16.5, "kite": "zombie chow" }
  }]
}
```

- `kite` accepts a creature name, entry ID, or array. Use `aggro_by` as
  the trigger to start only when a mob targets the bot.
- `clearance` defaults to 8 yards. The bot also considers melee reach and
  movement leeway. This is a preference. Faster pursuers still need slows.
- `max_deviation` limits the inward or outward shift of the destination in
  yards. It defaults to 30% of the radius, capped at 5 yards. Allow extra room
  for corners and terrain. Adaptive movement computes the arc from run speed
  and ignores `segments`. It cannot be combined with a positive `interval`.
- Keep instant slows and taunts above the movement priority. The movement
  action never casts or changes its target.
- In Raid Lab, `action_outcomes["orbit_point:kite"]` counts route choices.
  `rsim.py diag REPORT --window 12:90` shows tank stacks and sampled
  melee contact. Each observed add contributes once per sample. The replay's
  `speed` is the current walk or run speed setting, including slows.

### Picking up fresh spawns

For a gate team, use `snare_area` with `"target": "incoming"`. It checks
distance from the **bot** and chooses the nearest matching add that has no
victim or is targeting the boss. A one-second reservation per creature lets
another puller pick a different add while a projectile travels. Failed casts
release the reservation immediately. The boss must be visible.

Use a higher-priority `aggro_by` rule to return to the kite route once the
add turns, then a lower-priority `stack_point` to return to the assigned
gate. Keep the gate in casting range of the boss so pullers can deal damage
between waves. `action_outcomes["snare_area:incoming"]` counts successful
cast requests by puller. Check actual pursuit in the spatial samples.

```json
{
  "shape": "snare_area", "priority": 8,
  "params": {
    "add": "zombie chow", "target": "incoming", "boss": "gluth",
    "spells": ["Ice Lance", "Fire Blast"], "range": 31, "min_hp_pct": 15
  }
}
```

### Supporting a moving pack

`support_kite` follows the densest cluster of matching enemies chasing
other tanks in the same raid. Bots without the named spell skip this job.
Use an instant self-centered slow. The bot leads the cluster slightly,
casts within `radius` yards and waits at least `interval` milliseconds
between successful casts. It tries the optional self-cast `recover` spell
when low on power, then yields to lower-priority actions if recovery fails.
Provide a boss damage fallback for rage. The action never selects an add
for melee. Raise the priority of a separate burn rule for weakened adds.

```json
{
  "shape": "support_kite", "priority": 6.9,
  "params": {
    "add": "zombie chow", "spell": "piercing howl", "recover": "bloodrage",
    "radius": 9.5, "interval": 5000, "min_hp_pct": 15
  }
}
```

Raid Lab tracks casts, follow moves, recovery casts and low-power decisions
in `action_outcomes["support_kite:<spell>"]`. Full-pull `rsim.py diag` also
reports `add_boss_contacts`. Damage events, unique attackers, and the times
at which bosses killed adds are separate measures. Check all three, since
a boss can consume an add before the add deals damage.

### Picking up strays

Give an interceptor a higher priority than movement. Both `snare_area`
interception modes measure range from the boss and try closer adds first
within each group. They start with unclaimed adds and adds targeting the
boss, then try adds on other players or pets. An out-of-range target does
not block the next candidate.

- Use `"target": "loose"` to save taunts when all remaining adds target the
  caster or a tank. Area effects can still hit other mobs.
- Use `"target": "leak"` to allow casts on those held adds as a last resort,
  for example to refresh slows. Both modes require a visible boss.
- Raid Lab reports successful casts by the victim at selection time in
  `action_outcomes` under `snare_area:loose` and `snare_area:leak`.

```json
{
  "shape": "snare_area", "priority": 6.7,
  "params": {
    "spells": ["Growl", "Faerie Fire (Feral)"], "add": "zombie chow",
    "target": "loose", "boss": "gluth", "range": 75, "min_hp_pct": 15
  }
}
```

## Mind-controlled teammates

Use `cast_on_unit` with `target: "controlled_teammate"` for non-damaging crowd control.
It finds the closest living, charmed group member in sight within `max_range`, skipping
players who are already incapacitated or reserved. An optional `target_aura` narrows
the eligible charms. Each caster checks the range and cooldown of its own spells.
With `claim_slot`, only a successful cast start reserves that player. The reservation
lasts at least as long as the cast. A second mage can cover another player in the same
subgroup. Use an aura trigger so the raid only evaluates the action when needed.

```json
{
  "trigger": {"shape": "unit_aura", "unit": "any_raid", "aura": "chains of kel'thuzad", "role": "dps"},
  "actions": [{
    "shape": "cast_on_unit", "priority": 8.8,
    "params": {
      "target": "controlled_teammate", "spells": ["polymorph", "hex", "repentance", "blind", "hammer of justice"],
      "max_range": 30, "move_to_range": false, "claim_slot": "charm_cc", "claim_ttl_ms": 1200
    }
  }]
}
```

Shared target and spell checks protect charmed teammates from attacks, dispels that
cannot free them, and nearby area damage. Keep ordinary dispels available for the rest
of the raid. Existing ground damage and automatic procs may still break control.

## Personal cooldowns

Use `tank_low_hp` with `which: "self"` for a tank's own defenses. Use
`"any_tank"` for an external save that can help another tank. The
`unit_aura` trigger accepts `min_stacks` and `split`. With a class filter,
the split counts only bots matching both role and class.

To end a self-cast immunity early, `coordinated_cd` accepts
`auto_cancel_ms` from 1 to 5000. Omit it to keep the full buff. Cancellation
applies only to the bot's own positive, non-passive, cancellable buff.
The channel's `duration_ms` and `gap_ms` still control coordination.
Verify the spell's effect on the specific debuff. Divine Shield with early
cancellation left Infected Wound stacks intact in the Gluth 25N test.

```json
{
  "trigger": {
    "shape": "unit_aura", "unit": "self", "aura": "stacking debuff", "min_stacks": 5,
    "role": "offtank", "class": "paladin"
  },
  "actions": [{
    "shape": "coordinated_cd", "priority": 8.9,
    "params": {
      "channel": "cleanse", "spells": ["divine shield"], "target": "self",
      "auto_cancel_ms": 300, "duration_ms": 300, "gap_ms": 1000
    }
  }]
}
```

Use `"@cd:ot_self_cd"` in a suppression rule to reserve that channel
for the selected bots. This blocks the entire named channel. Ordinary
class actions still need their own suppression entries.

## Suppress — data-driven multipliers (the `InitMultipliers` analog)

The hand-tuned C++ strategies install **multipliers** that zero an action's
relevance during a phase (e.g. `HeiganDanceMultiplier` zeros `"avoid aoe"` so the
dance wins). `json-raid` exposes the same capability as data: a top-level
`suppress` array, sibling to `rules`.

```json
"suppress": [
  { "trigger": { "shape": "encounter_active", "boss": "heigan the unclean" },
    "actions": ["avoid aoe", "reach spell", "combat formation move", "flee"] }
]
```

Each entry: while its `trigger` (resolved exactly like a rule trigger — a `name`
or a shape) is active **for that bot**, every listed action **name** has its
relevance forced to 0, so it can't be selected. Names are matched against the
action's `getName()` — use the registered name (`"avoid aoe"`, `"reach spell"`,
`"reach melee"`, `"combat formation move"`, `"flee"`, …).

**Category token `@damage`** — instead of (or alongside) action names, list
`"@damage"` to zero **every non-healing damage cast** (the type filter
`dynamic_cast<CastSpellAction*> && !CastHealingSpellAction`, which a name list
can't express). This is the data form of the C++ DPS-clamp multipliers: pair it
with the `target_hp_ahead` trigger for a twin-add death-sync throttle (slow the
ahead add's DPS so the other catches up). Soft throttle — like the C++ original,
melee auto-attacks aren't suppressed, only casts.

**Grace window `after_ms`** (or `after_seconds`) — optional per suppress entry:
suppression activates only once the `trigger` has been **continuously active for
≥ N ms**. Leaves an opening window where the listed actions still fire normally,
then disables them for the rest of the phase. The grace timer resets whenever the
trigger goes inactive, so a multi-wave re-entry gets a fresh window. Typical use:
**Thaddius no-in-fight-taunts** — `{ trigger: "thaddius phase pet", after_ms: 5000,
actions: ["taunt", "taunt spell", "dark command", "hand of reckoning",
"righteous defense", "growl"] }`. Magnetic Pull cleanly transfers threat in the
boss script, so a re-taunt is unnecessary and a paladin's 30/40-yard taunt
(Hand of Reckoning / Righteous Defense) lets the MT steal back across platforms.
The 5s grace preserves the *initial* tank pickup at the pull, then disables every
class taunt for the rest of the add phase.

The primary use: let a movement shape **yield the tick for instant casts**
(`cast_while_moving`) without the eruption-dodge / reach / formation actions
grabbing the yielded tick and dragging the bot off its route. Pick the suppress
list deliberately — e.g. leave `"reach melee"` *un*-suppressed if melee still need
to close on a tanked boss during the phase. (This also lets a Level-1 port carry a
multiplier its C++ original relied on, like four_horsemen.)

> **Yielding shapes must suppress the C++ instance-strategy action that shares
> their trigger.** `.rjson on` strips the C++ instance strategy, but
> `PlayerbotAI::ApplyInstanceStrategies` **re-adds it on zone-in/reset** — so the
> C++ strategy is usually still loaded *alongside* json-raid. A shape that *holds*
> the tick masks this (it wins at its priority and the C++ action never runs). A
> shape that *yields* does not: the C++ action (e.g. `heigan dance` @ `ACTION_RAID+3`)
> catches the yielded tick and holds it, so the rotation never fires. Add that C++
> action's name to the `suppress` list. (Diagnose from `Playerbots.log`: the C++
> action's `- OK` count tracking your shape's `- FAILED`/yield count is the tell.)

---

## Level 1 — reference existing C++ by name (the escape hatch)

For anything the shapes can't express, name an already-registered C++ trigger or
action; JSON only re-wires/re-prioritizes it.

- Triggers: see `Naxxramas/RaidNaxxTriggerContext.h` (and `Raid<X>TriggerContext.h`).
- Actions: see `Naxxramas/RaidNaxxActionContext.h` (and `Raid<X>ActionContext.h`).
- Class spells (`"shield wall"`, `"barkskin"`, …) from the class action contexts.

`four_horsemen.json` is a full Level-1 example (reproduces `RaidNaxxStrategy.cpp`
lines ~149-190 as data, including the +4/+3/+2/+1 priority layering). Use Level-1
when behavior is genuinely bespoke; otherwise prefer a generic shape.

---

## Worked example — `anubrekhan.json`

Six rules, all role + phase gated. Outside Locust Swarm: main tank holds the boss,
off-tank tanks Crypt Guards on the boss, ranged/healers spread for Impale, DPS hit
the boss. During Locust Swarm: the tank kites the ring while everyone else stacks
tightly in the center.

```json
{
  "name": "anubrekhan",
  "boss": "anub'rekhan",
  "rules": [
    { "trigger": { "shape": "encounter_active", "role": "maintank",    "boss_aura": "locust swarm", "aura_present": false },
      "actions": [ { "shape": "attack", "params": { "targets": "anub'rekhan" }, "priority": 1 } ] },

    { "trigger": { "shape": "encounter_active", "role": "maintank",    "boss_aura": "locust swarm", "aura_present": true },
      "actions": [ { "shape": "orbit_point", "params": { "x": 3272.49, "y": -3476.27, "radius": 45.0, "segments": 16, "clockwise": true }, "priority": 3 } ] },

    { "trigger": { "shape": "encounter_active", "role": "notmaintank", "boss_aura": "locust swarm", "aura_present": true },
      "actions": [ { "shape": "stack_point", "params": { "x": 3272.49, "y": -3476.27, "radius": 4.0 }, "priority": 3 } ] },

    { "trigger": { "shape": "encounter_active", "role": "offtank",     "boss_aura": "locust swarm", "aura_present": false },
      "actions": [ { "shape": "tank_adds", "params": { "add": "crypt guard", "boss": "anub'rekhan" }, "priority": 2 } ] },

    { "trigger": { "shape": "encounter_active", "role": "ranged,healer","boss_aura": "locust swarm", "aura_present": false },
      "actions": [ { "shape": "spread", "params": { "radius": 8.0 }, "priority": 2 } ] },

    { "trigger": { "shape": "encounter_active", "role": "dps",         "boss_aura": "locust swarm", "aura_present": false },
      "actions": [ { "shape": "attack", "params": { "targets": "crypt guard", "boss": "anub'rekhan" }, "priority": 1 } ] }
  ]
}
```

Why it composes: a ranged DPS matches both the `dps` rule (attack @1) and the
`ranged,healer` rule (spread @2) — spread wins when stacked, otherwise it yields and
the bot attacks. During Locust Swarm the `aura_present:false` rules go quiet and the
two `aura_present:true` rules take over.

---

## Hard limits — what stays C++

Shapes wire and parameterize; they don't implement novel logic. Keep these in C++
and reference them by name (Level 1):

- Positional phase clocks where the safe spot is **reactive or random** (Sapphiron
  flight — dodge wherever the ice blocks land). The *movement* is bespoke. (Several
  special cases are now generic: a fixed-pattern timed safe zone like the **Heigan
  dance** is `timed_safe_zone`; a periodic *cast* you only need to pre-mitigate is
  `pre_cast_window`; and **Thaddius polarity** — once thought bespoke because it's
  "keyed on the bot's own debuff" — is `encounter_active` + `self_aura` driving a
  per-polarity `stack_point`, because the C++ already groups by *fixed* left/right
  anchors, not dynamic regroup.)
- **Vertical / jump transitions** (z-platform → floor drops via `JumpTo`, e.g.
  Thaddius's adds-platform → low-platform transition). No movement shape paths over
  a navmesh gap. Detection compounds it: a non-attackable boss with the adds dead
  has no threatener, so no `encounter_active` rule fires during the transition.
- General multi-actor assignments beyond the paired `relay` tactic below.
- Anything reading boss script internals (channel state, `_currentSection`).
- **Cross-target / coordinated-kill HP comparisons** are *no longer* a hard limit:
  `target_hp_ahead` + the `@damage` suppress token express twin-add death-sync
  (Thaddius) as data.

### Paired relay (experimental)

Use at most one relay in `rules`. This example uses placeholder names and coordinates.

```json
{"tactic":"relay","targets":["left","right"],"watch":["west","east"],
 "stations":[[10,20],[80,20]],"z":3,"stacks":3,"priority":9}
```

The relay expects two mobile, tauntable primaries. Give the optional pair of
stationary enemies and measured positions together on a common floor.
Omit `watch`, `stations` and `z` together for just two targets.
Each watch gets a ranged guard and a healer. Extra ranged players alternate
on incoming casts. Surplus tanks can absorb casts and a fifth healer can
cover both watches. All assignments are bot-only.

The threshold applies to a fresh increase reaching `stacks` from the assigned
enemy. Each bot remembers each source through swaps. Crossing a threshold
in transit consumes it. A fade below the threshold rearms that source.
The maximum hostile stack from each caster counts, so unrelated auras
from the same enemy can still matter.

Primary groups stay on their anchors. Tanks close to taunt range, acquire
the opposite target and bring it home. Completion requires both actual
victims back in position. A destination cast flagged for shared damage
holds nearby players at the observed point. Two casts supply a period for
deferring an exchange.
On the watches, reserves cross first. A dead reserve can leave a post
uncovered at release. Watch healers periodically check the floor, exposure,
range and sight of the actual guards. Healers with hostile-target mana
recovery prefer close assignments. A quicker heal can be selected when a
long heal would miss an observed hostile cast or melee swing.

Low-mana relief from a primary requires another stationary healer with
mana and sight of the sending victim. A reserve can take over a rear duty
during a local heal if the guard is healthy and both occupied primaries
have cover. The cast can still be canceled or land too late.

These are experimental defaults. The geometry assumes exposure radii of 55
and 45 yards, roughly parallel lanes and space for up to 97 yards of depth.
Floor and sight checks only test endpoints. An unavailable reserve, blocked
route or a failed taunt can still leave a post uncovered. A cast alone cannot
establish effective healing. Use `python tools/rsim.py coverage report.json
--spell "Spell Name" --relay --window 40:60` to compare destinations,
assignment changes, exposure, taunt requests and landed gains. A swap's
`arrived` signal for watches refers to the first wave only. Use
`python tools/rsim.py relay report.json --details --lanes-from 25` for the
first loss, observed taunt pickups, handoffs and direct healing results.

If you find yourself wanting a new *kind* of behavior repeatedly, that's a signal
to add a new generic shape (below) rather than a one-off C++ action.

---

## Adding a new Level-2 shape

1. Add a `Json*` class in `JsonStrategy/JsonStrategyActions.{h,cpp}` (or
   `...Triggers`). Multiply-inherit `Qualified`; parse params in
   `Qualify(std::string)`; override `getName()` → `"<base>::" + qualifier`. Wrap an
   existing C++ primitive where possible (e.g. `MoveInsideAction`, `AttackAction`).
2. Register its base name in `JsonStrategyContexts.h`.
3. Teach `JsonStrategyLoader.cpp` to translate the new `shape` + `params` into
   `"<base>::<encoded params>"` (CSV for numbers, `key=val|key=val` for names).
4. Document it in the shape table above.
5. Re-run cmake **configure** if you added files (module is glob-collected).
```


## Raid Brain 2.3 execution options (private Lab)

These parameters opt into the execution candidate. The live server and all historical JSON files keep their previous behavior. Use the normal trigger and explicit action priorities. A higher ranked survival order should run before a station or focus. A new engine decision needs a fresh matching trigger offer. A queued action alone cannot renew an assignment. The first satisfied owner guards the rest of the decision and releases at its end. Invalidation, expiry of a timed trigger, a new phase or an emergency therefore needs no cancel rule. These are engine decision boundaries. Already active casts and movement splines can outlive one decision.

### Station and relief

* Ordinary `stack_point` moves and yields on arrival. `hold: true` keeps consuming the decision after arrival. Use this when doing nothing else is intentional.
* `defend: true` with positive radius yields for useful local work. Do not combine it with hold. Reissue the station using a persistent trigger to return after displacement. Ordinary spacing, chasing and some movement requests are constrained. Forced motion and higher priority survival are allowed. Healing prefers an injured ally in sight near the anchor with ordinary selection as fallback. This is a preference, not a guarantee of survival.
* `local_tank: true` also limits tank assist, pickup, attacks and taunts outside the post. Use only for a local tank. A tank protecting a central group may need to intercept distant enemies. This setting is separate from defend.
* `handoff: [x,y,z]` requires an explicit home z. Give the two tanks reciprocal alternate points. After reaching home, a clear landing near the opposite point changes the defended side. A small knockback keeps the current side. A failed crossing alone cannot transfer the duty. The landing latch resets on a fresh pull epoch. It detects geography, not why the actor moved.
* `post` and `posts` are one-based position and roster width (1 to 40). Use a role on `manual_engage` with no class or split. Use one rule per post and the same role and width across a line. The first N eligible in-map bots in group order, including dead members, are primary. With N=2, members 1,3,5 back one station and 2,4,6 back the other. Death promotes the next living member on that line. Revival restores precedence. Keep reserves free of conflicting duties. A missing line stays vacant. Disconnects and roster or role changes can reindex members. A post requires its trigger to stay eligible.

```json
{
  "trigger": {"shape":"manual_engage","role":"healer"},
  "actions": [
    {"shape":"stack_point","params":{"x":2490,"y":-2955,"z":241.3,"radius":6,"defend":true,"post":1,"posts":3},"priority":8}
  ]
}
```

### Focus and controlled units

* Add `"own":true` to an `attack` action's params to keep a satisfied valid target through the rest of that decision. It blocks lower JSON picks, DPS or tank assist and lowest-HP retargets. Normal class actions can still use the tick. Avoid duplicate suppress rules. Set higher priority for any emergency or temporary target override.
* `charm_and_cast` with `sequence:true` uses normal direct spell casts. A cooling first command yields for a lower pet command while protecting the channel from ordinary actions. Put the defensive pet command above its taunt. Range and failed casts still matter. For a sequenced boss command, `"protect_aura":"bone barrier"` requires that visible aura. A successful cast records one enemy, controlled unit and owner per coordinator. The taunt guard is valid only while that unit is alive, still controlled by that owner, protected and the enemy's actual victim within the same epoch and claim lifetime (at most 30 seconds). A cast or a sampled hit alone cannot establish a safe handoff.

### Staggered recovery

For `coordinated_cd`, use `pressure:true` with one recovery spell. Give all three rules the same channel and gap of at least 1000 ms. The staged policy uses 12000 ms duration and gap, `encounter_active`, non-tank druids with `innervate` and `lowest_mana_healer`, priests with `hymn of hope` on self and healer shamans with `mana tide totem` on self. Include ferals if the group has them. Their class action handles caster form. Use these rules in place of the old HP gates in a private global. Keep the original global for controls.

```json
{"shape":"coordinated_cd","params":{"pressure":true,"spells":"innervate","target":"lowest_mana_healer","channel":"mana_recovery","duration_ms":12000,"gap_ms":12000},"priority":4.1}
```

Only living nearby mana healers contribute. Tide uses the caster's subgroup within 30 yards. Other spells consider 40 yards. Single-target selection checks sight and existing Innervate. Pressure uses the low and mean mana percentages and recent net change, which includes regeneration, replenishment and changes in nearby membership. Audit actual spell events, mana received and recovery cooldowns before tuning the thresholds. See `raid-lab/brain-v2-3-execution/fixtures/pressure/_global.json` and `docs/raid-brain-2/diagnostics-execution.md` in the parent workspace. These are engineering candidates. The learner vocabulary and prompts are unchanged.
