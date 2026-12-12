/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_GROUP_CONTROL_H
#define PLAYERBOTS_GROUP_CONTROL_H

#include "Player.h"
#include "SpellInfo.h"

namespace GroupControl
{
bool AtRisk(Player* bot, Position const& center, float radius, uint32 dispelMask = 0, float travelSeconds = 0.0f);
bool BlocksDispel(Player const* bot, Unit const* target, DispelType type);
bool BlocksDirectCast(Player* bot, SpellInfo const& spell, Unit const* target);
bool BlocksAreaCast(Player* bot, SpellInfo const& spell, Position const& destination);
void CheckFireTotem(Player* bot);

// Unit::IsInRaidWith resolves the charmer first. The player's actual group survives mind control.
inline bool IsControlledTeammate(Player const* bot, Unit const* target)
{
    return target && target != bot && target->IsPlayer() && target->IsCharmed() &&
           bot->IsInSameRaidWith(target->ToPlayer());
}

inline bool IsCovered(Unit const* target)
{
    return target->IsPolymorphed() || target->HasConfuseAura() || target->HasFearAura() || target->HasStunAura();
}

inline bool IsControlSpell(SpellInfo const& spell)
{
    return (spell.HasAttribute(SPELL_ATTR0_CU_AURA_CC) || spell.Mechanic == MECHANIC_POLYMORPH ||
            spell.HasAura(SPELL_AURA_MOD_ROOT)) &&
           !spell.HasAttribute(SPELL_ATTR0_CU_DIRECT_DAMAGE) && !spell.HasAura(SPELL_AURA_PERIODIC_DAMAGE) &&
           !spell.HasAura(SPELL_AURA_PERIODIC_LEECH) && !spell.HasAura(SPELL_AURA_PERIODIC_DAMAGE_PERCENT);
}
}  // namespace GroupControl

#endif
