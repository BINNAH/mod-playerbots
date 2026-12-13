/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RAID_FORECAST_H
#define PLAYERBOTS_RAID_FORECAST_H

#include <algorithm>
#include <cstdint>

namespace RaidForecast
{
struct Estimate
{
    float Pressure = 0;
    float Credit = 0;
    unsigned Deadline = 1500;

    bool NeedsFastHeal(float health) const
    {
        // A long cast risks losing two more hits. Retain the normal rotation without repeat pressure.
        return Pressure >= 15 && Rank(health) <= Pressure + 5;
    }

    float Rank(float health) const
    {
        // Keep a backup on endangered targets even if an earlier cast appears to cover the next hit.
        float const covered = std::min(Credit, health < 50 || Pressure > 0 ? 5.0f : 20.0f);
        return health + covered - Pressure;
    }
};

struct History
{
    unsigned Last = 0;
    unsigned Interval = 0;
    float Previous = 0;
    float Hit = 0;

    void Observe(unsigned now, float percent)
    {
        // Ignore chip damage and collapse simultaneous impacts into a single burst.
        if (percent < 8)
            return;

        unsigned const elapsed = now - Last;
        if (Hit && elapsed < 250)
        {
            Hit += percent;
            return;
        }

        Previous = Hit;
        Hit = percent;
        Interval = elapsed;
        Last = now;
    }

    Estimate Project(unsigned now) const
    {
        Estimate result;
        unsigned const age = now - Last;
        if (!Previous || Interval > 2400 || age >= std::min(Interval + 300, 2400u))
            return result;

        unsigned const next = Interval > age ? Interval - age : 0;
        if (next > result.Deadline)
            return result;

        result.Deadline = next;
        float const confidence = std::min(1.0f, float(Interval + 300 - age) / 300.0f);
        result.Pressure = confidence * std::min(35.0f, std::min(Hit, Previous));
        return result;
    }
};

inline void Credit(Estimate& estimate, unsigned remaining, float percent)
{
    if (remaining && remaining + 100 < estimate.Deadline)
        estimate.Credit += percent;
}
}  // namespace RaidForecast

#endif
