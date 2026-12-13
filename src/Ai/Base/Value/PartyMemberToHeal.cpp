/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyMemberToHeal.h"

#include "BattlegroundEY.h"
#include "BattlegroundWS.h"
#include "Group.h"
#include "HealthTriggers.h"
#include "JsonStrategyLoader.h"
#include "Playerbots.h"
#include "RaidDecisionTrace.h"
#include "RaidExecution.h"
#include "RaidForecast.h"
#include "ServerFacade.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "UnitScript.h"

namespace
{
std::string const PressureKey = "playerbots.raid.pressure";

struct RaidPressure final : DataMap::Base
{
    ObjectGuid GroupId;
    uint32 Instance = 0;
    uint32 MapId = 0;
    uint32 Epoch = 0;
    RaidForecast::History History;

    bool Matches(Player* player, Group* group) const
    {
        return GroupId == group->GetGUID() && Instance == player->GetInstanceId() && MapId == player->GetMapId() &&
               Epoch == RaidJsonMode::instance().PullEpoch();
    }
};

class RaidPressureScript final : public UnitScript
{
public:
    RaidPressureScript() : UnitScript("RaidPressureScript", true, {UNITHOOK_ON_DAMAGE, UNITHOOK_ON_UNIT_DEATH}) {}

    void OnDamage(Unit* /*attacker*/, Unit* victim, uint32& amount) override
    {
        Player* player = victim ? victim->ToPlayer() : nullptr;
        if (!amount || !player || !player->GetInstanceId() || !player->GetMaxHealth())
            return;

        Group* group = player->GetGroup();
        if (!group || !group->isRaidGroup() || !player->GetMap()->IsRaid())
            return;

        auto* state = player->CustomData.GetDefault<RaidPressure>(PressureKey);
        if (!state->Matches(player, group))
        {
            state->GroupId = group->GetGUID();
            state->Instance = player->GetInstanceId();
            state->MapId = player->GetMapId();
            state->Epoch = RaidJsonMode::instance().PullEpoch();
            state->History = {};
        }
        state->History.Observe(getMSTime(), 100.0f * amount / player->GetMaxHealth());
    }

    void OnUnitDeath(Unit* unit, Unit* /*killer*/) override
    {
        if (unit && unit->IsPlayer())
            unit->CustomData.Erase(PressureKey);
    }
};

// One snapshot per decision. Never carry a promise over to another update.
void SnapshotHeals(RaidExecution::Turn& turn, Group* group)
{
    turn.CheckedHeals = true;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* caster = ref->GetSource();
        if (!caster || caster == turn.Bot || !caster->IsInMap(turn.Bot) || !caster->IsAlive())
            continue;

        Spell* spell = caster->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell || spell->getState() != SPELL_STATE_PREPARING || spell->GetCastTimeRemaining() <= 0)
            continue;

        auto const* info = spell->GetSpellInfo();
        if (!info || info->IsChanneled() || info->Speed > 0.0f)
            continue;

        for (auto const& effect : info->Effects)
            if (effect.Effect == SPELL_EFFECT_HEAL && effect.BasePoints > 0 && !effect.IsTargetingArea())
            {
                // Base points only. Never count a bounce, tick, proc or speculative critical.
                turn.Heals.push_back({spell->m_targets.GetUnitTargetGUID().GetRawValue(),
                                      unsigned(spell->GetCastTimeRemaining()), float(effect.BasePoints)});
                break;
            }
    }
}

RaidForecast::Estimate EstimateHealth(Player* bot, Player* player, Group* group)
{
    RaidForecast::Estimate estimate;
    auto* turn = RaidExecution::Turn::For(bot);
    if (!turn || !group || !group->isRaidGroup() || !player || !player->IsAlive() || !player->IsInMap(bot) ||
        player->GetGroup() != group || !player->GetMaxHealth() || !RaidJsonMode::instance().IsEngaged(bot->GetGUID()))
        return estimate;

    if (auto* state = player->CustomData.Get<RaidPressure>(PressureKey); state && state->Matches(player, group))
        estimate = state->History.Project(getMSTime());

    if (!turn->CheckedHeals)
        SnapshotHeals(*turn, group);

    for (auto const& heal : turn->Heals)
        if (heal.Target == player->GetGUID().GetRawValue())
            RaidForecast::Credit(estimate, heal.Remaining, 100.0f * heal.Amount / player->GetMaxHealth());

    return estimate;
}
}  // namespace

void AddRaidPressureScript() { new RaidPressureScript(); }

bool PartyMemberBurstTrigger::IsActive()
{
    if (!RaidJsonMode::instance().IsEngaged(bot->GetGUID()) || !PlayerbotAI::IsHeal(bot))
        return false;

    Unit* target = GetTarget();
    Player* patient = target ? target->ToPlayer() : nullptr;
    return patient && EstimateHealth(bot, patient, bot->GetGroup()).NeedsFastHeal(patient->GetHealthPct());
}

class IsTargetOfHealingSpell : public SpellEntryPredicate
{
public:
    bool Check(SpellInfo const* spellInfo) override
    {
        for (uint8 i = 0; i < 3; ++i)
        {
            if (spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MECHANICAL)
                return true;
        }

        return false;
    }
};

Unit* PartyMemberToHeal::Calculate()
{
    IsTargetOfHealingSpell predicate;

    Group* group = bot->GetGroup();
    Battleground* bg = bot->GetBattleground();
    bool isWarsong = bg && bg->GetBgTypeID(true) == BATTLEGROUND_WS;
    ObjectGuid carrierGuid;
    if (isWarsong && bg->GetStatus() == STATUS_IN_PROGRESS && PlayerbotAI::IsHeal(bot))
        carrierGuid = static_cast<BattlegroundWS*>(bg)->GetFlagPickerGUID(bg->GetOtherTeamId(bot->GetTeamId()));
    if (!group)
        return bot;

    bool isRaid = group->isRaidGroup();
    MinValueCalculator calc(100);
    auto rank = [&](Player* player)
    {
        float const health = player->GetHealthPct();
        if (!isRaid || health >= 100.0f)
            return health;

        auto const estimate = EstimateHealth(bot, player, group);
        if (RaidTrace::Active() && (estimate.Pressure || estimate.Credit))
            RaidTrace::Note("forecast", "active", {}, player, int(health * 100), int(estimate.Pressure * 100),
                            int(estimate.Credit * 100));

        // Never make the only injured candidate ineligible on the strength of a pending heal.
        return std::clamp(estimate.Rank(health), 0.0f, std::max(health, 95.0f));
    };

    auto consider = [&](Unit* candidate, float score, RaidTrace::Text branch)
    {
        bool const improves = score < calc.minValue;
        bool const accepted = improves && Check(candidate);
        if (RaidTrace::Active())
            RaidTrace::Note("candidate", branch, accepted ? "best" : improves ? "check" : "score", candidate,
                            int(score * 100), int(calc.minValue * 100), isRaid);

        if (accepted)
            calc.probe(score, candidate);
    };
    auto choose = [](Unit* candidate, RaidTrace::Text branch)
    {
        RaidTrace::Note("choice", branch, {}, candidate);
        return candidate;
    };

    // If focus heal targets strategy is active, only heal those targets
    if (botAI->HasStrategy("focus heal targets", BOT_STATE_COMBAT))
    {
        std::list<ObjectGuid> const focusHealTargets =
            AI_VALUE(std::list<ObjectGuid>, "focus heal targets");

        for (ObjectGuid const& focusHealTarget : focusHealTargets)
        {
            Player* player = ObjectAccessor::FindPlayer(focusHealTarget);
            if (!player || !player->IsInWorld() || !player->IsAlive() || !player->IsInSameGroupWith(bot))
                continue;

            float health = rank(player);
            if (isRaid || health < sPlayerbotAIConfig.MediumHealth ||
                !IsTargetOfSpellCast(player, predicate))
            {
                float probeValue = 100.0f;
                if (player->GetDistance2d(bot) > sPlayerbotAIConfig.HealDistance)
                    probeValue = health + 30.0f;
                else
                    probeValue = health + player->GetDistance2d(bot) / 10.0f;

                consider(player, probeValue, "focus");
            }
        }

        return choose(static_cast<Unit*>(calc.param), "focus");
    }

    // Keep the normal triage path as fallback when nobody at this station needs help.
    if (auto* turn = RaidExecution::Turn::For(bot); turn && turn->Defending)
    {
        Player* local = nullptr;
        float worst = 98.0f;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* player = ref->GetSource();
            if (!player || !player->IsAlive() || !player->IsInMap(bot))
                continue;

            float const health = rank(player);
            char const* rejected = nullptr;
            if (health >= worst)
                rejected = "score";
            else if (!turn->Within(player->GetPositionX(), player->GetPositionY(), 16.0f))
                rejected = "outside";
            else if (bot->GetDistance(player) > sPlayerbotAIConfig.HealDistance)
                rejected = "distance";
            else if (!Check(player))
                rejected = "check";
            else if (!bot->IsWithinLOSInMap(player))
                rejected = "los";

            if (RaidTrace::Active())
                RaidTrace::Note("candidate", "station", rejected ? rejected : "best", player, int(health * 100),
                                int(worst * 100), isRaid);

            if (rejected)
                continue;

            local = player;
            worst = health;
        }

        if (local)
        {
            RaidTrace::Note("duty", "local heal", {}, local);
            return choose(local, "station");
        }
    }

    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* player = gref->GetSource();
        if (!player || player->IsGameMaster())
            continue;
        if (player && player->IsAlive())
        {
            float health = rank(player);
            if (isRaid || health < sPlayerbotAIConfig.MediumHealth || !IsTargetOfSpellCast(player, predicate))
            {
                float probeValue = 100.0f;
                if (player->GetDistance2d(bot) > sPlayerbotAIConfig.HealDistance)
                {
                    probeValue = health + 30.0f;
                }
                else
                {
                    probeValue = health + player->GetDistance2d(bot) / 10.0f;
                }
                constexpr float carrierPriority = 15.0f;
                if (!carrierGuid.IsEmpty() && player->GetGUID() == carrierGuid &&
                    player->GetHealthPct() < sPlayerbotAIConfig.MediumHealth &&
                    player->GetDistance2d(bot) <= sPlayerbotAIConfig.HealDistance && player->IsInWorld() &&
                    player->GetMap() == bot->GetMap())
                    probeValue -= carrierPriority;
                // delay Check player to here for better performance
                consider(player, probeValue, "group");
            }
        }

        Pet* pet = player->GetPet();
        if (pet && pet->IsAlive())
        {
            float health = ((Unit*)pet)->GetHealthPct();
            float probeValue = 100.0f;
            if (isRaid || health < sPlayerbotAIConfig.MediumHealth)
                probeValue = health + 30.0f;
            // delay Check pet to here for better performance
            consider(pet, probeValue, "pet");
        }

        Unit* charm = player->GetCharm();
        if (charm && charm->IsAlive())
        {
            float health = charm->GetHealthPct();
            float probeValue = 100.0f;
            if (isRaid || health < sPlayerbotAIConfig.MediumHealth)
                probeValue = health + 30.0f;
            // delay Check charm to here for better performance
            consider(charm, probeValue, "charm");
        }
    }
    return choose(static_cast<Unit*>(calc.param), "group");
}

bool PartyMemberToHeal::Check(Unit* player)
{
    // return player && player != bot && player->GetMapId() == bot->GetMapId() && player->IsInWorld() &&
    //     ServerFacade::instance().GetDistance2d(bot, player) < (player->IsPlayer() && PlayerbotAI::IsTank((Player*)player) ? 50.0f
    //     : 40.0f);
    if (player->GetMapId() != bot->GetMapId() || player->IsCharmed())
    {
        RaidTrace::Note("triage", "map/charm", {}, player);
        return false;
    }

    float const distance = bot->GetDistance2d(player);
    bool const inRange = distance < sPlayerbotAIConfig.HealDistance * 2;
    bool const visible = inRange && bot->IsWithinLOSInMap(player);
    if (RaidTrace::Active())
        RaidTrace::Note("triage", !inRange ? "distance" : visible ? "visible" : "los", {}, player, int(distance * 100));

    return visible;
}

Unit* HealerLowMana::Calculate()
{
    Group* group = bot->GetGroup();
    if (!group)
        return nullptr;

    MinValueCalculator calc(100);

    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* player = gref->GetSource();
        if (!player || player == bot)
            continue;
        if (player->IsGameMaster() || !player->IsAlive())
            continue;
        if (!PlayerbotAI::IsHeal(player))
            continue;

        float mana = player->GetPowerPct(POWER_MANA);
        if (mana < calc.minValue)
            calc.probe(mana, player);
    }

    return (Unit*)calc.param;
}

Unit* PartyMemberToProtect::Calculate()
{
    Group* group = bot->GetGroup();
    if (!group)
        return nullptr;

    constexpr float protectHealthPct = 30.0f;
    MinValueCalculator calc(protectHealthPct);

    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* player = gref->GetSource();
        if (!player || player == bot)
            continue;
        if (player->IsGameMaster() || !player->IsAlive())
            continue;
        if (player->HasAura(BG_WS_SPELL_WARSONG_FLAG) || player->HasAura(BG_WS_SPELL_SILVERWING_FLAG) ||
            player->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL))
            continue;

        float health = player->GetHealthPct();
        if (health < calc.minValue && player->IsInMap(bot) && !player->getAttackers().empty() &&
            !PlayerbotAI::IsTank(player) && Check(player))
            calc.probe(health, player);
    }

    return static_cast<Unit*>(calc.param);
}
