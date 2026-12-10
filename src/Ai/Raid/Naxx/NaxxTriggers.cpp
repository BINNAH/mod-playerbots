/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NaxxTriggers.h"
#include "NaxxSpellIds.h"
#include "Playerbots.h"
#include "Timer.h"
#include "Trigger.h"

bool MutatingInjectionMeleeTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "grobbulus");
    if (!boss)
        return false;

    return MutatingInjectionTrigger::IsActive() && !PlayerbotAI::IsRanged(bot);
}

bool MutatingInjectionRangedTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "grobbulus");
    if (!boss)
        return false;

    return MutatingInjectionTrigger::IsActive() && PlayerbotAI::IsRanged(bot);
}

bool AuraRemovedTrigger::IsActive()
{
    bool check = botAI->HasAura(name, bot, false, false, -1, true);
    bool ret = false;
    if (prev_check && !check)
        ret = true;

    prev_check = check;
    return ret;
}

bool MutatingInjectionRemovedTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "grobbulus");
    if (!boss)
        return false;

    return HasNoAuraTrigger::IsActive() && botAI->GetState() == BOT_STATE_COMBAT && PlayerbotAI::IsRanged(bot);
}

bool GrobbulusCloudTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "grobbulus");
    if (!boss)
        return false;

    if (!PlayerbotAI::IsMainTank(bot))
        return false;

    // bot->Yell("has aggro on " + boss->GetName() + " : " + to_string(AI_VALUE2(bool, "has aggro", "boss target")),
    // LANG_UNIVERSAL);
    if (!AI_VALUE2(bool, "has aggro", "boss target"))
        return false;

    uint32 now = getMSTime();
    bool poison_cloud_casting = false;
    if (boss->HasUnitState(UNIT_STATE_CASTING))
    {
        Spell* spell = boss->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell)
            spell = boss->GetCurrentSpell(CURRENT_CHANNELED_SPELL);

        if (spell)
            poison_cloud_casting = NaxxSpellIds::MatchesAnySpellId(spell->GetSpellInfo(), {NaxxSpellIds::PoisonCloud});

    }
    if (!poison_cloud_casting && last_cloud_ms != 0 && now - last_cloud_ms < CloudRotationDelayMs)
        return false;

    last_cloud_ms = now;
    return true;
}

bool HeiganFastDanceTrigger::IsActive()
{
    Unit* heigan = AI_VALUE2(Unit*, "find target", "heigan the unclean");
    if (!heigan)
        return false;

    return HeiganIsFastDancing(botAI, heigan);
}

bool HeiganSlowDancePlatformTrigger::IsActive()
{
    Unit* heigan = AI_VALUE2(Unit*, "find target", "heigan the unclean");
    if (!heigan)
        return false;

    if (PlayerbotAI::IsRanged(bot))
        return false;

    return !HeiganIsFastDancing(botAI, heigan);
}

bool HeiganSlowDanceRangedTrigger::IsActive()
{
    Unit* heigan = AI_VALUE2(Unit*, "find target", "heigan the unclean");
    if (!heigan)
        return false;

    if (!PlayerbotAI::IsRanged(bot))
        return false;

    return !HeiganIsFastDancing(botAI, heigan);
}

bool RazuviousTankTrigger::IsActive()
{
    Difficulty diff = bot->GetRaidDifficulty();
    if (diff == RAID_DIFFICULTY_10MAN_NORMAL)
        return helper.UpdateBossAI() && PlayerbotAI::IsTank(bot);

    return helper.UpdateBossAI() && bot->getClass() == CLASS_PRIEST;
}

bool RazuviousNontankTrigger::IsActive()
{
    Difficulty diff = bot->GetRaidDifficulty();
    if (diff == RAID_DIFFICULTY_10MAN_NORMAL)
        return helper.UpdateBossAI() && !(PlayerbotAI::IsTank(bot));

    return helper.UpdateBossAI() && !(bot->getClass() == CLASS_PRIEST);
}

bool FourHorsemenAttractorsTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.IsAttracter(bot);
}

bool FourHorsemenExceptAttractorsTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return !helper.IsAttracter(bot);
}

bool FourHorsemenVoidZoneTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.GetVoidZoneStandingIn(bot) != nullptr;
}

bool FourHorsemenHealerHighMarkTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    if (!PlayerbotAI::IsHeal(bot))
        return false;

    // Attractors can't leave — Lady/Sir AoE-punish the raid if their victim
    // ends up out of range.
    if (helper.IsAttracter(bot))
        return false;

    return helper.ShouldHealerBleedOffMark(bot);
}

bool FourHorsemenOpeningDefensiveTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.IsOpeningWindow();
}

bool FourHorsemenBackPhaseTrigger::IsActive()
{
    // Instance-gated rather than threat-gated (UpdateBossAI), so a front DPS
    // with no threat on the casters still flips into the back phase.
    if (!helper.EncounterEngaged() || !helper.FrontPairDead())
        return false;

    if (!bot->IsInCombat())
        return false;

    // Attractors keep soaking; healers keep their own positioning.
    if (helper.IsAttracter(bot) || PlayerbotAI::IsHeal(bot))
        return false;

    return true;
}

bool SapphironGroundTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.IsPhaseGround();
}

bool SapphironFlightTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.IsPhaseFlight();
}

// UpdateBossAI() is threat-gated (find target), so it stays false for the
// off-tanks/kiters who never touch Gluth — and the gluth actions (above all the
// slowdown that sends them to the SW chow ring) would never run for them. OR in
// the instance boss-state so the trigger is live for EVERY bot from the pull;
// the individual actions still self-gate (MT/ranged wait for aggro internally).
bool GluthTrigger::IsActive() { return helper.UpdateBossAI() || helper.GluthEngaged(); }

bool GluthMainTankMortalWoundTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    if (!PlayerbotAI::IsAssistTankOfIndex(bot, 0))
        return false;

    Unit* mt = AI_VALUE(Unit*, "main tank");
    if (!mt)
        return false;

    Aura* aura = NaxxSpellIds::GetAnyAura(mt, {NaxxSpellIds::MortalWound10, NaxxSpellIds::MortalWound25});
    if (!aura)
    {
        // Fallback to name for custom spell data.
        aura = botAI->GetAura("mortal wound", mt, false, true);
    }
    if (!aura || aura->GetStackAmount() < 5)
        return false;

    return true;
}

bool KelthuzadTrigger::IsActive() { return helper.UpdateBossAI(); }

bool AnubrekhanTrigger::IsActive() {
    Unit* boss = AI_VALUE2(Unit*, "find target", "anub'rekhan");
    if (!boss)
        return false;

    return true;
}

bool FaerlinaTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "grand widow faerlina");
    if (!boss)
        return false;

    return true;
}

bool MaexxnaTrigger::IsActive()
{
    Unit* boss = AI_VALUE2(Unit*, "find target", "maexxna");
    if (!boss)
        return false;

    return !PlayerbotAI::IsTank(bot);
}

bool MaexxnaWebWrapTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    if (!botAI->IsDps(bot))
        return false;

    return helper.GetClosestWebWrap() != nullptr;
}

// Shared gating for the pre-Web-Spray cooldown chain: the boss must be frenzied
// (sub-30%), a Web Spray must be imminent, and the main tank must be alive to
// protect. The first Web Spray fires at 40s, long before 30%, so this only ever
// triggers for the deadly frenzied sprays.
static bool MaexxnaPreWebSprayWindow(PlayerbotAI* botAI, MaexxnaBossHelper& helper)
{
    if (!helper.UpdateBossAI())
        return false;

    if (!helper.IsFrenzied() || !helper.WebSprayImminent())
        return false;

    Unit* mainTank = botAI->GetAiObjectContext()->GetValue<Unit*>("main tank")->Get();
    return mainTank && mainTank->IsInWorld() && mainTank->IsAlive();
}

bool MaexxnaPreWebSprayHandOfSacrificeTrigger::IsActive()
{
    if (bot->getClass() != CLASS_PALADIN || !PlayerbotAI::IsHeal(bot))
        return false;

    return MaexxnaPreWebSprayWindow(botAI, helper);
}

bool MaexxnaPreWebSprayGuardianSpiritTrigger::IsActive()
{
    if (bot->getClass() != CLASS_PRIEST || !PlayerbotAI::IsHeal(bot))
        return false;

    return MaexxnaPreWebSprayWindow(botAI, helper);
}

bool MaexxnaPreWebSprayTankDefensiveTrigger::IsActive()
{
    if (!botAI->IsMainTank(bot))
        return false;

    return MaexxnaPreWebSprayWindow(botAI, helper);
}

//bool PatchwerkTankTrigger::IsActive()
//{
//    Unit* boss = AI_VALUE2(Unit*, "find target", "patchwerk");
//    if (!boss)
//    {
//        return false;
//    }
//    return !PlayerbotAI::IsTank(bot) && !PlayerbotAI::IsRanged(bot);
//}
//
//bool PatchwerkRangedTrigger::IsActive()
//{
//    Unit* boss = AI_VALUE2(Unit*, "find target", "patchwerk");
//    if (!boss)
//    {
//        return false;
//    }
//    return !PlayerbotAI::IsTank(bot) && PlayerbotAI::IsRanged(bot);
//}
//
//bool PatchwerkNonTankTrigger::IsActive()
//{
//    Unit* boss = AI_VALUE2(Unit*, "find target", "patchwerk");
//    if (!boss)
//    {
//        return false;
//    }
//    return !PlayerbotAI::IsTank(bot);
//}

bool LoathebTrigger::IsActive() { return helper.UpdateBossAI(); }

bool NothAddTankTrigger::IsActive()
{
    if (!botAI->IsAssistTankOfIndex(bot, 0))
        return false;

    // Ground phase: Noth is on the threat list and reachable by name.
    if (AI_VALUE2(Unit*, "find target", "noth the plaguebringer"))
        return true;

    // Balcony phase: Noth goes non-attackable and clears threat, so only the
    // adds remain in combat. Detect the encounter through them instead.
    GuidVector attackers = AI_VALUE(GuidVector, "attackers");
    for (ObjectGuid const& guid : attackers)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && NothAddEntries::IsNothAdd(unit->GetEntry()))
            return true;
    }
    return false;
}

bool ThaddiusPhasePetTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.IsPhasePet();
}

bool ThaddiusPhaseTransitionTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.IsPhaseTransition();
}

bool ThaddiusPhaseThaddiusTrigger::IsActive()
{
    if (!helper.UpdateBossAI())
        return false;

    return helper.IsPhaseThaddius();
}
