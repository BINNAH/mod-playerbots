/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupControl.h"

#include "Group.h"
#include "JsonStrategyLoader.h"
#include "RaidCoordinator.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellMgr.h"

namespace
{
// A dispel on a converted ally can remove our own CC. Only try it when it can remove the charm.
bool CanFreeTeammate(Unit const* target, uint32 mask)
{
    for (AuraType type : {SPELL_AURA_MOD_CHARM, SPELL_AURA_AOE_CHARM, SPELL_AURA_MOD_POSSESS})
        for (AuraEffect const* effect : target->GetAuraEffectsByType(type))
        {
            SpellInfo const* charm = effect->GetSpellInfo();
            if (charm->Dispel != DISPEL_NONE && (charm->GetDispelMask() & mask) && !charm->IsPassive() &&
                !charm->HasAttribute(SPELL_ATTR0_NO_IMMUNITIES))
                return true;
        }

    return false;
}

bool RejectGroupCast(Player* bot, SpellInfo const& spell, char const* reason)
{
    if (RaidJsonMode::instance().IsTelemetryEnabled())
    {
        std::string const name = spell.SpellName[0] ? spell.SpellName[0] : std::to_string(spell.Id);
        RaidCoordinatorMgr::instance().GetFor(bot).RecordActionOutcome("protect_cc:" + name, reason);
    }

    return true;
}

float ChainReach(SpellInfo const& spell, SpellEffectInfo const& effect)
{
    // Match the search envelope in Spell::SearchChainTargets, including per-spell overrides.
    float const defaultJump = spell.DmgClass == SPELL_DAMAGE_CLASS_RANGED ? 7.5f : 10.0f;
    float const jump = spell.JumpDistance > 0.0f ? spell.JumpDistance : defaultJump;
    bool const bounces = spell.HasAttribute(SPELL_ATTR4_BOUNCY_CHAIN_MISSILES) ||
                         spell.DmgClass == SPELL_DAMAGE_CLASS_MAGIC || spell.DmgClass == SPELL_DAMAGE_CLASS_NONE;
    return bounces ? jump * (effect.ChainTarget - 1) : jump;
}
}  // namespace

bool GroupControl::BlocksDispel(Player const* bot, Unit const* target, DispelType type)
{
    return IsControlledTeammate(bot, target) && !CanFreeTeammate(target, SpellInfo::GetDispelMask(type));
}

bool GroupControl::BlocksDirectCast(Player* bot, SpellInfo const& spell, Unit const* target)
{
    if (!IsControlledTeammate(bot, target))
        return false;

    if (spell.HasEffect(SPELL_EFFECT_DISPEL))
    {
        for (SpellEffectInfo const& effect : spell.GetEffects())
            if (effect.IsEffect(SPELL_EFFECT_DISPEL) &&
                CanFreeTeammate(target, SpellInfo::GetDispelMask(DispelType(effect.MiscValue))))
                return false;

        return RejectGroupCast(bot, spell, "dispel");
    }

    if (!IsControlSpell(spell))
        return RejectGroupCast(bot, spell, "direct");

    if (IsCovered(target))
        return RejectGroupCast(bot, spell, "covered");

    // Reassigning a single-target control spell frees its previous target, even at another rank.
    if (spell.IsSingleTarget())
    {
        for (Aura const* aura : bot->GetSingleCastAuras())
        {
            Unit const* previous = aura->GetOwner()->ToUnit();
            if (previous == target || !IsControlledTeammate(bot, previous))
                continue;

            SpellInfo const* active = aura->GetSpellInfo();
            if (spell.IsRankOf(active) || (spell.GetSpellSpecific() == SPELL_SPECIFIC_MAGE_POLYMORPH &&
                                           active->GetSpellSpecific() == SPELL_SPECIFIC_MAGE_POLYMORPH))
                return RejectGroupCast(bot, spell, "maintain");
        }
    }

    return false;
}

bool GroupControl::AtRisk(Player* bot, Position const& center, float radius, uint32 dispelMask, float travelSeconds)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || !bot->IsInMap(member) || !member->IsAlive() || !IsControlledTeammate(bot, member))
            continue;

        float const travel = travelSeconds > 0.0f ? travelSeconds * member->GetSpeed(MOVE_RUN) : 0.0f;
        if (!member->IsWithinDist3d(&center, radius + travel))
            continue;

        if (!dispelMask || !CanFreeTeammate(member, dispelMask))
            return true;
    }

    return false;
}

bool GroupControl::BlocksAreaCast(Player* bot, SpellInfo const& spell, Position const& destination)
{
    if (!bot->GetGroup())
        return false;

    for (SpellEffectInfo const& effect : spell.GetEffects())
    {
        if (!effect.IsEffect())
            continue;

        // Channels such as Mind Sear deliver area damage through a separate periodic spell.
        if (effect.ApplyAuraName == SPELL_AURA_PERIODIC_TRIGGER_SPELL && effect.TriggerSpell && spell.IsChanneled())
        {
            SpellInfo const* pulse = sSpellMgr->GetSpellInfo(effect.TriggerSpell);
            if (pulse && !pulse->IsChanneled() && pulse->HasAttribute(SPELL_ATTR0_CU_DIRECT_DAMAGE) &&
                BlocksAreaCast(bot, *pulse, destination))
                return true;
        }

        bool const chain = effect.ChainTarget > 1;
        bool const ground = effect.IsEffect(SPELL_EFFECT_PERSISTENT_AREA_AURA);
        if (!chain && !ground && !effect.IsTargetingArea())
            continue;

        // Pure stat debuffs and dummy utility effects have no damaging area component.
        if (effect.IsEffect(SPELL_EFFECT_DUMMY) ||
            (effect.IsEffect(SPELL_EFFECT_APPLY_AURA) && effect.ApplyAuraName == SPELL_AURA_MOD_ATTACK_POWER))
            continue;

        bool const dispel = effect.IsEffect(SPELL_EFFECT_DISPEL);
        if (!dispel && effect.TargetA.GetCheckType() != TARGET_CHECK_ENEMY &&
            effect.TargetB.GetCheckType() != TARGET_CHECK_ENEMY && (!ground || spell.IsPositive()))
            continue;

        // A caster-origin area can have a selected enemy whose position is unrelated to the effect.
        SpellImplicitTargetInfo const& area = effect.TargetB.IsArea() ? effect.TargetB : effect.TargetA;
        bool const fromCaster = chain ? spell.HasAttribute(SPELL_ATTR2_CHAIN_FROM_CASTER)
                                      : effect.TargetA.GetTarget() == TARGET_DEST_CASTER ||
                                            area.GetReferenceType() == TARGET_REFERENCE_TYPE_SRC ||
                                            area.GetReferenceType() == TARGET_REFERENCE_TYPE_CASTER;
        Position const& center = fromCaster ? static_cast<Position const&>(*bot) : destination;
        float radius = chain ? ChainReach(spell, effect) : effect.CalcRadius(bot);
        if (radius <= 0.0f)
            continue;

        // Spell::SelectImplicitAreaTargets and SelectImplicitConeTargets add movement leeway.
        if (!chain && (area.GetTarget() == TARGET_UNIT_SRC_AREA_ENEMY ||
                       area.GetSelectionCategory() == TARGET_SELECT_CATEGORY_CONE))
            radius += bot->GetLeewayBonusRadius();

        uint32 const mask = dispel ? SpellInfo::GetDispelMask(DispelType(effect.MiscValue)) : 0;
        // Leave one global cooldown of running room around damage that cannot be recalled.
        constexpr float groundLeadSeconds = 1.5f;
        if (AtRisk(bot, center, radius, mask, ground ? groundLeadSeconds : 0.0f))
            return RejectGroupCast(bot, spell, dispel ? "area_dispel" : (chain ? "chain" : "area"));
    }

    return false;
}
