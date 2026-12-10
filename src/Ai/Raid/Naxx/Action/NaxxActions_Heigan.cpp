/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NaxxActions.h"
#include "NaxxBossHelper.h"
#include "Playerbots.h"
#include "Timer.h"

namespace
{
    constexpr float kSafeSpotsXY[8] = {
        2756.0f, -3704.0f,  // section 0
        2762.3f, -3684.6f,  // section 1
        2775.5f, -3674.4f,  // section 2
        2794.9f, -3668.1f,  // section 3
    };
    constexpr float kSafeSpotZ = 276.54f;

    constexpr uint8 kPattern[6] = { 3, 2, 1, 0, 1, 2 };

    constexpr uint32 kSlowFirstEruptionDelayMs = 15000;
    constexpr uint32 kSlowEruptionIntervalMs = 10000;
    constexpr uint32 kFastFirstEruptionDelayMs = 7000;
    constexpr uint32 kFastEruptionIntervalMs = 4000;

    constexpr float kInPositionTolerance = 5.0f;

    constexpr float kPlatformX = 2795.52f;
    constexpr float kPlatformY = -3705.23f;
    constexpr float kPlatformZ = 274.88f;
    constexpr float kPlatformTolerance = 3.0f;

    constexpr uint32 kSlowPhaseLengthMs = 90000;
    constexpr uint32 kPreDanceLeadMs = 8000;

    uint8 ComputeSafeSectionAt(uint32 phase_start_ms, uint32 now, bool fast_phase)
    {
        uint32 first_delay = fast_phase ? kFastFirstEruptionDelayMs : kSlowFirstEruptionDelayMs;
        uint32 interval = fast_phase ? kFastEruptionIntervalMs : kSlowEruptionIntervalMs;

        uint32 elapsed = now - phase_start_ms;
        uint32 k;
        if (elapsed < first_delay)
            k = 0;
        else
            k = (elapsed - first_delay) / interval + 1;
        return kPattern[k % 6];
    }
}

bool HeiganFollowMasterAction::Execute(Event /*event*/)
{
    Player* master = botAI->GetMaster();
    if (!master || !master->IsInWorld() || master->isDead())
        return false;

    if (bot->GetMapId() != master->GetMapId())
        return false;

    bot->CastStop();

    return MoveTo(master->GetMapId(), master->GetPositionX(), master->GetPositionY(),
                  master->GetPositionZ(), false, false, false, false,
                  MovementPriority::MOVEMENT_COMBAT);
}

bool HeiganPlatformAction::Execute(Event /*event*/)
{
    uint32 now = getMSTime();

    constexpr uint32 kStaleStateGapMs = 30000;
    bool fresh = (slow_phase_start_ms == 0);
    bool long_gap = (last_seen_ms != 0) && (now - last_seen_ms > kStaleStateGapMs);
    if (fresh || long_gap)
        slow_phase_start_ms = now;
    last_seen_ms = now;

    if (!PlayerbotAI::IsTank(bot) && (now - slow_phase_start_ms) >= kSlowPhaseLengthMs - kPreDanceLeadMs)
    {
        uint8 section = ComputeSafeSectionAt(slow_phase_start_ms, now, /*fast_phase=*/false);
        float x = kSafeSpotsXY[section * 2];
        float y = kSafeSpotsXY[section * 2 + 1];
        if (!bot->IsWithinDist2d(x, y, kInPositionTolerance))
        {
            bot->CastStop();
            MoveTo(bot->GetMapId(), x, y, kSafeSpotZ, false, false, false, false,
                   MovementPriority::MOVEMENT_COMBAT);
        }
        return true;
    }

    if (bot->IsWithinDist2d(kPlatformX, kPlatformY, kPlatformTolerance))
        return false;

    MoveTo(bot->GetMapId(), kPlatformX, kPlatformY, kPlatformZ, false, false, false,
           false, MovementPriority::MOVEMENT_COMBAT);
    return true;
}

uint8 HeiganDanceAction::ComputeSafeSection(uint32 now) const
{
    return ComputeSafeSectionAt(phase_start_ms, now, fast_phase);
}

bool HeiganDanceAction::Execute(Event /*event*/)
{
    Unit* heigan = AI_VALUE2(Unit*, "find target", "heigan the unclean");
    if (!heigan)
        return false;

    uint32 now = getMSTime();
    bool is_fast_now = HeiganIsFastDancing(botAI, heigan);

    constexpr uint32 kStaleStateGapMs = 30000;
    bool phase_changed = (phase_start_ms != 0) && (is_fast_now != fast_phase);
    bool fresh = (phase_start_ms == 0);
    bool long_gap = (last_seen_ms != 0) && (now - last_seen_ms > kStaleStateGapMs);
    if (phase_changed || fresh || long_gap)
    {
        phase_start_ms = now;
        fast_phase = is_fast_now;
    }
    last_seen_ms = now;

    uint8 section = ComputeSafeSection(now);
    float x = kSafeSpotsXY[section * 2];
    float y = kSafeSpotsXY[section * 2 + 1];

    if (bot->IsWithinDist2d(x, y, kInPositionTolerance))
    {
        if (fast_phase)
        {
            bot->CastStop();
            return true;
        }
        return false;
    }

    bot->CastStop();
    MoveTo(bot->GetMapId(), x, y, kSafeSpotZ, false, false, false, false,
           MovementPriority::MOVEMENT_COMBAT);
    return true;
}
