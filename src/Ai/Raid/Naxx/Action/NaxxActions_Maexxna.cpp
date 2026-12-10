/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NaxxActions.h"
#include "Playerbots.h"

bool MaexxnaAttackWebWrapAction::Execute(Event /*event*/)
{
    if (!helper.UpdateBossAI())
        return false;

    Unit* wrap = helper.GetClosestWebWrap();
    if (!wrap)
        return false;

    if (context->GetValue<Unit*>("current target")->Get() == wrap)
        return false;

    return Attack(wrap);
}
