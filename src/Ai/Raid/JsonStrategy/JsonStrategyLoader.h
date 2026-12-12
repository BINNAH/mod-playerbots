/*
 * JSON-driven raid strategy — experimental, opt-in.
 *
 * In-memory rule set parsed from JSON files on disk. Holds rules already
 * resolved to engine-ready names: each trigger/action name is the exact string
 * the NamedObject factories expect, with any Level-2 parameters encoded in the
 * "::qualifier" suffix (see JsonStrategyActions / JsonStrategyTriggers).
 *
 * Single source of truth read by JsonRaidStrategy::InitTriggers. Touched only
 * on the world thread (bot AI updates + chat commands both run there), so no
 * locking is needed. Reload re-reads disk into this set, then the .rjson
 * command forces an engine re-init on active bots.
 */
#ifndef _PLAYERBOT_JSONSTRATEGYLOADER_H
#define _PLAYERBOT_JSONSTRATEGYLOADER_H

#include "Define.h"  // uint32
#include "ObjectGuid.h"

#include <map>
#include <set>
#include <string>
#include <vector>

// Session-scoped record of which bots are toggled into json-raid mode (`.rjson
// on`). Source of truth for json-raid EXCLUSIVITY: while a bot is in this set,
// `PlayerbotAI::ApplyInstanceStrategies` must NOT (re-)attach the C++ instance
// strategy on top of json-raid. The core re-runs ApplyInstanceStrategies on its
// own (worldport ACK, ResetStrategies), which would otherwise silently re-add
// e.g. "naxx" alongside json-raid — making it ambiguous which strategy actually
// runs the fight. Toggled by the `.rjson on`/`off` commands. In-memory only
// (cleared on worldserver restart — re-run `.rjson on` next session).
class RaidJsonMode
{
public:
    static RaidJsonMode& instance();

    void Set(ObjectGuid bot, bool on);
    void ClearOverride(ObjectGuid bot);
    bool IsActive(ObjectGuid bot) const;

    // Suppress ALL instance strategies (both C++ and json-raid) for a bot.
    // Used by headless simulator `mode=none` for pure baseline blind pulls.
    void SetSuppressed(ObjectGuid bot, bool on);
    bool IsSuppressed(ObjectGuid bot) const;

    // Lightweight per-pull trigger telemetry (world thread only; zero cost when off).
    void SetTelemetryEnabled(bool on) { _telemetryEnabled = on; }
    bool IsTelemetryEnabled() const { return _telemetryEnabled; }
    void ClearTelemetry() { _triggerHits.clear(); }
    void RecordTriggerHit(std::string const& boss, std::string const& triggerName);
    std::map<std::string, uint32> const& TriggerHits() const { return _triggerHits; }

    // Manual "call the pull" flag, set by `.rjson pull` and cleared by `.rjson
    // stop`/`off`. Read by the `manual_engage` trigger so tanks pre-position and
    // pull their assigned add ON COMMAND, instead of waiting for something to
    // wander into combat. In-memory, per bot (set for all of an owner's bots).
    //
    // `boss` is the BOSS-SCOPED pull (the creature the caller had targeted at
    // `.rjson pull`): manual_engage rules only fire for that boss's file, so a
    // pull called on boss A never arms boss B's pull rules when you later walk
    // into B's room without `.rjson stop`. Empty (no target / `.rjson off`) =
    // scoped by presence only (the per-file `json scoped` wrapper still gates it).
    void SetEngaged(ObjectGuid bot, bool on, std::string const& boss = "");
    bool IsEngaged(ObjectGuid bot) const;
    std::string EngagedBoss(ObjectGuid bot) const;

    // Monotonic counter incremented once per `.rjson pull` invocation. Per-bot
    // actions that carry STATE across the encounter (move_to_target's reached /
    // ever-reached latches, used for the Thaddius tank swap-recovery) compare
    // their last-seen value to detect a fresh pull and reset -- the IsEngaged
    // flag is idempotent and the bot's IsInCombat() flag is unreliable across
    // wipes, so neither alone signals "the user just called a new pull."
    void RecordPull() { ++_pullEpoch; }
    uint32 PullEpoch() const { return _pullEpoch; }

private:
    RaidJsonMode() = default;
    std::set<ObjectGuid> _bots;
    std::set<ObjectGuid> _explicitOff;
    std::set<ObjectGuid> _suppressed;
    std::map<ObjectGuid, std::string> _engaged;  // bot -> pull boss name ("" = any)
    uint32 _pullEpoch = 0;
    bool _telemetryEnabled = false;
    std::map<std::string, uint32> _triggerHits;  // "boss|trigger" -> active count
};

// One action under a trigger. `name` is the fully-resolved factory name
// (possibly "base::qualifier"); `priority` is the offset added to ACTION_RAID.
struct JsonResolvedAction
{
    std::string name;
    float priority = 1.0f;
};

// One trigger -> ordered list of actions, mirroring a C++ TriggerNode.
struct JsonResolvedRule
{
    std::string trigger;
    std::vector<JsonResolvedAction> actions;
};

// A data-driven multiplier: while `trigger` is active for a bot, the listed
// action names have their relevance zeroed. This is the JSON analog of a C++
// Strategy::InitMultipliers entry (e.g. HeiganDanceMultiplier suppressing
// "avoid aoe"); json-raid carries none otherwise. `trigger` is the resolved
// factory name; `names` are matched against each action's getName().
struct JsonResolvedSuppress
{
    std::string trigger;
    std::set<std::string> names;
    // Optional grace window: suppression activates only once `trigger` has been
    // continuously active for >= this many ms. 0 = no grace (existing behavior).
    // Use case: an opening-window-tolerant suppress -- e.g. Thaddius "no taunts
    // after the first 5s" allows the initial tank pickup, then disables in-fight
    // taunts so a paladin's 30/40-yard taunt can't steal a swap target across
    // platforms.
    uint32 minAgeMs = 0;
};

struct JsonBossComposition
{
    int tanks = -1;       // -1 = keep roster default
    int healers = -1;     // -1 = keep roster default
    // Optional per-bot or per-class spec overrides (lowercased name/class -> PremadeSpecName)
    std::map<std::string, std::string> flexSpecs;
};

class RaidJsonRuleSet
{
public:
    static RaidJsonRuleSet& instance();

    // One simulator per world. Its roster uses a separate snapshot so a pull
    // never narrows the live rules or changes the live strategy directory.
    static RaidJsonRuleSet& Simulation();
    static RaidJsonRuleSet& ForBot(ObjectGuid guid);
    void LoadSimulation(std::vector<ObjectGuid> const& roster, std::string const& dir, std::string const& boss);
    void ClearSimulation() { _simBots.clear(); }

    // Re-read every *.json under the resolved directory and rebuild the rule
    // set. Always replaces the previous set wholesale (even on partial errors,
    // valid files still load). Safe to call repeatedly (live reload).
    void Load();

    // Optional runtime directory override (e.g. for `.rsim start ... stratdir=...`
    // blind progression lab). Empty string reverts to `RaidJson.Dir` config.
    void SetDirOverride(std::string const& dir) { _dirOverride = dir; }
    std::string const& DirOverride() const { return _dirOverride; }

    std::vector<JsonResolvedRule> const& Rules() const { return _rules; }
    std::vector<JsonResolvedSuppress> const& SuppressRules() const { return _suppress; }

    JsonBossComposition const* GetBossComposition(std::string const& bossLower) const
    {
        auto it = _compositions.find(bossLower);
        return it != _compositions.end() ? &it->second : nullptr;
    }

    // The set of boss names that have a loaded strategy file (lowercased). Used by
    // `.rjson pull <boss>` to validate the requested boss and to list the choices
    // on a miss. A pull only activates rules whose file boss is in this set.
    bool HasBoss(std::string const& bossLower) const { return _bosses.count(bossLower) > 0; }
    std::set<std::string> const& KnownBosses() const { return _bosses; }

    // --- status / diagnostics (populated by Load) ---
    std::string const& SourceDir() const { return _sourceDir; }
    uint32 FileCount() const { return _fileCount; }
    uint32 RuleCount() const { return (uint32)_rules.size(); }
    std::vector<std::string> const& Errors() const { return _errors; }
    bool Loaded() const { return _loadedOnce; }

private:
    RaidJsonRuleSet() = default;

    void LoadRules(std::string const& bossFilter);
    std::string ResolveDir() const;

    std::set<ObjectGuid> _simBots;
    std::vector<JsonResolvedRule> _rules;
    std::vector<JsonResolvedSuppress> _suppress;
    std::map<std::string, JsonBossComposition> _compositions;
    std::set<std::string> _bosses;  // lowercased file boss names (pull targets)
    std::string _sourceDir;
    std::string _dirOverride;
    uint32 _fileCount = 0;
    std::vector<std::string> _errors;
    bool _loadedOnce = false;
};

#endif
