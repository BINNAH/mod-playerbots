/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CurrentTargetValue.h"
#include "Playerbots.h"
#include "RaidDecisionTrace.h"

Unit* CurrentTargetValue::Get()
{
    if (selection.IsEmpty())
        return nullptr;

    Unit* unit = ObjectAccessor::GetUnit(*bot, selection);
    // if (unit && !bot->IsWithinLOSInMap(unit))
    //     return nullptr;

    return unit;
}

void CurrentTargetValue::Set(Unit* target)
{
    ObjectGuid const next = target ? target->GetGUID() : ObjectGuid::Empty;
    if (selection != next && RaidTrace::Active())
        RaidTrace::Note("target_write", {}, {}, target);

    selection = next;
}
