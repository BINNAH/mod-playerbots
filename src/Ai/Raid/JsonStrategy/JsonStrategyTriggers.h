/*
 * JSON-driven raid strategy — generic Level-2 triggers.
 *
 * Parameters arrive via the factory "::qualifier" channel (see Qualified).
 * All triggers parse and cache their qualifiers once in Qualify() so IsActive()
 * does zero string allocations on the hot bot AI tick.
 */
#ifndef _PLAYERBOT_JSONSTRATEGYTRIGGERS_H
#define _PLAYERBOT_JSONSTRATEGYTRIGGERS_H

#include "NamedObjectContext.h"  // Qualified
#include "Trigger.h"

#include <string>
#include <vector>

// Shape T7 "encounter_active": the universal raid condition. Active while a
// named boss is engaged/found, optionally narrowed by role, class, split,
// boss_aura, self_aura, boss_hp_below, boss_hp_above. Feeds boss state into
// RaidCoordinator so all 25 bots share one synchronized encounter clock.
class JsonEncounterActiveTrigger : public Trigger, public Qualified
{
public:
    JsonEncounterActiveTrigger(PlayerbotAI* ai) : Trigger(ai, "json encounter") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json encounter::" + qualifier; }

private:
    std::string _boss;
    std::string _bossLower;
    std::string _role;
    std::string _klass;
    std::string _split;
    bool        _nearestDetect = false;
    std::string _aura;
    bool        _haveAura = false;
    bool        _requirePresent = true;
    bool        _includeCast = true;
    std::string _selfAura;
    bool        _haveSelfAura = false;
    bool        _selfRequirePresent = true;
    int32       _selfRemBelowMs = -1;
    int32       _selfRemAboveMs = -1;
    float       _hpBelow = 100.0f;
    float       _hpAbove = 0.0f;
    bool        _checkHpBelow = false;
    bool        _checkHpAbove = false;
    int         _attackable = -1;
    bool        _checkBossVictim = false;
    bool        _requireBossVictim = false;
    int32       _elapsedBelowMs = -1;
    int32       _elapsedAboveMs = -1;
    float       _mtThreatBelow = -1.0f;
};

// Shape "adds_near": fires while at least `count` living creatures matching `add`
// are within `range` yards of self or boss (proximity scan, threat-independent).
class JsonAddsNearTrigger : public Trigger, public Qualified
{
public:
    JsonAddsNearTrigger(PlayerbotAI* ai) : Trigger(ai, "json addsnear") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json addsnear::" + qualifier; }

private:
    std::vector<std::string> _addTokens;
    std::string _role;
    std::string _klass;
    std::string _boss;
    float       _range = 0.0f;
    uint32      _count = 1;
    bool        _ofBoss = false;
    float       _maxHpPct = 0.0f;
    float       _minHpPct = 0.0f;
};

// Shape "aggro_by": adds_near + victim filter (only counts adds currently attacking this bot).
class JsonAggroByTrigger : public Trigger, public Qualified
{
public:
    JsonAggroByTrigger(PlayerbotAI* ai) : Trigger(ai, "json aggroby") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json aggroby::" + qualifier; }

private:
    std::vector<std::string> _addTokens;
    std::string _role;
    std::string _klass;
    float       _range = 0.0f;
    uint32      _count = 1;
};

// Shape "is_alive": flicker-free threat-list check for alive/dead state of named creatures.
class JsonIsAliveTrigger : public Trigger, public Qualified
{
public:
    JsonIsAliveTrigger(PlayerbotAI* ai) : Trigger(ai, "json isalive") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json isalive::" + qualifier; }

private:
    std::vector<std::string> _tokens;
    std::string _role;
    bool        _present = true;
    bool        _matchAll = false;
};

// Shape "target_hp_ahead": cross-target HP compare for twin adds that must die together.
class JsonTargetHpAheadTrigger : public Trigger, public Qualified
{
public:
    JsonTargetHpAheadTrigger(PlayerbotAI* ai) : Trigger(ai, "json hpahead") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json hpahead::" + qualifier; }

private:
    std::vector<std::string> _otherTokens;
    bool _membersOnly = false;
    float _below = 100.0f;
    float _margin = 0.0f;
};

// Shape "target_victim": fires while the bot's current target (or active `boss`)
// is targeting a raid member of `role`, optionally gated on this bot's own `bot_role`.
class JsonTargetVictimTrigger : public Trigger, public Qualified
{
public:
    JsonTargetVictimTrigger(PlayerbotAI* ai) : Trigger(ai, "json targetvictim") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json targetvictim::" + qualifier; }

private:
    std::string _role;
    std::string _botRole;
    std::string _boss;
    int32       _elapsedAboveMs = -1;
};

// Shape "manual_engage": fires while `.rjson pull` is active, optionally gated by role, split, add, range.
bool JsonDutyHolder(Player* bot, std::string const& role, int post, int posts);

class JsonManualEngageTrigger : public Trigger, public Qualified
{
public:
    JsonManualEngageTrigger(PlayerbotAI* ai) : Trigger(ai, "json engage") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json engage::" + qualifier; }

private:
    std::string _role;
    std::string _split;
    std::string _add;
    float       _range = 0.0f;
};

// Shape "pre_cast_window": fires in the short window before a boss's periodic cast.
// Synchronized across all 25 bots via RaidCoordinator so there is zero per-bot drift.
class JsonPreCastWindowTrigger : public Trigger, public Qualified
{
public:
    JsonPreCastWindowTrigger(PlayerbotAI* ai) : Trigger(ai, "json precast") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json precast::" + qualifier; }

private:
    bool AnchorObserved(Unit* boss);

    std::string _boss;
    std::string _bossLower;
    std::string _spell;        // anchor spell, name or numeric id ("" = pure clock)
    std::string _clockKey;     // lowercased key in RaidCoordinator
    bool        _spellIsId = false;
    uint32      _spellId = 0;
    std::string _aura;         // optional required boss aura (phase gate)
    std::string _role;         // optional role filter
    std::string _klass;        // optional class filter
    uint32      _interval = 0;
    uint32      _firstAt = 0;
    uint32      _lead = 4000;
    uint32      _tail = 6000;
    float       _hpBelow = 100.0f;
    bool        _checkHpBelow = false;
};

// Shape "boss_hp": fires while boss health % is within [above, below].
// Qualifier: "boss=<name>|below=<pct>|above=<pct>|role=<csv>|class=<csv>|detect=<threat|nearest>".
class JsonBossHpTrigger : public Trigger, public Qualified
{
public:
    JsonBossHpTrigger(PlayerbotAI* ai) : Trigger(ai, "json bosshp") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json bosshp::" + qualifier; }

private:
    std::string _boss;
    std::string _bossLower;
    std::string _role;
    std::string _klass;
    float       _below = 100.0f;
    float       _above = 0.0f;
    bool        _nearestDetect = false;
};

// Shape "unit_aura": check aura (and optional minimum stacks) on boss, self,
// maintank, target, any_raid, or a named/entry creature.
// Qualifier: "unit=<...>|aura=<name-or-id>|present=<1|0>|stacks=<n>|cast=<1|0>|boss=<name>|role=<csv>|class=<csv>|detect=<threat|nearest>".
class JsonUnitAuraTrigger : public Trigger, public Qualified
{
public:
    JsonUnitAuraTrigger(PlayerbotAI* ai) : Trigger(ai, "json unitaura") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json unitaura::" + qualifier; }

private:
    bool UnitMatchesAura(Unit* u) const;

    std::string _unitSpec;
    std::string _boss;
    std::string _bossLower;
    std::string _aura;
    bool        _auraIsId = false;
    uint32      _auraId = 0;
    std::vector<uint32> _namedAuraIds;
    bool        _present = true;
    uint32      _minStacks = 1;
    std::string _split;
    bool        _includeCast = true;
    std::string _role;
    std::string _klass;
    bool        _nearestDetect = false;
};

// Shape "boss_cast": fires while boss is casting `spell` (name/id/csv) OR
// within `window_ms` after RaidCoordinator observed that cast start.
// Qualifier: "boss=<name>|spell=<csv>|window=<ms>|role=<csv>|class=<csv>|detect=<threat|nearest>".
class JsonBossCastTrigger : public Trigger, public Qualified
{
public:
    JsonBossCastTrigger(PlayerbotAI* ai) : Trigger(ai, "json bosscast") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json bosscast::" + qualifier; }

private:
    std::string _boss;
    std::string _bossLower;
    std::vector<std::string> _spellTokens;
    std::vector<std::string> _spellTokensLower;
    uint32      _windowMs = 0;
    std::string _role;
    std::string _klass;
    bool        _nearestDetect = false;
};

// Shape "tank_low_hp": check the main tank, any tank, or the acting tank itself.
// Qualifier: "hp=<pct>|which=<maintank|any_tank|self>|role=<csv>|class=<csv>".
class JsonTankLowHpTrigger : public Trigger, public Qualified
{
public:
    JsonTankLowHpTrigger(PlayerbotAI* ai) : Trigger(ai, "json tanklowhp") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json tanklowhp::" + qualifier; }

private:
    float       _hpPct = 60.0f;
    bool        _anyTank = false;
    bool        _self = false;
    std::string _role;
    std::string _klass;
};

// Shape "raid_low_hp": fires while at least `count` living raid members are <= hp_pct.
// Qualifier: "hp=<pct>|count=<n>|role=<csv>|class=<csv>".
class JsonRaidLowHpTrigger : public Trigger, public Qualified
{
public:
    JsonRaidLowHpTrigger(PlayerbotAI* ai) : Trigger(ai, "json raidlowhp") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json raidlowhp::" + qualifier; }

private:
    float       _hpPct = 70.0f;
    uint32      _count = 4;
    std::string _role;
    std::string _klass;
};

// Shape "add_alive": checks whether >= `min_count` living adds matching `add` exist
// (optionally within `max_dist` yards of boss), with `present=1` or `present=0`.
// Qualifier: "add=<csv>|present=<1|0>|count=<n>|maxdist=<f>|boss=<name>|role=<csv>|class=<csv>|detect=<nearest|threat>".
class JsonAddAliveTrigger : public Trigger, public Qualified
{
public:
    JsonAddAliveTrigger(PlayerbotAI* ai) : Trigger(ai, "json addalive") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json addalive::" + qualifier; }

private:
    std::vector<std::string> _addTokens;
    std::string _boss;
    std::string _role;
    std::string _klass;
    bool        _present = true;
    uint32      _minCount = 1;
    float       _maxDistToBoss = 0.0f;
    bool        _threatDetect = false;
    int         _victimFilter = -1; // -1 = any, 0 = not boss victim, 1 = is boss victim
};

// Shape "member_dead": fires while a matching raid member (maintank, any_tank, healer, any)
// is dead (not alive). Useful for Off-Tank emergency boss pickup and Druid Battle Rez (Rebirth).
// Qualifier: "which=<maintank|any_tank|healer|any>|role=<csv>|class=<csv>|boss=<name>|aura=<name>|has=<0|1>".
class JsonMemberDeadTrigger : public Trigger, public Qualified
{
public:
    JsonMemberDeadTrigger(PlayerbotAI* ai) : Trigger(ai, "json memberdead") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::string const getName() override { return "json memberdead::" + qualifier; }

private:
    std::string _which;
    std::string _role;
    std::string _klass;
    std::string _boss;
    std::string _bossAura;
    bool        _auraPresent = true;
};

// Internal scope wrapper (NOT authored directly — the loader wraps every rule's
// resolved trigger in this). Gates an inner trigger on its file's boss being the
// ACTIVE encounter for the bot, so one boss's rules never fire in another boss's room.
class JsonScopedTrigger : public Trigger, public Qualified
{
public:
    JsonScopedTrigger(PlayerbotAI* ai) : Trigger(ai, "json scoped") {}

    void Qualify(std::string const qual) override;
    bool IsActive() override;
    std::vector<NextAction> getHandlers() override;
    void Reset() override;
    Unit* GetTarget() override;
    Value<Unit*>* GetTargetValue() override;
    std::string const GetTargetName() override;
    std::string const getName() override { return "json scoped[" + _boss + "]::" + _innerName; }

private:
    Trigger* Inner();

    std::string _boss;
    std::string _innerName;
    Trigger*    _inner = nullptr;
    bool        _resolved = false;
};

#endif
