#include "JsonStrategyTriggers.h"

#include "AuraNameIndex.h"
#include "JsonStrategyLoader.h"
#include "JsonStrategyShapeUtil.h"
#include "Playerbots.h"
#include "RaidCoordinator.h"
#include "RaidDecisionTrace.h"
#include "RaidExecution.h"
#include "Timer.h"
#include "Util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

static std::string ToLowerStr(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

static bool IEquals(std::string const& a, std::string const& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

static bool IsAllDigits(std::string const& s)
{
    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

// True while `boss` is mid-cast on a (generic or channeled) spell matching `token` (name or numeric id).
static bool UnitCastingToken(Unit* unit, std::string const& token)
{
    if (!unit || token.empty())
        return false;
    bool isId = IsAllDigits(token);
    uint32 id = isId ? (uint32)std::strtoul(token.c_str(), nullptr, 10) : 0;

    for (CurrentSpellTypes slot : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
    {
        if (Spell* spell = unit->GetCurrentSpell(slot))
        {
            if (SpellInfo const* info = spell->GetSpellInfo())
            {
                if (isId)
                {
                    if (info->Id == id)
                        return true;
                }
                else if (IEquals(std::string(info->SpellName[0]), token))
                {
                    return true;
                }
            }
        }
    }
    return false;
}

// Evaluate a single role token against `bot`. Unknown token -> false.
static bool RoleToken(PlayerbotAI* botAI, Player* bot, std::string const& role)
{
    if (role == "all")         return true;
    if (role == "maintank")    return botAI->IsMainTank(bot);
    if (role == "offtank")     return botAI->IsAssistTank(bot);
    if (role == "offtank1")    return botAI->IsAssistTankOfIndex(bot, 0);
    if (role == "offtank2")    return botAI->IsAssistTankOfIndex(bot, 1);
    if (role == "offtank3")    return botAI->IsAssistTankOfIndex(bot, 2);
    if (role == "tank")        return botAI->IsTank(bot);
    if (role == "notmaintank") return !botAI->IsMainTank(bot);
    if (role == "nontank")     return !botAI->IsTank(bot);
    if (role == "ranged")      return botAI->IsRanged(bot);
    if (role == "melee")       return botAI->IsMelee(bot);
    if (role == "healer")      return botAI->IsHeal(bot);
    if (role == "dps")         return botAI->IsDps(bot);
    return false;
}

// Match `bot` against a comma-separated role list. Positive tokens OR-ed, `!` tokens AND-ed exclusions.
static bool RoleMatches(PlayerbotAI* botAI, Player* bot, std::string const& roleCsv)
{
    if (roleCsv.empty())
        return true;

    bool hasPositive = false;
    bool positiveHit = false;
    for (std::string token : JsonSplit(roleCsv, ','))
    {
        bool negate = (!token.empty() && token[0] == '!');
        if (negate)
            token = token.substr(1);

        bool match = RoleToken(botAI, bot, token);
        if (negate)
        {
            if (match)
                return false;
        }
        else
        {
            hasPositive = true;
            if (match)
                positiveHit = true;
        }
    }
    return !hasPositive || positiveHit;
}

static bool ClassMatches(Player* bot, std::string const& classCsv)
{
    if (classCsv.empty())
        return true;

    uint8 c = bot->getClass();
    for (std::string const& cls : JsonSplit(classCsv, ','))
    {
        if ((cls == "warrior" && c == CLASS_WARRIOR) || (cls == "paladin" && c == CLASS_PALADIN) ||
            (cls == "hunter" && c == CLASS_HUNTER) || (cls == "rogue" && c == CLASS_ROGUE) ||
            (cls == "priest" && c == CLASS_PRIEST) || (cls == "shaman" && c == CLASS_SHAMAN) ||
            (cls == "mage" && c == CLASS_MAGE) || (cls == "warlock" && c == CLASS_WARLOCK) ||
            (cls == "druid" && c == CLASS_DRUID) ||
            ((cls == "deathknight" || cls == "dk") && c == CLASS_DEATH_KNIGHT))
            return true;
    }
    return false;
}

// Stable role+class-split partition ("i/n").
// When classCsv is non-empty, partitions only members matching BOTH role and class
// (so e.g. role="dps", class="hunter", split="1/2" cleanly selects 1 of 2 Hunters).
static bool RoleSplitMatches(Player* bot, std::string const& role, std::string const& classCsv, std::string const& split)
{
    if (split.empty())
        return true;
    int idx = 0, parts = 0;
    if (std::sscanf(split.c_str(), "%d/%d", &idx, &parts) != 2 || parts < 1 || idx < 1 || idx > parts)
        return true;

    Group* group = bot->GetGroup();
    if (!group)
        return idx == 1;

    int myRank = -1, count = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member->GetMapId() != bot->GetMapId())
            continue;
        PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
        if (!memberAI || !RoleMatches(memberAI, member, role) || !ClassMatches(member, classCsv))
            continue;
        if (member == bot)
            myRank = count;
        ++count;
    }
    if (myRank < 0 || count == 0)
        return false;
    return ((myRank * parts) / count) + 1 == idx;
}

bool JsonDutyHolder(Player* bot, std::string const& role, int post, int posts)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    std::vector<bool> alive;
    int rank = -1;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || !member->IsInMap(bot))
            continue;

        PlayerbotAI* ai = GET_PLAYERBOT_AI(member);
        if (!ai || !RoleMatches(ai, member, role))
            continue;

        if (member == bot)
            rank = int(alive.size());

        alive.push_back(member->IsAlive());
    }

    if (rank < 0 || RaidExecution::Holder(alive, post, posts) != rank)
        return false;

    RaidTrace::Note(rank < posts ? "duty" : "relief", role, {}, nullptr, post, posts, rank);
    return true;
}

static bool MatchesNameOrEntry(PlayerbotAI* botAI, Unit* unit, std::string const& token)
{
    if (token.empty())
        return false;
    if (IsAllDigits(token))
        return unit->GetEntry() == (uint32)std::strtoul(token.c_str(), nullptr, 10);
    return unit->GetName().size() == token.size() && botAI->EqualLowercaseName(unit->GetName(), token);
}

static GuidVector NearbyAdds(AiObjectContext* context, std::vector<std::string> const& tokens)
{
    // Use one qualified search where possible. Multiple tokens share the original ordered scan.
    if (tokens.size() == 1 && !tokens.front().empty())
        return AI_VALUE2(GuidVector, "nearest npcs", tokens.front());

    return AI_VALUE(GuidVector, "nearest npcs");
}

static Unit* FindNearbyNamed(PlayerbotAI* botAI, GuidVector const& npcs, std::string const& token)
{
    if (token.empty())
        return nullptr;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && MatchesNameOrEntry(botAI, unit, token))
            return unit;
    }
    return nullptr;
}

static Unit* FindNearbyNamed(PlayerbotAI* botAI, AiObjectContext* context, std::string const& token)
{
    if (token.empty())
        return nullptr;

    for (ObjectGuid const& guid : AI_VALUE2(GuidVector, "nearest npcs", token))
        if (Unit* unit = botAI->GetUnit(guid); unit && unit->IsAlive())
            return unit;

    return nullptr;
}

static Unit* FindBossUnit(PlayerbotAI* botAI, AiObjectContext* context, std::string const& boss, bool nearestDetect)
{
    std::string query = boss;
    if (query.empty() || query == "*")
    {
        if (Player* bot = botAI ? botAI->GetBot() : nullptr)
            query = RaidJsonMode::instance().EngagedBoss(bot->GetGUID());
        if (query.empty() || query == "*")
            return AI_VALUE(Unit*, "boss target");
    }
    if (nearestDetect)
        return FindNearbyNamed(botAI, context, query);
    return AI_VALUE2(Unit*, "find target", query);
}

// Inspecting a secondary unit must not reset the selected encounter's clock, slots or cooldowns.
static bool ObserveEncounterBoss(RaidCoordinator& coord, Player* bot, Unit* unit, std::string const& name)
{
    RaidJsonMode const& mode = RaidJsonMode::instance();
    if (name != "*")
    {
        std::string const selected = mode.EngagedBoss(bot->GetGUID());
        if (!selected.empty() && selected != "*" && !IEquals(selected, name))
            return false;
    }

    coord.ObserveBoss(unit, name == "*" ? ToLowerStr(unit->GetName()) : name, mode.PullEpoch());
    return true;
}

static bool JsonBossActive(PlayerbotAI* botAI, AiObjectContext* context, Player* bot, std::string const& boss)
{
    if (boss.empty())
        return true;
    std::string active = RaidJsonMode::instance().EngagedBoss(bot->GetGUID());
    if (!active.empty())
    {
        if (boss == "*")
            return true;
        return IEquals(active, boss);
    }

    // Live-raid auto-detection (no `.rjson pull` required!): if the raid pulled a boss
    // normally (e.g. `@tank do attack my target` or body-pull), detect the live combat
    // boss directly from Playerbots' threat/target list so boss JSON + _global.json fire!
    if (!botAI || !context || !bot || !bot->IsInCombat())
        return false;
    if (boss == "*")
    {
        Unit* bossU = AI_VALUE(Unit*, "boss target");
        return bossU && bossU->IsAlive() && bossU->IsInCombat();
    }
    Unit* bossU = AI_VALUE2(Unit*, "find target", boss);
    if (!bossU)
    {
        Unit* bt = AI_VALUE(Unit*, "boss target");
        if (bt && IEquals(bt->GetName(), boss))
            bossU = bt;
    }
    return bossU && bossU->IsAlive() && bossU->IsInCombat();
}

// True while `unit` has an active aura matching `token` (name or numeric spell id).
// If found, writes its remaining duration in ms into `outRemMs` (-1 if permanent).
static bool FindMatchingAuraRemainingMs(Unit* unit, std::string const& token, int32& outRemMs)
{
    outRemMs = -1;
    if (!unit || token.empty())
        return false;
    bool const isId = IsAllDigits(token);
    uint32 const id = isId ? (uint32)std::strtoul(token.c_str(), nullptr, 10) : 0;

    for (auto const& kv : unit->GetAppliedAuras())
    {
        AuraApplication const* app = kv.second;
        if (!app)
            continue;
        Aura const* aur = app->GetBase();
        if (!aur)
            continue;
        SpellInfo const* info = aur->GetSpellInfo();
        if (!info)
            continue;
        bool match = isId ? (info->Id == id) : IEquals(std::string(info->SpellName[0]), token);
        if (match)
        {
            outRemMs = aur->IsPermanent() ? -1 : aur->GetDuration();
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// encounter_active (cached Qualify + RaidCoordinator sync + HP%/split gates)
// ---------------------------------------------------------------------------
void JsonEncounterActiveTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _boss.clear();
    _bossLower.clear();
    _role.clear();
    _klass.clear();
    _split.clear();
    _nearestDetect = false;
    _aura.clear();
    _haveAura = false;
    _requirePresent = true;
    _includeCast = true;
    _selfAura.clear();
    _haveSelfAura = false;
    _selfRequirePresent = true;
    _selfRemBelowMs = -1;
    _selfRemAboveMs = -1;
    _hpBelow = 100.0f;
    _hpAbove = 0.0f;
    _checkHpBelow = false;
    _checkHpAbove = false;
    _attackable = std::atoi(JsonKv(qual, "attackable", "-1").c_str());
    _checkBossVictim = false;
    _requireBossVictim = false;
    _elapsedBelowMs = -1;
    _elapsedAboveMs = -1;
    _mtThreatBelow = -1.0f;

    if (qual.empty())
        return;

    if (qual.find('=') == std::string::npos)
    {
        _boss = qual;
    }
    else
    {
        _boss = JsonKv(qual, "boss");
        _role = JsonKv(qual, "role");
        _klass = JsonKv(qual, "class");
        _split = JsonKv(qual, "split");
        _nearestDetect = (JsonKv(qual, "detect") == "nearest");

        _aura = JsonKv(qual, "aura");
        if (!_aura.empty())
        {
            _haveAura = true;
            _requirePresent = JsonKv(qual, "has", "1") != "0";
            _includeCast = JsonKv(qual, "cast", "1") != "0";
        }
        _selfAura = JsonKv(qual, "self");
        if (!_selfAura.empty())
        {
            _haveSelfAura = true;
            _selfRequirePresent = JsonKv(qual, "selfhas", "1") != "0";
            std::string rb = JsonKv(qual, "selfrembelow");
            if (!rb.empty())
                _selfRemBelowMs = std::atoi(rb.c_str());
            std::string ra = JsonKv(qual, "selfremabove");
            if (!ra.empty())
                _selfRemAboveMs = std::atoi(ra.c_str());
        }
        std::string hpb = JsonKv(qual, "hpbelow");
        if (!hpb.empty())
        {
            _hpBelow = (float)std::atof(hpb.c_str());
            _checkHpBelow = true;
        }
        std::string hpa = JsonKv(qual, "hpabove");
        if (!hpa.empty())
        {
            _hpAbove = (float)std::atof(hpa.c_str());
            _checkHpAbove = true;
        }
        std::string bv = JsonKv(qual, "victim");
        if (!bv.empty())
        {
            _checkBossVictim = true;
            _requireBossVictim = (bv != "0");
        }
        std::string eb = JsonKv(qual, "elbelow");
        if (!eb.empty())
            _elapsedBelowMs = std::atoi(eb.c_str());
        std::string ea = JsonKv(qual, "elabove");
        if (!ea.empty())
            _elapsedAboveMs = std::atoi(ea.c_str());
        std::string mtt = JsonKv(qual, "mtthreat");
        if (!mtt.empty())
            _mtThreatBelow = (float)std::atof(mtt.c_str());
    }
    _bossLower = ToLowerStr(_boss);
}

bool JsonEncounterActiveTrigger::IsActive()
{
    if (_boss.empty())
        return false;

    Unit* bossUnit = FindBossUnit(botAI, context, _boss, _nearestDetect);
    // A nearby scan can miss the engaged boss on another elevation. For an explicit
    // activation gate, also accept the same known opponent the movement action can resolve.
    if (!bossUnit && _nearestDetect && _attackable == 1 &&
        IEquals(RaidJsonMode::instance().EngagedBoss(bot->GetGUID()), _boss))
        bossUnit = FindBossUnit(botAI, context, _boss, false);

    if (!bossUnit)
        return false;

    RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
    bool const primary = ObserveEncounterBoss(coord, bot, bossUnit, _bossLower);

    // Fast-forward guarantees no human listeners. Avoid building the callout for every trigger.
    if (primary && bossUnit->IsInCombat() && !Acore::SimClock::IsFastForwarding())
    {
        std::string const& obsName = coord.BossName();
        RaidJsonRuleSet const& rs = RaidJsonRuleSet::ForBot(bot->GetGUID());
        std::string msg = "[RaidJson] Engaged " + bossUnit->GetName() + " -- " +
                          (rs.HasBoss(obsName) ? "boss JSON + _global.json active" : "_global.json active (no boss-specific JSON)") +
                          " (" + std::to_string(rs.RuleCount()) + " rules; C++ boss AI off)";
        coord.AnnounceCallout(bot, "rjson_engage:" + obsName, msg, 300000);
    }

    if (!RoleMatches(botAI, bot, _role))
        return false;

    if (!ClassMatches(bot, _klass))
        return false;

    if (!_split.empty() && !RoleSplitMatches(bot, _role, _klass, _split))
        return false;

    if (_checkHpBelow && bossUnit->GetHealthPct() > _hpBelow)
        return false;
    if (_checkHpAbove && bossUnit->GetHealthPct() < _hpAbove)
        return false;
    if (_attackable >= 0 && bossUnit->isTargetableForAttack(true, bot) != (_attackable != 0))
        return false;

    if (_checkBossVictim)
    {
        bool isVictim = (bossUnit->GetVictim() == bot);
        if (isVictim != _requireBossVictim)
            return false;
    }

    if (_elapsedBelowMs >= 0 || _elapsedAboveMs >= 0)
    {
        int32 elapsed = static_cast<int32>(coord.ElapsedMs());
        if (_elapsedBelowMs >= 0 && elapsed > _elapsedBelowMs)
            return false;
        if (_elapsedAboveMs >= 0 && elapsed < _elapsedAboveMs)
            return false;
    }

    if (_mtThreatBelow >= 0.0f)
    {
        // Hard 6s safety ceiling so DPS never stall if a boss has a non-standard threat table
        if (coord.ElapsedMs() >= 6000)
            return false;
        Unit* mt = AI_VALUE(Unit*, "main tank");
        float mtThreat = (mt && mt->IsAlive()) ? bossUnit->GetThreatMgr().GetThreat(mt) : 0.0f;
        if (mtThreat >= _mtThreatBelow)
            return false;
    }

    if (_haveAura)
    {
        bool present = botAI->HasAura(_aura, bossUnit) || (_includeCast && UnitCastingToken(bossUnit, _aura));
        if (present != _requirePresent)
            return false;
    }

    if (_haveSelfAura)
    {
        if (_selfRemBelowMs >= 0 || _selfRemAboveMs >= 0)
        {
            int32 remMs = -1;
            bool present = FindMatchingAuraRemainingMs(bot, _selfAura, remMs);
            if (present != _selfRequirePresent)
                return false;
            if (present)
            {
                if (_selfRemBelowMs >= 0 && (remMs < 0 || remMs > _selfRemBelowMs))
                    return false;
                if (_selfRemAboveMs >= 0 && remMs >= 0 && remMs < _selfRemAboveMs)
                    return false;
            }
        }
        else
        {
            bool present = botAI->HasAura(_selfAura, bot);
            if (present != _selfRequirePresent)
                return false;
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// adds_near (cached Qualify)
// ---------------------------------------------------------------------------
void JsonAddsNearTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _addTokens = JsonSplit(JsonKv(qual, "add"), ',');
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _boss = JsonKv(qual, "boss");
    _range = (float)std::atof(JsonKv(qual, "range", "0").c_str());
    _count = (uint32)std::strtoul(JsonKv(qual, "count", "1").c_str(), nullptr, 10);
    _ofBoss = (JsonKv(qual, "of") == "boss");
    _maxHpPct = (float)std::atof(JsonKv(qual, "maxhp", "0").c_str());
    _minHpPct = (float)std::atof(JsonKv(qual, "minhp", "0").c_str());
}

bool JsonAddsNearTrigger::IsActive()
{
    if (_addTokens.empty())
        return false;

    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    GuidVector npcs = _ofBoss ? AI_VALUE(GuidVector, "nearest npcs") : NearbyAdds(context, _addTokens);

    WorldObject* ref = bot;
    if (_ofBoss)
    {
        Unit* bossUnit = FindNearbyNamed(botAI, npcs, _boss);
        if (!bossUnit)
            return false;
        ref = bossUnit;
    }

    uint32 found = 0;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;
        bool matchesAdd = false;
        for (std::string const& tok : _addTokens)
            if (MatchesNameOrEntry(botAI, unit, tok))
            {
                matchesAdd = true;
                break;
            }
        if (!matchesAdd)
            continue;
        if (_maxHpPct > 0.0f && unit->GetHealthPct() > _maxHpPct)
            continue;
        if (_minHpPct > 0.0f && unit->GetHealthPct() < _minHpPct)
            continue;
        if (_range > 0.0f && ref->GetExactDist2d(unit) > _range)
            continue;
        if (++found >= _count)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// aggro_by (cached Qualify)
// ---------------------------------------------------------------------------
void JsonAggroByTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _addTokens = JsonSplit(JsonKv(qual, "add"), ',');
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _range = (float)std::atof(JsonKv(qual, "range", "0").c_str());
    _count = (uint32)std::strtoul(JsonKv(qual, "count", "1").c_str(), nullptr, 10);
}

bool JsonAggroByTrigger::IsActive()
{
    if (_addTokens.empty())
        return false;

    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    GuidVector npcs = NearbyAdds(context, _addTokens);

    uint32 found = 0;
    for (ObjectGuid const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;
        bool matchesAdd = false;
        for (std::string const& tok : _addTokens)
            if (MatchesNameOrEntry(botAI, unit, tok))
            {
                matchesAdd = true;
                break;
            }
        if (!matchesAdd)
            continue;
        if (_range > 0.0f && bot->GetExactDist2d(unit) > _range)
            continue;
        if (unit->GetVictim() != bot)
            continue;
        if (++found >= _count)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// is_alive (cached Qualify)
// ---------------------------------------------------------------------------
void JsonIsAliveTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _tokens = JsonSplit(JsonKv(qual, "targets"), ',');
    _role = JsonKv(qual, "role");
    _present = (JsonKv(qual, "present", "1") != "0");
    _matchAll = (JsonKv(qual, "match", "any") == "all");
}

bool JsonIsAliveTrigger::IsActive()
{
    if (_tokens.empty())
        return false;
    if (!RoleMatches(botAI, bot, _role))
        return false;

    uint32 aliveCount = 0;
    for (std::string const& tok : _tokens)
    {
        Unit* u = AI_VALUE2(Unit*, "find target", tok);
        if (u && u->IsAlive())
            ++aliveCount;
    }

    bool aliveCond = _matchAll ? (aliveCount == _tokens.size()) : (aliveCount >= 1);
    return _present ? aliveCond : !aliveCond;
}

// ---------------------------------------------------------------------------
// target_hp_ahead (cached Qualify)
// ---------------------------------------------------------------------------
void JsonTargetHpAheadTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _otherTokens = JsonSplit(JsonKv(qual, "others"), ',');
    _membersOnly = JsonKv(qual, "members") == "1";
    _below = (float)std::atof(JsonKv(qual, "below", "100").c_str());
    _margin = (float)std::atof(JsonKv(qual, "margin", "0").c_str());
}

bool JsonTargetHpAheadTrigger::IsActive()
{
    if (_otherTokens.empty())
        return false;

    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    if (_membersOnly && std::none_of(_otherTokens.begin(), _otherTokens.end(), [&](std::string const& token)
                                     { return MatchesNameOrEntry(botAI, target, token); }))
        return false;

    float myHp = target->GetHealthPct();
    if (myHp > _below)
        return false;

    GuidVector npcs = AI_VALUE(GuidVector, "nearest npcs");
    for (std::string const& token : _otherTokens)
    {
        Unit* other = FindNearbyNamed(botAI, npcs, token);
        if (other && other != target && other->GetHealthPct() >= myHp + _margin)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// target_victim (cached Qualify)
// ---------------------------------------------------------------------------
void JsonTargetVictimTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _role = JsonKv(qual, "role");
    _botRole = JsonKv(qual, "botrole");
    _boss = JsonKv(qual, "boss");
    std::string ea = JsonKv(qual, "elabove");
    _elapsedAboveMs = ea.empty() ? -1 : std::atoi(ea.c_str());
}

bool JsonTargetVictimTrigger::IsActive()
{
    if (_role.empty())
        return false;
    if (!_botRole.empty() && !RoleMatches(botAI, bot, _botRole))
        return false;
    if (_elapsedAboveMs >= 0)
    {
        RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
        if (static_cast<int32>(coord.ElapsedMs()) < _elapsedAboveMs)
            return false;
    }
    Unit* target = nullptr;
    if (!_boss.empty())
        target = FindBossUnit(botAI, context, _boss, false);
    if (!target)
        target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;
    Unit* victim = target->GetVictim();
    if (!victim)
        return false;
    Player* vp = victim->ToPlayer();
    if (!vp)
        return false;
    PlayerbotAI* vai = GET_PLAYERBOT_AI(vp);
    if (!vai)
        return false;
    return RoleMatches(vai, vp, _role);
}

// ---------------------------------------------------------------------------
// manual_engage (cached Qualify)
// ---------------------------------------------------------------------------
void JsonManualEngageTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _role = JsonKv(qual, "role");
    _split = JsonKv(qual, "split");
    _add = JsonKv(qual, "add");
    _range = (float)std::atof(JsonKv(qual, "range", "0").c_str());
}

bool JsonManualEngageTrigger::IsActive()
{
    if (!RaidJsonMode::instance().IsEngaged(bot->GetGUID()))
        return false;

    if (!RoleMatches(botAI, bot, _role))
        return false;

    if (!_split.empty() && !RoleSplitMatches(bot, _role, "", _split))
        return false;

    if (!_add.empty())
    {
        Unit* a = FindNearbyNamed(botAI, context, _add);
        if (!a)
            return false;
        if (_range > 0.0f && bot->GetExactDist2d(a) > _range)
            return false;
    }

    return true;
}

// ---------------------------------------------------------------------------
// pre_cast_window (RaidCoordinator-synchronized shared clock!)
// ---------------------------------------------------------------------------
void JsonPreCastWindowTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _boss = JsonKv(qual, "boss");
    _bossLower = ToLowerStr(_boss);
    _spell = JsonKv(qual, "spell");
    _spellIsId = IsAllDigits(_spell);
    _spellId = _spellIsId ? (uint32)std::strtoul(_spell.c_str(), nullptr, 10) : 0;
    _aura = JsonKv(qual, "aura");
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _interval = (uint32)std::strtoul(JsonKv(qual, "interval", "0").c_str(), nullptr, 10);
    _firstAt = (uint32)std::strtoul(JsonKv(qual, "first", std::to_string(_interval)).c_str(), nullptr, 10);
    _lead = (uint32)std::strtoul(JsonKv(qual, "lead", "4000").c_str(), nullptr, 10);
    _tail = (uint32)std::strtoul(JsonKv(qual, "tail", "6000").c_str(), nullptr, 10);
    std::string hpb = JsonKv(qual, "hpbelow");
    if (!hpb.empty())
    {
        _hpBelow = (float)std::atof(hpb.c_str());
        _checkHpBelow = true;
    }
    else
    {
        _hpBelow = 100.0f;
        _checkHpBelow = false;
    }

    // Shared clock key per (boss, spell or interval)
    _clockKey = _bossLower + ":" + (_spell.empty() ? std::to_string(_interval) : ToLowerStr(_spell));
}

bool JsonPreCastWindowTrigger::AnchorObserved(Unit* boss)
{
    if (_spell.empty())
        return false;

    if (_spellIsId)
    {
        if (bot->HasAura(_spellId))
            return true;
        return UnitCastingToken(boss, _spell);
    }

    return botAI->HasAura(_spell, bot) || botAI->HasAura(_spell, boss) || UnitCastingToken(boss, _spell);
}

bool JsonPreCastWindowTrigger::IsActive()
{
    if (_boss.empty() || _interval == 0)
        return false;

    Unit* boss = AI_VALUE2(Unit*, "find target", _boss);
    if (!boss)
        return false;

    RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
    ObserveEncounterBoss(coord, bot, boss, _bossLower);

    // Update the shared clock from every bot that observes the boss so all 25
    // bots stay tightly synchronized even before role/aura/hp gates open.
    bool observed = AnchorObserved(boss);
    bool inWindow = coord.IsInPreCastWindow(_clockKey, _firstAt, _interval, _lead, _tail, observed);
    if (!inWindow)
        return false;

    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;
    if (_checkHpBelow && boss->GetHealthPct() > _hpBelow)
        return false;
    if (!_aura.empty() && !botAI->HasAura(_aura, boss))
        return false;

    return true;
}

// ---------------------------------------------------------------------------
// boss_hp
// ---------------------------------------------------------------------------
void JsonBossHpTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _boss = JsonKv(qual, "boss");
    _bossLower = ToLowerStr(_boss);
    _below = (float)std::atof(JsonKv(qual, "below", "100").c_str());
    _above = (float)std::atof(JsonKv(qual, "above", "0").c_str());
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _nearestDetect = (JsonKv(qual, "detect") == "nearest");
}

bool JsonBossHpTrigger::IsActive()
{
    if (_boss.empty())
        return false;
    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    Unit* boss = FindBossUnit(botAI, context, _boss, _nearestDetect);
    if (!boss)
        return false;

    ObserveEncounterBoss(RaidCoordinatorMgr::instance().GetFor(bot), bot, boss, _bossLower);

    float hp = boss->GetHealthPct();
    return hp <= _below && hp >= _above;
}

// ---------------------------------------------------------------------------
// unit_aura
// ---------------------------------------------------------------------------
static std::vector<uint32> NamedAuraIds(std::string const& name)
{
    std::wstring key;
    if (!Utf8toWStr(name, key))
        return {};

    wstrToLower(key);
    return AuraNameIndex::Find(key).SpellIds;
}

void JsonUnitAuraTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _unitSpec = JsonKv(qual, "unit", "boss");
    _boss = JsonKv(qual, "boss");
    _bossLower = ToLowerStr(_boss);
    _aura = JsonKv(qual, "aura");
    _auraIsId = IsAllDigits(_aura);
    _auraId = _auraIsId ? (uint32)std::strtoul(_aura.c_str(), nullptr, 10) : 0;
    _namedAuraIds = _auraIsId || _aura.empty() ? std::vector<uint32>{} : NamedAuraIds(_aura);
    _present = (JsonKv(qual, "present", "1") != "0");
    _minStacks = (uint32)std::strtoul(JsonKv(qual, "stacks", "1").c_str(), nullptr, 10);
    _split = JsonKv(qual, "split");
    if (_minStacks == 0)
        _minStacks = 1;
    _includeCast = (JsonKv(qual, "cast", "1") != "0");
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _nearestDetect = (JsonKv(qual, "detect") == "nearest");
}

bool JsonUnitAuraTrigger::UnitMatchesAura(Unit* u) const
{
    if (!u || !u->IsAlive())
        return false;

    if (_auraIsId)
    {
        if (Aura* a = u->GetAura(_auraId))
            if (a->GetStackAmount() >= _minStacks)
                return true;
    }
    // Most raid members have no matching application. Confirm candidates with the normal
    // effect, ownership and stack checks, and keep the name lookup for unindexed spells.
    else if (_namedAuraIds.empty() || std::ranges::any_of(_namedAuraIds, [u](uint32 id) { return u->HasAura(id); }))
    {
        if (botAI->GetAura(_aura, u, false, false, static_cast<int>(_minStacks)))
            return true;
    }

    if (_includeCast && _minStacks <= 1 && !u->ToPlayer() && UnitCastingToken(u, _aura))
        return true;

    return false;
}

bool JsonUnitAuraTrigger::IsActive()
{
    if (_aura.empty())
        return false;
    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    if (!RoleSplitMatches(bot, _role, _klass, _split))
        return false;

    if (_unitSpec == "any_raid")
    {
        bool found = false;
        GuidVector members = AI_VALUE(GuidVector, "group members");
        for (ObjectGuid const& g : members)
        {
            if (Unit* m = botAI->GetUnit(g))
            {
                if (UnitMatchesAura(m))
                {
                    found = true;
                    break;
                }
            }
        }
        return _present ? found : !found;
    }

    Unit* u = nullptr;
    if (_unitSpec == "self")
        u = bot;
    else if (_unitSpec == "maintank")
        u = AI_VALUE(Unit*, "main tank");
    else if (_unitSpec == "target")
        u = AI_VALUE(Unit*, "current target");
    else if (_unitSpec == "boss")
    {
        u = FindBossUnit(botAI, context, _boss, _nearestDetect);
        if (u)
            ObserveEncounterBoss(RaidCoordinatorMgr::instance().GetFor(bot), bot, u, _bossLower);
    }
    else
    {
        u = FindNearbyNamed(botAI, context, _unitSpec);
        if (!u)
            u = AI_VALUE2(Unit*, "find target", _unitSpec);
    }

    if (!u)
        return false;

    bool has = UnitMatchesAura(u);
    return _present ? has : !has;
}

// ---------------------------------------------------------------------------
// boss_cast (current cast OR recently observed via RaidCoordinator)
// ---------------------------------------------------------------------------
void JsonBossCastTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _boss = JsonKv(qual, "boss");
    _bossLower = ToLowerStr(_boss);
    _spellTokens = JsonSplit(JsonKv(qual, "spell"), ',');
    _spellTokensLower.clear();
    for (std::string const& s : _spellTokens)
        _spellTokensLower.push_back(ToLowerStr(s));
    _windowMs = (uint32)std::strtoul(JsonKv(qual, "window", "0").c_str(), nullptr, 10);
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _nearestDetect = (JsonKv(qual, "detect") == "nearest");
}

bool JsonBossCastTrigger::IsActive()
{
    if (_boss.empty() || _spellTokens.empty())
        return false;

    Unit* boss = FindBossUnit(botAI, context, _boss, _nearestDetect);
    if (!boss)
        return false;

    RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
    bool const primary = ObserveEncounterBoss(coord, bot, boss, _bossLower);

    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    for (size_t i = 0; i < _spellTokens.size(); ++i)
    {
        if (UnitCastingToken(boss, _spellTokens[i]))
            return true;
        if (primary && _windowMs > 0 && coord.WasSpellCastRecently(_spellTokensLower[i], _windowMs))
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// tank_low_hp
// ---------------------------------------------------------------------------
void JsonTankLowHpTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _hpPct = (float)std::atof(JsonKv(qual, "hp", "60").c_str());
    std::string const which = JsonKv(qual, "which", "maintank");
    _anyTank = which == "any_tank";
    _self = which == "self";
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
}

bool JsonTankLowHpTrigger::IsActive()
{
    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    if (_self)
        return bot->IsAlive() && botAI->IsTank(bot) && bot->GetHealthPct() <= _hpPct;

    if (!_anyTank)
    {
        Unit* mt = AI_VALUE(Unit*, "main tank");
        return mt && mt->IsAlive() && mt->GetHealthPct() <= _hpPct;
    }

    GuidVector members = AI_VALUE(GuidVector, "group members");
    for (ObjectGuid const& g : members)
    {
        Unit* u = botAI->GetUnit(g);
        Player* p = u ? u->ToPlayer() : nullptr;
        if (!p || !p->IsAlive())
            continue;
        if (botAI->IsTank(p) && p->GetHealthPct() <= _hpPct)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// raid_low_hp
// ---------------------------------------------------------------------------
void JsonRaidLowHpTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _hpPct = (float)std::atof(JsonKv(qual, "hp", "70").c_str());
    _count = (uint32)std::strtoul(JsonKv(qual, "count", "4").c_str(), nullptr, 10);
    if (_count == 0)
        _count = 1;
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
}

bool JsonRaidLowHpTrigger::IsActive()
{
    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    GuidVector members = AI_VALUE(GuidVector, "group members");
    uint32 low = 0;
    for (ObjectGuid const& g : members)
    {
        Unit* u = botAI->GetUnit(g);
        if (u && u->IsAlive() && u->GetHealthPct() <= _hpPct)
        {
            if (++low >= _count)
                return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// add_alive
// ---------------------------------------------------------------------------
void JsonAddAliveTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _addTokens = JsonSplit(JsonKv(qual, "add"), ',');
    _boss = JsonKv(qual, "boss");
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _present = (JsonKv(qual, "present", "1") != "0");
    _minCount = (uint32)std::strtoul(JsonKv(qual, "count", "1").c_str(), nullptr, 10);
    if (_minCount == 0)
        _minCount = 1;
    _maxDistToBoss = (float)std::atof(JsonKv(qual, "maxdist", "0").c_str());
    _threatDetect = (JsonKv(qual, "detect", "nearest") == "threat");
    std::string vf = JsonKv(qual, "victim");
    _victimFilter = (vf == "0") ? 0 : (vf == "1" ? 1 : -1);
}

bool JsonAddAliveTrigger::IsActive()
{
    if (_addTokens.empty())
        return false;
    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    GuidVector candidates = _threatDetect ? AI_VALUE(GuidVector, "attackers") : NearbyAdds(context, _addTokens);

    Unit* bossUnit = nullptr;
    if ((_maxDistToBoss > 0.0f || _victimFilter != -1) && !_boss.empty())
    {
        bossUnit = FindBossUnit(botAI, context, _boss, !_threatDetect);
        if (!bossUnit)
            bossUnit = FindBossUnit(botAI, context, _boss, _threatDetect);
        if (!bossUnit)
            return false;
        if (_victimFilter != -1)
        {
            bool isVictim = (bossUnit->GetVictim() == bot);
            if ((_victimFilter == 1) != isVictim)
                return false;
        }
    }

    uint32 count = 0;
    for (ObjectGuid const& g : candidates)
    {
        Unit* u = botAI->GetUnit(g);
        if (!u || !u->IsAlive())
            continue;
        bool match = false;
        for (std::string const& tok : _addTokens)
            if (MatchesNameOrEntry(botAI, u, tok))
            {
                match = true;
                break;
            }
        if (!match)
            continue;
        if (bossUnit && bossUnit->GetExactDist2d(u) > _maxDistToBoss)
            continue;
        ++count;
    }

    bool aliveEnough = (count >= _minCount);
    return _present ? aliveEnough : !aliveEnough;
}

// ---------------------------------------------------------------------------
// member_dead (triggers OT emergency pickup & coordinated Battle Rez)
// ---------------------------------------------------------------------------
void JsonMemberDeadTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _which = JsonKv(qual, "which", "maintank");
    _role = JsonKv(qual, "role");
    _klass = JsonKv(qual, "class");
    _boss = JsonKv(qual, "boss");
    _bossAura = JsonKv(qual, "aura");
    _auraPresent = (JsonKv(qual, "has", "1") != "0");
}

bool JsonMemberDeadTrigger::IsActive()
{
    if (!RoleMatches(botAI, bot, _role))
        return false;
    if (!ClassMatches(bot, _klass))
        return false;

    if (!_bossAura.empty() && !_boss.empty())
    {
        Unit* bossU = FindBossUnit(botAI, context, _boss, false);
        if (!bossU)
            bossU = FindBossUnit(botAI, context, _boss, true);
        if (!bossU)
            return false;
        bool hasAura = botAI->HasAura(_bossAura, bossU);
        if (!hasAura)
        {
            Spell* sp = bossU->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!sp)
                sp = bossU->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
            if (sp && sp->GetSpellInfo() && botAI->EqualLowercaseName(sp->GetSpellInfo()->SpellName[0], _bossAura))
                hasAura = true;
        }
        if (hasAura != _auraPresent)
            return false;
    }

    GuidVector members = AI_VALUE(GuidVector, "group members");
    for (ObjectGuid const& g : members)
    {
        Unit* u = botAI->GetUnit(g);
        Player* p = u ? u->ToPlayer() : nullptr;
        if (!p || p->IsAlive())
            continue;
        if (p->GetMapId() != bot->GetMapId() || p->GetInstanceId() != bot->GetInstanceId())
            continue;
        if (_which == "maintank")
        {
            if (botAI->IsMainTank(p))
                return true;
        }
        else if (_which == "offtank")
        {
            if (botAI->IsAssistTank(p))
                return true;
        }
        else if (_which == "any_tank")
        {
            if (botAI->IsTank(p))
                return true;
        }
        else if (_which == "healer")
        {
            if (botAI->IsHeal(p))
                return true;
        }
        else // "any"
        {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// json scoped (internal per-file boss-scope wrapper)
// ---------------------------------------------------------------------------
void JsonScopedTrigger::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    std::string::size_type sep = qual.find('\x1f');
    if (sep == std::string::npos)
    {
        _boss.clear();
        _innerName = qual;
    }
    else
    {
        _boss = qual.substr(0, sep);
        _innerName = qual.substr(sep + 1);
    }
}

Trigger* JsonScopedTrigger::Inner()
{
    if (!_resolved)
    {
        _inner = _innerName.empty() ? nullptr : context->GetTrigger(_innerName);
        _resolved = true;
    }
    return _inner;
}

bool JsonScopedTrigger::IsActive()
{
    if (!JsonBossActive(botAI, context, bot, _boss))
        return false;
    Trigger* in = Inner();
    bool active = in && in->IsActive();
    if (active && RaidJsonMode::instance().IsTelemetryEnabled())
        RaidJsonMode::instance().RecordTriggerHit(_boss, _innerName);
    return active;
}

std::vector<NextAction> JsonScopedTrigger::getHandlers()
{
    Trigger* in = Inner();
    return in ? in->getHandlers() : std::vector<NextAction>();
}

void JsonScopedTrigger::Reset()
{
    if (Trigger* in = Inner())
        in->Reset();
}

Unit* JsonScopedTrigger::GetTarget()
{
    Trigger* in = Inner();
    return in ? in->GetTarget() : Trigger::GetTarget();
}

Value<Unit*>* JsonScopedTrigger::GetTargetValue()
{
    Trigger* in = Inner();
    return in ? in->GetTargetValue() : Trigger::GetTargetValue();
}

std::string const JsonScopedTrigger::GetTargetName()
{
    Trigger* in = Inner();
    return in ? in->GetTargetName() : Trigger::GetTargetName();
}
