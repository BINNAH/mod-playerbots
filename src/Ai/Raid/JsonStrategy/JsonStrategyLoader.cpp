#include "JsonStrategyLoader.h"

#include "Config.h"
#include "Log.h"
#include "RaidTactics.h"
#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>

static std::string ToLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

namespace fs = std::filesystem;
using json = nlohmann::json;

RaidJsonRuleSet& RaidJsonRuleSet::instance()
{
    static RaidJsonRuleSet inst;
    return inst;
}

RaidJsonRuleSet& RaidJsonRuleSet::Simulation()
{
    static RaidJsonRuleSet simulation;
    return simulation;
}

RaidJsonRuleSet& RaidJsonRuleSet::ForBot(ObjectGuid guid)
{
    RaidJsonRuleSet& simulation = Simulation();
    return simulation._simBots.contains(guid) ? simulation : instance();
}

void RaidJsonRuleSet::LoadSimulation(std::vector<ObjectGuid> const& roster, std::string const& dir,
                                     std::string const& boss)
{
    SetDirOverride(dir);
    LoadRules(ToLower(boss));
    _simBots.clear();
    _simBots.insert(roster.begin(), roster.end());
}

RaidJsonMode& RaidJsonMode::instance()
{
    static RaidJsonMode inst;
    return inst;
}

void RaidJsonMode::Set(ObjectGuid bot, bool on)
{
    if (on)
    {
        _explicitOff.erase(bot);
        _bots.insert(bot);
    }
    else
    {
        _bots.erase(bot);
        _explicitOff.insert(bot);
    }
}

void RaidJsonMode::ClearOverride(ObjectGuid bot)
{
    _bots.erase(bot);
    _explicitOff.erase(bot);
}

bool RaidJsonMode::IsActive(ObjectGuid bot) const
{
    if (_explicitOff.find(bot) != _explicitOff.end())
        return false;
    if (_bots.find(bot) != _bots.end())
        return true;
    return sConfigMgr->GetOption<bool>("RaidJson.DefaultOn", false);
}

void RaidJsonMode::SetSuppressed(ObjectGuid bot, bool on)
{
    if (on)
        _suppressed.insert(bot);
    else
        _suppressed.erase(bot);
}

bool RaidJsonMode::IsSuppressed(ObjectGuid bot) const
{
    return _suppressed.find(bot) != _suppressed.end();
}

void RaidJsonMode::RecordTriggerHit(std::string const& boss, std::string const& triggerName)
{
    std::string key = boss.empty() ? triggerName : (boss + "|" + triggerName);
    ++_triggerHits[key];
}

void RaidJsonMode::SetEngaged(ObjectGuid bot, bool on, std::string const& boss)
{
    if (on)
        _engaged[bot] = boss;
    else
        _engaged.erase(bot);
}

bool RaidJsonMode::IsEngaged(ObjectGuid bot) const
{
    return _engaged.find(bot) != _engaged.end();
}

std::string RaidJsonMode::EngagedBoss(ObjectGuid bot) const
{
    auto it = _engaged.find(bot);
    return it != _engaged.end() ? it->second : std::string();
}

std::string RaidJsonRuleSet::ResolveDir() const
{
    if (!_dirOverride.empty())
    {
        std::string dir = _dirOverride;
        if (dir.back() != '/' && dir.back() != '\\')
            dir += '/';
        return dir;
    }

    // Resolved relative to the worldserver working directory (the `server/`
    // folder), matching the mod-ollama-chat RAG-path precedent. Override with
    // `RaidJson.Dir` in any loaded .conf.
    std::string dir = sConfigMgr->GetOption<std::string>("RaidJson.Dir", "raid_strategies/");
    if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
        dir += '/';
    return dir;
}

static std::string JsonListToCsv(json const& node)
{
    std::string out;
    auto append = [&out](json const& el)
    {
        if (!out.empty())
            out += ",";
        if (el.is_number_integer())
            out += std::to_string(el.get<int>());
        else if (el.is_string())
            out += el.get<std::string>();
    };
    if (node.is_array())
        for (auto const& el : node)
            append(el);
    else
        append(node);
    return out;
}

// Encode the orbit shape's tunables into the "::qualifier" the factory hands to
// JsonOrbitPointAction::Qualify. Fixed-precision so identical params always
// produce the same cache key.
static std::string OrbitQualifier(float x, float y, float radius, uint32 segments, bool clockwise,
                                  uint32 intervalMs)
{
    char buf[192];
    std::snprintf(buf, sizeof(buf), "%.4f,%.4f,%.4f,%u,%d,%u", x, y, radius, segments, clockwise ? 1 : 0,
                  intervalMs);
    return std::string(buf);
}

// Resolve a trigger JSON object ({"name":..} or {"shape":..,..}) into the
// engine-ready factory name. Shared by rule triggers and suppress-rule triggers.
// On error, appends to `errors` and returns false (caller skips the entry).
static bool ResolveTrigger(json const& t, std::string const& fileBoss,
                           std::string const& fname, std::vector<std::string>& errors,
                           std::string& out)
{
    if (t.contains("name"))
    {
        out = t["name"].get<std::string>();
        return true;
    }
    if (!t.contains("shape"))
    {
        errors.push_back(fname + ": trigger needs 'name' or 'shape'");
        return false;
    }

    std::string shape = t["shape"].get<std::string>();
    if (shape == "encounter_active")
    {
        std::string boss = t.value("boss", fileBoss);
        if (boss.empty())
        {
            errors.push_back(fname + ": encounter_active needs a 'boss' (rule or file level)");
            return false;
        }
        std::string q = "boss=" + boss;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        // detect: how to locate the boss. "threat" (default) = find-target /
        // threat list; "nearest" = a proximity scan that works threat-independently
        // (for kiters / off-tanks who never threaten the boss).
        std::string detect = t.value("detect", std::string());
        if (!detect.empty())
        {
            if (detect != "threat" && detect != "nearest")
            {
                errors.push_back(fname + ": encounter_active 'detect' must be 'threat' or 'nearest'");
                return false;
            }
            q += "|detect=" + detect;
        }
        std::string aura = t.value("boss_aura", std::string());
        if (!aura.empty())
        {
            bool present = t.value("aura_present", true);
            bool includeCast = t.value("include_cast", true);
            q += "|aura=" + aura + "|has=" + (present ? "1" : "0") + "|cast=" + (includeCast ? "1" : "0");
        }
        // Self-aura phase gate: an aura on the BOT (e.g. "mutating injection" or "necrotic aura").
        // Optional duration bounds (ms) allow exact zero-drift pre-casting right as an aura expires.
        std::string selfAura = t.value("self_aura", std::string());
        if (!selfAura.empty())
        {
            bool selfPresent = t.value("self_aura_present", true);
            q += "|self=" + selfAura + "|selfhas=" + (selfPresent ? "1" : "0");
            if (t.contains("self_aura_remaining_below_ms"))
                q += "|selfrembelow=" + std::to_string(t["self_aura_remaining_below_ms"].get<int>());
            if (t.contains("self_aura_remaining_above_ms"))
                q += "|selfremabove=" + std::to_string(t["self_aura_remaining_above_ms"].get<int>());
        }
        std::string split = t.value("split", std::string());
        if (!split.empty())
            q += "|split=" + split;
        if (t.contains("boss_hp_below"))
        {
            char hb[32];
            std::snprintf(hb, sizeof(hb), "|hpbelow=%.2f", t["boss_hp_below"].get<float>());
            q += hb;
        }
        if (t.contains("boss_hp_above"))
        {
            char ha[32];
            std::snprintf(ha, sizeof(ha), "|hpabove=%.2f", t["boss_hp_above"].get<float>());
            q += ha;
        }
        if (t.contains("attackable"))
            q += t.at("attackable").get<bool>() ? "|attackable=1" : "|attackable=0";
        if (t.contains("boss_victim"))
            q += std::string("|victim=") + (t["boss_victim"].get<bool>() ? "1" : "0");
        if (t.contains("encounter_elapsed_below_ms"))
            q += "|elbelow=" + std::to_string(t["encounter_elapsed_below_ms"].get<int>());
        if (t.contains("encounter_elapsed_above_ms"))
            q += "|elabove=" + std::to_string(t["encounter_elapsed_above_ms"].get<int>());
        if (t.contains("mt_threat_below"))
        {
            char tb[32];
            std::snprintf(tb, sizeof(tb), "|mtthreat=%.1f", t["mt_threat_below"].get<float>());
            q += tb;
        }
        out = "json encounter::" + q;
        return true;
    }
    if (shape == "pre_cast_window")
    {
        std::string boss = t.value("boss", fileBoss);
        if (boss.empty())
        {
            errors.push_back(fname + ": pre_cast_window needs a 'boss' (rule or file level)");
            return false;
        }
        uint32 interval = t.value("interval", 0u);
        if (interval == 0)
        {
            errors.push_back(fname + ": pre_cast_window needs a non-zero 'interval' (ms)");
            return false;
        }
        // Anchor spell is optional and may be a name or a numeric id.
        std::string spell;
        if (t.contains("spell"))
            spell = t["spell"].is_number_integer()
                        ? std::to_string(t["spell"].get<int>())
                        : t["spell"].get<std::string>();
        uint32 firstAt = t.value("first_at", interval);
        uint32 lead = t.value("lead", 4000u);
        uint32 tail = t.value("tail", 6000u);
        std::string q = "boss=" + boss;
        if (!spell.empty())
            q += "|spell=" + spell;
        q += "|interval=" + std::to_string(interval);
        q += "|first=" + std::to_string(firstAt);
        q += "|lead=" + std::to_string(lead);
        q += "|tail=" + std::to_string(tail);
        std::string aura = t.value("require_aura", std::string());
        if (!aura.empty())
            q += "|aura=" + aura;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        if (t.contains("boss_hp_below"))
        {
            char hb[32];
            std::snprintf(hb, sizeof(hb), "|hpbelow=%.2f", t["boss_hp_below"].get<float>());
            q += hb;
        }
        out = "json precast::" + q;
        return true;
    }
    if (shape == "adds_near")
    {
        // add: a creature name, an entry id, or an array mixing both. An array is
        // joined with commas here; the trigger counts a unit matching ANY token
        // (the union -- e.g. ["stalagg","feugen"] = "either Thaddius add alive").
        std::string add;
        auto appendAdd = [&add](json const& el)
        {
            if (!add.empty())
                add += ",";
            add += el.is_number_integer() ? std::to_string(el.get<int>())
                                          : el.get<std::string>();
        };
        if (t.contains("add"))
        {
            if (t["add"].is_array())
                for (auto const& el : t["add"])
                    appendAdd(el);
            else
                appendAdd(t["add"]);
        }
        if (add.empty())
        {
            errors.push_back(fname + ": adds_near needs an 'add' (name or entry id)");
            return false;
        }
        float range = t.value("range", 0.0f);
        uint32 count = t.value("count", 1u);
        std::string of = t.value("of", std::string("self"));
        if (of != "self" && of != "boss")
        {
            errors.push_back(fname + ": adds_near 'of' must be 'self' or 'boss'");
            return false;
        }
        char rbuf[32];
        std::snprintf(rbuf, sizeof(rbuf), "%.4f", range);
        std::string q = "add=" + add + "|range=" + rbuf + "|count=" + std::to_string(count) + "|of=" + of;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        if (of == "boss")
        {
            std::string boss = t.value("boss", fileBoss);
            if (boss.empty())
            {
                errors.push_back(fname + ": adds_near of=boss needs a 'boss' (rule or file level)");
                return false;
            }
            q += "|boss=" + boss;
        }
        float maxHp = t.value("max_hp_pct", 0.0f);
        float minHp = t.value("min_hp_pct", 0.0f);
        if (maxHp > 0.0f)
        {
            char hbuf[32];
            std::snprintf(hbuf, sizeof(hbuf), "|maxhp=%.4f", maxHp);
            q += hbuf;
        }
        if (minHp > 0.0f)
        {
            char hbuf[32];
            std::snprintf(hbuf, sizeof(hbuf), "|minhp=%.4f", minHp);
            q += hbuf;
        }
        out = "json addsnear::" + q;
        return true;
    }
    if (shape == "aggro_by")
    {
        // add: a creature name, an entry id, or an array mixing both (union --
        // a unit matching ANY token, and currently on the bot, counts). Same
        // encoding as adds_near, minus 'of' (always measured from the bot).
        std::string add;
        auto appendAdd = [&add](json const& el)
        {
            if (!add.empty())
                add += ",";
            add += el.is_number_integer() ? std::to_string(el.get<int>())
                                          : el.get<std::string>();
        };
        if (t.contains("add"))
        {
            if (t["add"].is_array())
                for (auto const& el : t["add"])
                    appendAdd(el);
            else
                appendAdd(t["add"]);
        }
        if (add.empty())
        {
            errors.push_back(fname + ": aggro_by needs an 'add' (name or entry id)");
            return false;
        }
        float range = t.value("range", 0.0f);
        uint32 count = t.value("count", 1u);
        char rbuf[32];
        std::snprintf(rbuf, sizeof(rbuf), "%.4f", range);
        std::string q = "add=" + add + "|range=" + rbuf + "|count=" + std::to_string(count);
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        out = "json aggroby::" + q;
        return true;
    }
    if (shape == "target_hp_ahead")
    {
        // others: a creature name ("feugen"), an entry id, or an array mixing
        // both — the adds to compare the bot's current target against. Required.
        std::string others;
        auto appendToken = [&others](json const& el)
        {
            if (!others.empty())
                others += ",";
            others += el.is_number_integer() ? std::to_string(el.get<int>())
                                              : el.get<std::string>();
        };
        if (t.contains("others"))
        {
            if (t["others"].is_array())
                for (auto const& el : t["others"])
                    appendToken(el);
            else
                appendToken(t["others"]);
        }
        if (others.empty())
        {
            errors.push_back(fname + ": target_hp_ahead needs 'others' (name/entry or array)");
            return false;
        }
        char buf[32];
        std::string q = "others=" + others;
        std::snprintf(buf, sizeof(buf), "%.4f", t.value("margin", 0.0f));
        q += std::string("|margin=") + buf;
        std::snprintf(buf, sizeof(buf), "%.4f", t.value("below", 100.0f));
        q += std::string("|below=") + buf;
        if (t.value("members_only", false))
            q += "|members=1";
        out = "json hpahead::" + q;
        return true;
    }
    if (shape == "target_victim")
    {
        // role: the victim role to match (default "tank"). Optional bot_role gates
        // which bot fires the trigger (e.g. bot_role="maintank" + role="dps,healer"
        // for universal DPS-aggro emergency taunt!). Optional boss checks the active boss.
        std::string role = t.value("role", std::string("tank"));
        std::string botRole = t.value("bot_role", std::string());
        std::string boss = t.value("boss", std::string());
        out = "json targetvictim::role=" + role;
        if (!botRole.empty())
            out += "|botrole=" + botRole;
        if (!boss.empty())
            out += "|boss=" + boss;
        if (t.contains("encounter_elapsed_above_ms"))
            out += "|elabove=" + std::to_string(t["encounter_elapsed_above_ms"].get<int>());
        return true;
    }
    if (shape == "manual_engage")
    {
        // Both optional: `add` (name/entry) gates on that add being alive nearby
        // so the rule stops once it dies; `role` assigns MT vs OT to their adds.
        std::string q;
        std::string add;
        if (t.contains("add"))
            add = t["add"].is_number_integer() ? std::to_string(t["add"].get<int>())
                                               : t["add"].get<std::string>();
        if (!add.empty())
            q += "add=" + add;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += (q.empty() ? "" : "|") + std::string("role=") + role;
        float range = t.value("range", 0.0f);
        if (range > 0.0f)
        {
            char rbuf[48];
            std::snprintf(rbuf, sizeof(rbuf), "%srange=%.4f", q.empty() ? "" : "|", range);
            q += rbuf;
        }
        // Optional "i/n": split the bots matching `role` into n groups and fire only
        // for the i-th -- sends one role to two adds (e.g. healers half-left/half-right).
        std::string split = t.value("split", std::string());
        if (!split.empty())
            q += (q.empty() ? "" : "|") + std::string("split=") + split;
        out = "json engage::" + q;
        return true;
    }
    if (shape == "is_alive")
    {
        // targets: creature name(s), matched by NAME against the bot's threat list
        // ("find target", threat-based -- no LOS, no range, never flickers). An
        // array is joined with commas. This is the flicker-free phase gate that
        // adds_near (sight+LOS proximity) is NOT. Entry ids aren't supported (find
        // target matches names) -- use a name.
        std::string targets;
        auto appendTarget = [&targets](json const& el)
        {
            if (!targets.empty())
                targets += ",";
            targets += el.is_number_integer() ? std::to_string(el.get<int>())
                                              : el.get<std::string>();
        };
        if (t.contains("targets"))
        {
            if (t["targets"].is_array())
                for (auto const& el : t["targets"])
                    appendTarget(el);
            else
                appendTarget(t["targets"]);
        }
        if (targets.empty())
        {
            errors.push_back(fname + ": is_alive needs 'targets' (name or array of names)");
            return false;
        }
        bool present = t.value("present", true);
        std::string match = t.value("match", std::string("any"));
        if (match != "any" && match != "all")
        {
            errors.push_back(fname + ": is_alive 'match' must be 'any' or 'all'");
            return false;
        }
        std::string q = "targets=" + targets + "|present=" + (present ? "1" : "0") + "|match=" + match;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        out = "json isalive::" + q;
        return true;
    }
    if (shape == "boss_hp")
    {
        std::string boss = t.value("boss", fileBoss);
        if (boss.empty())
        {
            errors.push_back(fname + ": boss_hp needs a 'boss' (rule or file level)");
            return false;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "|below=%.2f|above=%.2f",
                      t.value("below", 100.0f), t.value("above", 0.0f));
        std::string q = "boss=" + boss + buf;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        std::string detect = t.value("detect", std::string());
        if (!detect.empty())
            q += "|detect=" + detect;
        out = "json bosshp::" + q;
        return true;
    }
    if (shape == "unit_aura")
    {
        std::string aura;
        if (t.contains("aura"))
            aura = t["aura"].is_number_integer() ? std::to_string(t["aura"].get<int>())
                                                 : t["aura"].get<std::string>();
        if (aura.empty())
        {
            errors.push_back(fname + ": unit_aura needs 'aura' (spell name or id)");
            return false;
        }
        std::string unit = t.value("unit", std::string("boss"));
        std::string boss = t.value("boss", fileBoss);
        bool present = t.value("present", true);
        uint32 stacks = t.value("min_stacks", t.value("stacks", 1u));
        bool includeCast = t.value("include_cast", true);
        std::string q = "unit=" + unit + "|aura=" + aura +
                        "|present=" + (present ? "1" : "0") +
                        "|stacks=" + std::to_string(stacks) +
                        "|cast=" + (includeCast ? "1" : "0");
        if (!boss.empty())
            q += "|boss=" + boss;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        std::string detect = t.value("detect", std::string());
        if (!detect.empty())
            q += "|detect=" + detect;
        std::string split = t.value("split", std::string());
        if (!split.empty())
            q += "|split=" + split;

        out = "json unitaura::" + q;
        return true;
    }
    if (shape == "boss_cast")
    {
        std::string boss = t.value("boss", fileBoss);
        if (boss.empty())
        {
            errors.push_back(fname + ": boss_cast needs a 'boss' (rule or file level)");
            return false;
        }
        std::string spell = t.contains("spell") ? JsonListToCsv(t["spell"]) : "";
        if (spell.empty())
        {
            errors.push_back(fname + ": boss_cast needs 'spell' (name, id, or array)");
            return false;
        }
        uint32 windowMs = t.value("window_ms", 0u);
        std::string q = "boss=" + boss + "|spell=" + spell + "|window=" + std::to_string(windowMs);
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        std::string detect = t.value("detect", std::string());
        if (!detect.empty())
            q += "|detect=" + detect;
        out = "json bosscast::" + q;
        return true;
    }
    if (shape == "tank_low_hp")
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "hp=%.2f", t.value("hp_pct", 60.0f));
        std::string q = std::string(buf) + "|which=" + t.value("which", std::string("maintank"));
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        out = "json tanklowhp::" + q;
        return true;
    }
    if (shape == "raid_low_hp")
    {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "hp=%.2f|count=%u", t.value("hp_pct", 70.0f), t.value("count", 4u));
        std::string q = buf;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        out = "json raidlowhp::" + q;
        return true;
    }
    if (shape == "add_alive")
    {
        std::string add = t.contains("add") ? JsonListToCsv(t["add"]) : "";
        if (add.empty())
        {
            errors.push_back(fname + ": add_alive needs 'add' (name, entry, or array)");
            return false;
        }
        bool present = t.value("present", true);
        uint32 minCount = t.value("min_count", t.value("count", 1u));
        float maxDist = t.value("max_distance_to_boss", 0.0f);
        std::string boss = t.value("boss", fileBoss);
        std::string detect = t.value("detect", std::string("nearest"));
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f", maxDist);
        std::string q = "add=" + add + "|present=" + (present ? "1" : "0") +
                        "|count=" + std::to_string(minCount) + "|maxdist=" + buf + "|detect=" + detect;
        if (!boss.empty())
            q += "|boss=" + boss;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        if (t.contains("boss_victim"))
            q += t["boss_victim"].get<bool>() ? "|victim=1" : "|victim=0";
        out = "json addalive::" + q;
        return true;
    }
    if (shape == "member_dead")
    {
        std::string which = t.value("which", std::string("maintank"));
        std::string q = "which=" + which;
        std::string role = t.value("role", std::string());
        if (!role.empty())
            q += "|role=" + role;
        std::string klass = t.value("class", std::string());
        if (!klass.empty())
            q += "|class=" + klass;
        std::string boss = t.value("boss", fileBoss);
        if (!boss.empty())
            q += "|boss=" + boss;
        std::string bossAura = t.value("boss_aura", std::string());
        if (!bossAura.empty())
        {
            bool has = t.value("aura_present", true);
            q += "|aura=" + bossAura + "|has=" + (has ? "1" : "0");
        }
        out = "json memberdead::" + q;
        return true;
    }

    errors.push_back(fname + ": unknown trigger shape '" + shape + "'");
    return false;
}

void RaidJsonRuleSet::Load()
{
    LoadRules({});
}

void RaidJsonRuleSet::LoadRules(std::string const& bossFilter)
{
    std::vector<JsonResolvedRule> rules;
    std::vector<JsonResolvedSuppress> suppress;
    std::map<std::string, JsonBossComposition> compositions;
    std::set<std::string> bosses;
    std::vector<std::string> errors;
    uint32 fileCount = 0;

    std::string dir = ResolveDir();
    if (!fs::exists(dir))
    {
        // Convenience fallback so a first run finds files dropped next to the
        // module's data dir layout.
        std::string fallback = "data/raid_strategies/";
        if (fs::exists(fallback))
            dir = fallback;
    }
    _sourceDir = fs::absolute(fs::path(dir)).string();

    if (!fs::exists(dir))
    {
        errors.push_back("directory not found: " + _sourceDir);
        LOG_ERROR("server.loading", "[RaidJson] directory not found: {}", _sourceDir);
        _rules = std::move(rules);
        _suppress.clear();
        _compositions.clear();
        _bosses.clear();
        _errors = std::move(errors);
        _fileCount = 0;
        _loadedOnce = true;
        return;
    }

    for (auto const& entry : fs::directory_iterator(dir))
    {
        if (!entry.is_regular_file())
            continue;
        if (entry.path().extension() != ".json")
            continue;

        std::string fname = entry.path().filename().string();

        std::ifstream in(entry.path());
        if (!in)
        {
            errors.push_back(fname + ": cannot open");
            continue;
        }

        json j;
        try
        {
            in >> j;
        }
        catch (std::exception const& e)
        {
            errors.push_back(fname + ": parse error: " + e.what());
            LOG_ERROR("server.loading", "[RaidJson] {}: parse error: {}", fname, e.what());
            continue;
        }

        std::string fileBoss = j.value("boss", std::string());
        if (!bossFilter.empty() && !fileBoss.empty() && fileBoss != "*" && ToLower(fileBoss) != bossFilter)
            continue;

        try
        {
            RaidTactics::Expand(j);
        }
        catch (std::exception const& e)
        {
            errors.push_back(fname + ": " + e.what());
            LOG_ERROR("playerbots", "[RaidJson] {}: {}", fname, e.what());
            continue;
        }

        ++fileCount;
        if (!fileBoss.empty() && fileBoss != "*")
            bosses.insert(ToLower(fileBoss));  // a `.rjson pull <boss>` target

        // Optional raid composition flex block:
        // "composition": { "tanks": 1, "healers": 5, "flex_spec": { "gheed": "unholy pve" } }
        if (!fileBoss.empty() && fileBoss != "*" && j.contains("composition") && j["composition"].is_object())
        {
            auto const& compJson = j["composition"];
            JsonBossComposition comp;
            if (compJson.contains("tanks") && compJson["tanks"].is_number_integer())
                comp.tanks = compJson["tanks"].get<int>();
            if (compJson.contains("healers") && compJson["healers"].is_number_integer())
                comp.healers = compJson["healers"].get<int>();
            if (compJson.contains("flex_spec") && compJson["flex_spec"].is_object())
            {
                for (auto it = compJson["flex_spec"].begin(); it != compJson["flex_spec"].end(); ++it)
                    if (it.value().is_string())
                        comp.flexSpecs[ToLower(it.key())] = it.value().get<std::string>();
            }
            compositions[ToLower(fileBoss)] = std::move(comp);
        }

        // Part A — per-file boss scope. Wrap a resolved trigger name so it only
        // fires while this file's boss is the ACTIVE encounter for the bot (see
        // JsonScopedTrigger). This is what stops one boss's rules -- especially
        // boss-agnostic ones like manual_engage (`.rjson pull`) and Level-1 named
        // gates ("has attackers") -- from firing in another boss's room. The
        // \x1f (unit separator) splits <boss> from the inner name, which itself
        // contains '|' '=' '::' and so can't share their delimiters. Files with
        // no `boss` stay unwrapped (can't be scoped).
        auto wrapScope = [&fileBoss](std::string const& inner) -> std::string
        {
            if (fileBoss.empty())
                return inner;
            return "json scoped::" + fileBoss + '\x1f' + inner;
        };

        if (!j.contains("rules") || !j["rules"].is_array())
        {
            errors.push_back(fname + ": missing 'rules' array");
            continue;
        }

        for (auto const& ruleJson : j["rules"])
        {
            JsonResolvedRule rule;

            // ---- trigger ----
            if (!ruleJson.contains("trigger"))
            {
                errors.push_back(fname + ": rule without 'trigger'");
                continue;
            }
            if (!ResolveTrigger(ruleJson["trigger"], fileBoss, fname, errors, rule.trigger))
                continue;
            rule.trigger = wrapScope(rule.trigger);

            // ---- actions ----
            if (!ruleJson.contains("actions") || !ruleJson["actions"].is_array())
            {
                errors.push_back(fname + ": rule without 'actions' array");
                continue;
            }

            for (auto const& a : ruleJson["actions"])
            {
                JsonResolvedAction act;
                act.priority = a.value("priority", 1.0f);

                if (a.contains("name"))
                {
                    act.name = a["name"].get<std::string>();
                }
                else if (a.contains("shape"))
                {
                    std::string shape = a["shape"].get<std::string>();
                    json const& p = a.value("params", json::object());
                    if (shape == "orbit_point")
                    {
                        float x = p.value("x", 0.0f);
                        float y = p.value("y", 0.0f);
                        float radius = p.value("radius", 40.0f);
                        uint32 segments = p.value("segments", 16u);
                        bool clockwise = p.value("clockwise", true);
                        // Optional: 0/absent = continuous orbit; >0 = step one
                        // waypoint per `interval` ms (cadence-paced kite).
                        uint32 interval = p.value("interval", 0u);
                        if (segments == 0)
                            segments = 16u;
                        act.name = "json orbit::" + OrbitQualifier(x, y, radius, segments, clockwise, interval);
                        if (p.contains("kite"))
                        {
                            std::string const targets = JsonListToCsv(p["kite"]);
                            if (targets.empty() || targets.find('|') != std::string::npos || interval != 0 ||
                                !p.contains("x") || !p.contains("y") || radius <= 0.0f ||
                                (p.contains("clearance") && !p["clearance"].is_number()) ||
                                (p.contains("max_deviation") && !p["max_deviation"].is_number()))
                            {
                                errors.push_back(fname +
                                                 ": kite requires target(s) and a continuous orbit with a center");
                                continue;
                            }

                            float const clearance = p.value("clearance", 8.0f);
                            float const deviation = p.value("max_deviation", std::min(5.0f, radius * 0.3f));
                            if (clearance <= 0.0f || deviation <= 0.0f || deviation >= radius)
                            {
                                errors.push_back(fname + ": kite needs clearance > 0 and 0 < max_deviation < radius");
                                continue;
                            }

                            act.name += "|kite=" + targets + "|clearance=" + std::to_string(clearance) +
                                        "|deviation=" + std::to_string(deviation);
                        }
                        else if (p.contains("clearance") || p.contains("max_deviation"))
                        {
                            errors.push_back(fname + ": orbit_point clearance and max_deviation require kite");
                            continue;
                        }
                    }
                    else if (shape == "relay")
                    {
                        try
                        {
                            RaidTactics::ValidateRelay(p);
                        }
                        catch (std::exception const& e)
                        {
                            errors.push_back(fname + ": relay " + e.what());
                            continue;
                        }
                        act.name =
                            "json relay::targets=" + JsonListToCsv(p["targets"]) + "|stacks=" + p["stacks"].dump();
                        if (p.contains("stations"))
                        {
                            auto const& points = p["stations"];
                            act.name += "|stations=" + points[0][0].dump() + "," + points[0][1].dump() + "," +
                                        points[1][0].dump() + "," + points[1][1].dump() + "," + p["z"].dump();
                        }
                        act.name += "|lease=1";
                    }
                    else if (shape == "stack_point")
                    {
                        float x = p.value("x", 0.0f);
                        float y = p.value("y", 0.0f);
                        float radius = p.value("radius", 5.0f);
                        bool hold = p.value("hold", false);
                        char buf[128];
                        // Optional z: an elevated anchor height (e.g. Thaddius's add
                        // platforms) -> a 3D move so the bot climbs instead of
                        // yielding on the floor below. Omitted = ground stack (the
                        // 4-field qualifier stays byte-stable with existing files).
                        if (p.contains("z"))
                            std::snprintf(buf, sizeof(buf), "%.4f,%.4f,%.4f,%d,%.4f", x, y, radius,
                                          hold ? 1 : 0, p.value("z", 0.0f));
                        else
                            std::snprintf(buf, sizeof(buf), "%.4f,%.4f,%.4f,%d", x, y, radius, hold ? 1 : 0);
                        act.name = std::string("json stack::") + buf;
                        if (p.contains("clockwise_around"))
                        {
                            auto const& pivot = p.at("clockwise_around");
                            if (!p.contains("z") || !pivot.is_array() || pivot.size() != 2 ||
                                !pivot[0].is_number() || !pivot[1].is_number())
                            {
                                errors.push_back(fname + ": clockwise_around needs [x,y] and explicit z");
                                continue;
                            }

                            act.name += "|pivot=" + std::to_string(pivot[0].get<float>()) + "," +
                                        std::to_string(pivot[1].get<float>());
                        }
                        if (p.value("defend", false))
                        {
                            int post = p.value("post", 0);
                            int posts = p.value("posts", 0);
                            auto const& trigger = ruleJson["trigger"];
                            std::string role = trigger.value("role", "");
                            if (hold || radius <= 0 || post < 0 || posts < post || posts > 40 ||
                                ((post || posts) &&
                                 (!post || role.empty() || trigger.contains("split") || trigger.contains("class") ||
                                  trigger.value("shape", "") != "manual_engage")))
                            {
                                errors.push_back(fname + ": defend needs a positive radius, no hold and valid posts");
                                continue;
                            }

                            if (post)
                                act.name += "|post=" + std::to_string(post) + "|posts=" + std::to_string(posts) +
                                            "|roster=" + role;

                            if (p.contains("handoff"))
                            {
                                auto const& point = p.at("handoff");
                                if (!p.contains("z") || !point.is_array() || point.size() != 3 ||
                                    !std::all_of(point.begin(), point.end(),
                                                 [](auto const& n) { return n.is_number(); }))
                                {
                                    errors.push_back(fname + ": handoff needs z and an alternate [x,y,z]");
                                    continue;
                                }

                                act.name += "|peer=" + std::to_string(point[0].get<float>()) + "," +
                                            std::to_string(point[1].get<float>()) + "," +
                                            std::to_string(point[2].get<float>());
                            }
                            if (p.value("local_tank", false))
                                act.name += "|local=1";

                            act.name += "|defend=1|lease=1";
                        }
                        else if (p.contains("post") || p.contains("posts") || p.contains("handoff") ||
                                 p.contains("local_tank"))
                        {
                            errors.push_back(fname + ": post and handoff require defend");
                            continue;
                        }
                    }
                    else if (shape == "spread")
                    {
                        float radius = p.value("radius", 8.0f);
                        uint32 minInterval = p.value("min_interval", 3000u);
                        char buf[64];
                        std::snprintf(buf, sizeof(buf), "%.4f,%u", radius, minInterval);
                        act.name = std::string("json spread::") + buf;
                    }
                    else if (shape == "attack")
                    {
                        // params.targets: a name ("crypt guard"), an entry id
                        // (16486), or an array mixing both. Omit for a pure
                        // "attack the boss" rule.
                        std::string targets;
                        auto appendToken = [&targets](json const& el)
                        {
                            if (!targets.empty())
                                targets += ",";
                            targets += el.is_number_integer() ? std::to_string(el.get<int>())
                                                              : el.get<std::string>();
                        };
                        if (p.contains("targets"))
                        {
                            if (p["targets"].is_array())
                                for (auto const& el : p["targets"])
                                    appendToken(el);
                            else
                                appendToken(p["targets"]);
                        }
                        std::string boss = p.value("boss", fileBoss);
                        if (targets.empty() && boss.empty())
                        {
                            errors.push_back(fname + ": attack needs params.targets and/or a boss");
                            continue;
                        }
                        // detect: where to look. "threat" = the attacker/threat
                        // list (default); "nearest" = a nearby-NPC scan that sees
                        // off-threat objects.
                        std::string detect = p.value("detect", std::string("threat"));
                        if (detect != "threat" && detect != "nearest")
                        {
                            errors.push_back(fname + ": attack params.detect must be 'threat' or 'nearest'");
                            continue;
                        }
                        // select: which match to pick. Defaults to match the
                        // detection mode (nearest-scan -> nearest, threat -> lowest_hp).
                        std::string select = p.value("select",
                            std::string(detect == "nearest" ? "nearest" : "lowest_hp"));
                        if (select != "lowest_hp" && select != "nearest")
                        {
                            errors.push_back(fname + ": attack params.select must be 'lowest_hp' or 'nearest'");
                            continue;
                        }
                        std::string q = "targets=" + targets + "|boss=" + boss +
                                        "|detect=" + detect + "|select=" + select;
                        // Optional candidate filters (omitted when 0 so existing
                        // qualifiers stay byte-stable): only adds at/below a HP%
                        // and/or within a range. "Burst the 5% Decimate chow in
                        // range, else fall back to the boss" becomes pure data.
                        float maxHp = p.value("max_hp_pct", 0.0f);
                        float maxRange = p.value("max_range", 0.0f);
                        char fbuf[48];
                        if (maxHp > 0.0f)
                        {
                            std::snprintf(fbuf, sizeof(fbuf), "|maxhp=%.4f", maxHp);
                            q += fbuf;
                        }
                        if (maxRange > 0.0f)
                        {
                            std::snprintf(fbuf, sizeof(fbuf), "|maxrange=%.4f", maxRange);
                            q += fbuf;
                        }
                        // sticky: default true keeps the bot on its current match to
                        // avoid caster nuke-cancel thrash; sticky:false re-picks the
                        // best every tick (a tank swapping to the now-nearest add
                        // after Magnetic Pull). Appended only when false (byte-stable).
                        if (!p.value("sticky", true))
                            q += "|sticky=0";
                        if (p.contains("exclude"))
                        {
                            std::string ex = JsonListToCsv(p["exclude"]);
                            if (!ex.empty())
                                q += "|exclude=" + ex;
                        }
                        if (p.value("own", false))
                            q += "|own=1|lease=1";
                        act.name = "json attackpick::" + q;
                    }
                    else if (shape == "move_to_target")
                    {
                        // params.target: a name ("stalagg"), an entry id, or an
                        // array. The nearest live match is approached; falls back
                        // to `boss` when none are alive.
                        auto buildSet = [](json const& node) -> std::string
                        {
                            std::string out;
                            auto appendToken = [&out](json const& el)
                            {
                                if (!out.empty())
                                    out += ",";
                                out += el.is_number_integer() ? std::to_string(el.get<int>())
                                                              : el.get<std::string>();
                            };
                            if (node.is_array())
                                for (auto const& el : node)
                                    appendToken(el);
                            else
                                appendToken(node);
                            return out;
                        };
                        std::string targets = p.contains("target") ? buildSet(p["target"]) : "";
                        // Optional swap-recovery set: after the bot first reaches its add,
                        // it re-paths to the NEAREST of `then` (Thaddius tank Magnetic-Pull
                        // swap). Empty = latch stays permanent in combat (old behavior).
                        std::string thenSet = p.contains("then") ? buildSet(p["then"]) : "";
                        std::string boss = p.value("boss", fileBoss);
                        if (targets.empty() && boss.empty())
                        {
                            errors.push_back(fname + ": move_to_target needs params.target and/or a boss");
                            continue;
                        }
                        // detect DEFAULTS to nearest here (a proximity scan), unlike
                        // attack -- the point is to path to something the bot does
                        // not threaten yet (the `.rjson pull`).
                        std::string detect = p.value("detect", std::string("nearest"));
                        if (detect != "threat" && detect != "nearest")
                        {
                            errors.push_back(fname + ": move_to_target params.detect must be 'threat' or 'nearest'");
                            continue;
                        }
                        float distance = p.value("distance", 0.0f);
                        char buf[48];
                        std::snprintf(buf, sizeof(buf), "|distance=%.4f", distance);
                        std::string q = "target=" + targets + "|detect=" + detect + buf;
                        if (!boss.empty())
                            q += "|boss=" + boss;
                        if (!thenSet.empty())
                            q += "|then=" + thenSet;
                        if (p.value("wait_for_combat", false))
                            q += "|wait=1";

                        if (p.value("cross_gap", false))
                            q += "|gap=1|lease=1";
                        act.name = "json movetotarget::" + q;
                    }
                    else if (shape == "support_kite")
                    {
                        std::string const add = p.contains("add") ? JsonListToCsv(p["add"]) : "";
                        std::string const spell = p.value("spell", std::string());
                        std::string const recover = p.value("recover", std::string());
                        float const radius = p.value("radius", 10.0f);
                        float const minHp = p.value("min_hp_pct", 0.0f);
                        int const interval = p.value("interval", 5000);
                        if (add.empty() || add.find_first_of(",|") != std::string::npos || spell.empty() ||
                            spell.find('|') != std::string::npos || recover.find('|') != std::string::npos ||
                            radius <= 0.0f || interval <= 0 || minHp < 0.0f || minHp > 100.0f)
                        {
                            errors.push_back(fname +
                                             ": support_kite needs one add, a spell, positive radius and "
                                             "interval, and min_hp_pct in [0,100]");
                            continue;
                        }
                        act.name = "json supportkite::add=" + add + "|spell=" + spell + "|recover=" + recover +
                                   "|radius=" + std::to_string(radius) + "|minhp=" + std::to_string(minHp) +
                                   "|interval=" + std::to_string(interval);
                    }
                    else if (shape == "snare_area")
                    {
                        // spells: ordered array of spell names; each bot fires the
                        // first it knows + has off cooldown (self-gating, so one
                        // rule serves every class).
                        std::string spells;
                        if (p.contains("spells") && p["spells"].is_array())
                            for (auto const& el : p["spells"])
                            {
                                if (!spells.empty())
                                    spells += ",";
                                spells += el.get<std::string>();
                            }
                        if (spells.empty())
                        {
                            errors.push_back(fname + ": snare_area needs a non-empty params.spells array");
                            continue;
                        }
                        std::string add;
                        if (p.contains("add"))
                            add = p["add"].is_number_integer() ? std::to_string(p["add"].get<int>())
                                                               : p["add"].get<std::string>();
                        if (add.empty())
                        {
                            errors.push_back(fname + ": snare_area needs params.add (the targeting / in-range gate)");
                            continue;
                        }
                        std::string target = p.value("target", std::string("self"));
                        if (target != "self" && target != "nearest" && target != "leak" && target != "loose" &&
                            target != "incoming" && target != "cluster")
                        {
                            errors.push_back(
                                fname + ": snare_area target must be self, nearest, leak, loose, incoming or cluster");
                            continue;
                        }
                        if ((target == "loose" || target == "incoming") && p.value("boss", fileBoss).empty())
                        {
                            errors.push_back(fname + ": snare_area target " + target + " needs a boss");
                            continue;
                        }
                        float range = p.value("range", 0.0f);
                        char rbuf[32];
                        std::snprintf(rbuf, sizeof(rbuf), "%.4f", range);
                        std::string q = "spells=" + spells + "|add=" + add +
                                        "|target=" + target + "|range=" + rbuf;
                        std::string boss = p.value("boss", fileBoss);
                        if (!boss.empty())
                            q += "|boss=" + boss;
                        float maxHp = p.value("max_hp_pct", 0.0f);
                        float minHp = p.value("min_hp_pct", 0.0f);
                        if (maxHp > 0.0f)
                        {
                            char hbuf[32];
                            std::snprintf(hbuf, sizeof(hbuf), "|maxhp=%.4f", maxHp);
                            q += hbuf;
                        }
                        if (minHp > 0.0f)
                        {
                            char hbuf[32];
                            std::snprintf(hbuf, sizeof(hbuf), "|minhp=%.4f", minHp);
                            q += hbuf;
                        }
                        act.name = "json snarearea::" + q;
                    }
                    else if (shape == "tank_adds")
                    {
                        std::string add = p.value("add", std::string());
                        std::string boss = p.value("boss", fileBoss);
                        if (add.empty())
                        {
                            errors.push_back(fname + ": tank_adds needs params.add");
                            continue;
                        }
                        std::string q = "add=" + add;
                        if (!boss.empty())
                            q += "|boss=" + boss;
                        act.name = "json tankadds::" + q;
                    }
                    else if (shape == "tank_swap")
                    {
                        std::string aura = p.value("aura", std::string());
                        if (aura.empty())
                        {
                            errors.push_back(fname + ": tank_swap needs params.aura (the stacking debuff name)");
                            continue;
                        }
                        uint32 stacks = p.value("stacks", 1u);
                        std::string boss = p.value("boss", fileBoss);
                        std::string detect = p.value("detect", std::string("threat"));
                        if (detect != "threat" && detect != "nearest")
                        {
                            errors.push_back(fname + ": tank_swap params.detect must be 'threat' or 'nearest'");
                            continue;
                        }
                        std::string watch = p.value("watch", std::string("victim"));
                        if (watch != "victim" && watch != "maintank")
                        {
                            errors.push_back(fname + ": tank_swap params.watch must be 'victim' or 'maintank'");
                            continue;
                        }
                        std::string q = "aura=" + aura + "|stacks=" + std::to_string(stacks) +
                                        "|boss=" + boss + "|detect=" + detect + "|watch=" + watch;
                        act.name = "json tankswap::" + q;
                    }
                    else if (shape == "timed_safe_zone")
                    {
                        // zones: array of [x,y] pairs (or a flat [x,y,x,y,...]
                        // array) -> "x1,y1,x2,y2,..."
                        std::string zones;
                        auto appendCoord = [&zones](json const& c)
                        {
                            char b[32];
                            std::snprintf(b, sizeof(b), "%.4f", c.get<float>());
                            if (!zones.empty())
                                zones += ",";
                            zones += b;
                        };
                        if (p.contains("zones") && p["zones"].is_array())
                            for (auto const& zone : p["zones"])
                            {
                                if (zone.is_array())
                                    for (auto const& c : zone)
                                        appendCoord(c);
                                else
                                    appendCoord(zone);
                            }
                        // pattern: array of ints -> "3,2,1,0,1,2"
                        std::string pattern;
                        if (p.contains("pattern") && p["pattern"].is_array())
                            for (auto const& el : p["pattern"])
                            {
                                if (!pattern.empty())
                                    pattern += ",";
                                pattern += std::to_string(el.get<int>());
                            }
                        uint32 interval = p.value("interval", 0u);
                        bool const dynamic = p.contains("spread") && p.contains("cover_aura");
                        if ((!dynamic && (zones.empty() || pattern.empty())) || interval == 0)
                        {
                            errors.push_back(fname + ": timed_safe_zone needs 'zones', 'pattern' and a non-zero 'interval'");
                            continue;
                        }
                        float z = p.value("z", 0.0f);
                        uint32 firstAt = p.value("first_at", interval);
                        bool hold = p.value("hold", false);
                        bool castWhileMoving = p.value("cast_while_moving", false);
                        float tol = p.value("tolerance", 5.0f);
                        char tail[96];
                        std::snprintf(tail, sizeof(tail), "|z=%.4f|first=%u|interval=%u|hold=%d|tol=%.4f|cw=%d",
                                      z, firstAt, interval, hold ? 1 : 0, tol, castWhileMoving ? 1 : 0);
                        act.name = "json safezone::zones=" + zones + "|pattern=" + pattern + tail;
                        if (p.contains("repeat_from"))
                        {
                            if (!p["repeat_from"].is_number_unsigned() || p["repeat_from"] >= p["pattern"].size())
                            {
                                errors.push_back(fname + ": repeat_from must index the pattern");
                                continue;
                            }
                            act.name += "|repeat=" + p["repeat_from"].dump();
                        }
                        if (p.contains("cover_aura"))
                        {
                            if (!p["cover_aura"].is_string() || p["cover_aura"].get<std::string>().empty() ||
                                p["cover_aura"].get<std::string>().find('|') != std::string::npos ||
                                !p.contains("cover_offset") || !p["cover_offset"].is_number() ||
                                p["cover_offset"] < 0.5 || p["cover_offset"] > 15)
                            {
                                errors.push_back(fname + ": invalid cover_aura or cover_offset");
                                continue;
                            }
                            act.name += "|cover=" + p["cover_aura"].get<std::string>() +
                                        "|offset=" + p["cover_offset"].dump() + "|source=" + fileBoss;
                            if (dynamic)
                            {
                                if (!p["spread"].is_number() || p["spread"] < 1 || p["spread"] > 20 ||
                                    !p.contains("count") || !p["count"].is_number_integer() || p["count"] < 1 ||
                                    p["count"] > 40)
                                {
                                    errors.push_back(fname + ": invalid spread or blocker count");
                                    continue;
                                }
                                act.name +=
                                    "|spread=" + p["spread"].dump() + "|count=" + p["count"].dump() + "|lease=1";
                            }
                        }
                    }
                    else if (shape == "position_vs_boss")
                    {
                        std::string anchor = p.value("anchor", std::string("radial_out"));
                        if (anchor != "radial_out" && anchor != "behind" && anchor != "front" &&
                            anchor != "left" && anchor != "right")
                        {
                            errors.push_back(fname + ": position_vs_boss params.anchor must be "
                                                     "radial_out|behind|front|left|right");
                            continue;
                        }
                        bool onlyIfInFront = p.value("only_if_in_front", false);
                        float distance = p.value("distance", 0.0f);
                        if (distance <= 0.0f && !onlyIfInFront)
                        {
                            errors.push_back(fname + ": position_vs_boss needs a positive params.distance");
                            continue;
                        }
                        float angleOffset = p.value("angle_offset", 0.0f);
                        bool onlyIfCloser = p.value("only_if_closer", false);
                        float maxDist = p.value("max_dist", 0.0f);
                        std::string boss = p.value("boss", fileBoss);
                        char buf[128];
                        std::snprintf(buf, sizeof(buf), "|distance=%.4f|angle=%.4f|closer=%d|infront=%d|maxdist=%.2f",
                                      distance, angleOffset, onlyIfCloser ? 1 : 0, onlyIfInFront ? 1 : 0, maxDist);
                        std::string q = "anchor=" + anchor + buf;
                        if (!boss.empty())
                            q += "|boss=" + boss;
                        act.name = "json posboss::" + q;
                    }
                    else if (shape == "avoid_aoe_ground" || shape == "move_out_of_spell")
                    {
                        std::string spells = p.contains("spells") ? JsonListToCsv(p["spells"])
                                           : (p.contains("spell") ? JsonListToCsv(p["spell"]) : "");
                        float radius = p.value("radius", 8.0f);
                        uint32 interval = p.value("min_interval", 700u);
                        char buf[64];
                        std::snprintf(buf, sizeof(buf), "radius=%.2f|interval=%u", radius, interval);
                        std::string q = buf;
                        if (!spells.empty())
                            q = "spells=" + spells + "|" + q;
                        act.name = "json avoidground::" + q;
                    }
                    else if (shape == "coordinated_cd" || shape == "request_cd")
                    {
                        std::string spells = p.contains("spells") ? JsonListToCsv(p["spells"]) : "";
                        if (spells.empty())
                        {
                            errors.push_back(fname + ": coordinated_cd needs params.spells");
                            continue;
                        }
                        std::string channel = p.value("channel", std::string("raid_cd"));
                        std::string target = p.value("target", std::string("self"));
                        uint32 dur = p.value("duration_ms", 10000u);
                        uint32 gap = p.value("gap_ms", 8000u);
                        std::string callout = p.value("callout", std::string());
                        std::string q = "channel=" + channel + "|spells=" + spells + "|target=" + target +
                                        "|dur=" + std::to_string(dur) + "|gap=" + std::to_string(gap);
                        if (p.contains("auto_cancel_ms"))
                        {
                            auto const& delay = p["auto_cancel_ms"];
                            if (target != "self" || !delay.is_number_unsigned() || delay < 1 || delay > 5000)
                            {
                                errors.push_back(fname + ": auto_cancel_ms requires self and 1..5000 ms");
                                continue;
                            }

                            q += "|cancel=" + std::to_string(delay.get<uint32>());
                        }

                        if (!callout.empty())
                            q += "|callout=" + callout;
                        if (p.value("pressure", false))
                        {
                            if ((target != "self" && target != "lowest_mana_healer") || gap < 1000 ||
                                (spells != "innervate" && spells != "mana tide totem" && spells != "hymn of hope"))
                            {
                                errors.push_back(fname + ": pressure needs one recovery spell, valid target and gap");
                                continue;
                            }
                            q += "|pressure=1|lease=1";
                        }
                        act.name = "json coordcd::" + q;
                    }
                    else if (shape == "cast_on_unit")
                    {
                        std::string spells = p.contains("spells") ? JsonListToCsv(p["spells"])
                                           : (p.contains("spell") ? JsonListToCsv(p["spell"]) : "");
                        if (spells.empty())
                        {
                            errors.push_back(fname + ": cast_on_unit needs params.spells (or params.spell)");
                            continue;
                        }
                        std::string target = p.contains("target") ? JsonListToCsv(p["target"]) : std::string("boss");
                        std::string boss = p.value("boss", fileBoss);
                        std::string aura = p.value("target_aura", p.value("aura", std::string()));
                        bool auraHas = p.value("aura_present", true);
                        std::string detect = p.value("detect", std::string("nearest"));
                        float range = p.value("max_range", p.value("range", 35.0f));
                        std::string slot = p.value("claim_slot", std::string());
                        uint32 ttl = p.value("claim_ttl_ms", 3000u);
                        bool move = p.value("move_to_range", true);
                        char rbuf[32];
                        std::snprintf(rbuf, sizeof(rbuf), "%.2f", range);
                        std::string q = "spells=" + spells + "|target=" + target + "|detect=" + detect +
                                        "|range=" + rbuf + "|ttl=" + std::to_string(ttl) +
                                        "|move=" + (move ? "1" : "0");
                        if (!boss.empty())
                            q += "|boss=" + boss;
                        if (!aura.empty())
                            q += "|aura=" + aura + "|has=" + (auraHas ? "1" : "0");
                        if (!slot.empty())
                            q += "|slot=" + slot;
                        act.name = "json castunit::" + q;
                    }
                    else if (shape == "charm_and_cast")
                    {
                        std::string add = p.contains("add") ? JsonListToCsv(p["add"]) : "";
                        std::string petSpell = p.contains("pet_spell") ? JsonListToCsv(p["pet_spell"]) : "";
                        if (add.empty() || petSpell.empty())
                        {
                            errors.push_back(fname + ": charm_and_cast needs params.add and params.pet_spell");
                            continue;
                        }
                        std::string charmSpell = p.value("charm_spell", std::string("mind control"));
                        std::string target = p.value("target", std::string("boss"));
                        std::string boss = p.value("boss", fileBoss);
                        float range = p.value("cast_range", 10.0f);
                        uint32 ttl = p.value("claim_ttl_ms", 15000u);
                        char rbuf[32];
                        std::snprintf(rbuf, sizeof(rbuf), "%.2f", range);
                        std::string q = "add=" + add + "|charm=" + charmSpell + "|petspell=" + petSpell +
                                        "|target=" + target + "|range=" + rbuf + "|ttl=" + std::to_string(ttl);
                        if (!boss.empty())
                            q += "|boss=" + boss;
                        if (p.contains("protect_aura"))
                        {
                            std::string aura = p.at("protect_aura").get<std::string>();
                            if (!p.value("sequence", false) || target != "boss" || aura.empty() ||
                                aura.find('|') != std::string::npos)
                            {
                                errors.push_back(fname + ": protect_aura requires a sequenced boss command");
                                continue;
                            }
                            q += "|protect=" + aura;
                        }
                        if (p.value("sequence", false))
                            q += "|sequence=1|lease=1";
                        act.name = "json charmcast::" + q;
                    }
                    else if (shape == "park_add" || shape == "hold_target")
                    {
                        std::string add = p.contains("add") ? JsonListToCsv(p["add"]) : "";
                        if (add.empty())
                        {
                            errors.push_back(fname + ": park_add needs params.add");
                            continue;
                        }
                        std::string boss = p.value("boss", fileBoss);
                        bool hasPos = p.contains("x") && p.contains("y");
                        float x = p.value("x", 0.0f);
                        float y = p.value("y", 0.0f);
                        float z = p.value("z", 0.0f);
                        float offset = p.value("offset_from_boss", p.value("offset", 25.0f));
                        float angle = p.value("angle", 3.14159f);
                        bool taunt = p.value("taunt", true);
                        int tankIdx = p.value("tank_index", -1);
                        char buf[160];
                        std::snprintf(buf, sizeof(buf),
                                      "|haspos=%d|x=%.3f|y=%.3f|z=%.3f|offset=%.2f|angle=%.4f|taunt=%d|index=%d",
                                      hasPos ? 1 : 0, x, y, z, offset, angle, taunt ? 1 : 0, tankIdx);
                        std::string q = "add=" + add + buf;
                        if (!boss.empty())
                            q += "|boss=" + boss;
                        act.name = "json parkadd::" + q;
                    }
                    else if (shape == "seek_object")
                    {
                        std::string obj = p.contains("object") ? JsonListToCsv(p["object"]) : "";
                        if (obj.empty())
                        {
                            errors.push_back(fname + ": seek_object needs params.object");
                            continue;
                        }
                        std::string kind = p.value("kind", std::string("go"));
                        float range = p.value("range", 60.0f);
                        float dist = p.value("distance", 2.5f);
                        bool hold = p.value("hold", false);
                        char buf[80];
                        std::snprintf(buf, sizeof(buf), "|kind=%s|range=%.2f|dist=%.2f|hold=%d",
                                      kind.c_str(), range, dist, hold ? 1 : 0);
                        act.name = "json seekobj::obj=" + obj + buf;
                    }
                    else if (shape == "avoid_object")
                    {
                        std::string obj = p.contains("object") ? JsonListToCsv(p["object"]) : "";
                        if (obj.empty())
                        {
                            errors.push_back(fname + ": avoid_object needs params.object");
                            continue;
                        }
                        std::string kind = p.value("kind", std::string("go"));
                        float radius = p.value("radius", 8.0f);
                        uint32 interval = p.value("min_interval", 700u);
                        char buf[80];
                        std::snprintf(buf, sizeof(buf), "|kind=%s|radius=%.2f|interval=%u",
                                      kind.c_str(), radius, interval);
                        act.name = "json avoidobj::obj=" + obj + buf;
                    }
                    else
                    {
                        errors.push_back(fname + ": unknown action shape '" + shape + "'");
                        continue;
                    }
                }
                else
                {
                    errors.push_back(fname + ": action needs 'name' or 'shape'");
                    continue;
                }

                rule.actions.push_back(std::move(act));
            }

            if (!rule.actions.empty())
                rules.push_back(std::move(rule));
        }

        // ---- suppress (data-driven multipliers) ----
        // Optional top-level array: each entry zeroes the relevance of the named
        // actions while its trigger is active (the JSON analog of a C++
        // Strategy::InitMultipliers entry). Lets a movement shape yield the tick
        // for instant casts without the eruption-dodge / reach / formation actions
        // grabbing it and pulling the bot off-route.
        if (j.contains("suppress") && j["suppress"].is_array())
        {
            for (auto const& sJson : j["suppress"])
            {
                if (!sJson.contains("trigger"))
                {
                    errors.push_back(fname + ": suppress entry without 'trigger'");
                    continue;
                }
                JsonResolvedSuppress sup;
                if (!ResolveTrigger(sJson["trigger"], fileBoss, fname, errors, sup.trigger))
                    continue;
                sup.trigger = wrapScope(sup.trigger);
                if (!sJson.contains("actions") || !sJson["actions"].is_array())
                {
                    errors.push_back(fname + ": suppress entry without 'actions' array");
                    continue;
                }
                for (auto const& a : sJson["actions"])
                    if (a.is_string())
                        sup.names.insert(a.get<std::string>());
                // Optional grace window: skip suppression until the trigger has been
                // continuously active for this long. Accepts `after_ms` (preferred,
                // exact) or `after_seconds` (convenience).
                sup.minAgeMs = sJson.value("after_ms", 0u);
                if (sup.minAgeMs == 0 && sJson.contains("after_seconds"))
                    sup.minAgeMs = sJson.value("after_seconds", 0u) * 1000u;
                if (!sup.names.empty())
                    suppress.push_back(std::move(sup));
            }
        }
    }

    _rules = std::move(rules);
    _suppress = std::move(suppress);
    _compositions = std::move(compositions);
    _bosses = std::move(bosses);
    _errors = std::move(errors);
    _fileCount = fileCount;
    _loadedOnce = true;

    LOG_INFO("server.loading", "[RaidJson] loaded {} rule(s), {} suppress rule(s) from {} file(s) in {} ({} error(s))",
             (uint32)_rules.size(), (uint32)_suppress.size(), _fileCount, _sourceDir, (uint32)_errors.size());
}
