/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NaxxActions.h"
#include "ObjectGuid.h"
#include "Playerbots.h"

#include <limits>

bool NothAddTankAction::Execute(Event /*event*/)
{
    if (!PlayerbotAI::IsAssistTankOfIndex(bot, 0))
        return false;

    GuidVector attackers = AI_VALUE(GuidVector, "attackers");
    std::vector<Unit*> adds;
    for (ObjectGuid const& guid : attackers)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && NothAddEntries::IsNothAdd(unit->GetEntry()))
            adds.push_back(unit);
    }
    if (adds.empty())
        return false;

    float rallyX = 2684.94f, rallyY = -3502.53f, rallyZ = 261.31f;
    Unit* mt = AI_VALUE(Unit*, "main tank");
    if (mt && mt->IsAlive() && mt != bot)
    {
        rallyX = mt->GetPositionX();
        rallyY = mt->GetPositionY();
        rallyZ = mt->GetPositionZ();
    }
    else if (Unit* noth = AI_VALUE2(Unit*, "find target", "noth the plaguebringer"))
    {
        rallyX = noth->GetPositionX();
        rallyY = noth->GetPositionY();
        rallyZ = noth->GetPositionZ();
    }

    Unit* loose = nullptr;
    Unit* nearest = nullptr;
    float looseDist = std::numeric_limits<float>::max();
    float nearestDist = std::numeric_limits<float>::max();
    for (Unit* add : adds)
    {
        float dist = bot->GetExactDist2d(add);
        if (dist < nearestDist)
        {
            nearestDist = dist;
            nearest = add;
        }

        Unit* victim = add->GetVictim();
        bool heldByTank = victim && victim->ToPlayer() && PlayerbotAI::IsTank(victim->ToPlayer());
        if (!heldByTank && dist < looseDist)
        {
            looseDist = dist;
            loose = add;
        }
    }

    Unit* target = loose ? loose : nearest;
    if (!target)
        return false;

    if (bot->GetVictim() != target)
        return Attack(target);

    if (target->GetVictim() != bot)
        return botAI->DoSpecificAction("taunt spell", Event(), true);

    if (bot->GetExactDist2d(rallyX, rallyY) > 5.0f)
        return MoveTo(NAXX_MAP_ID, rallyX, rallyY, rallyZ, false, false, false, false,
                      MovementPriority::MOVEMENT_COMBAT);

    return false;
}
