/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RAID_EXECUTION_H
#define PLAYERBOTS_RAID_EXECUTION_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

class Action;
class Player;

namespace RaidExecution
{
inline bool IsTaunt(std::string_view name)
{
    return name == "taunt" || name == "dark command" || name == "hand of reckoning" || name == "growl";
}

// Grants last for the rest of this decision only. A winning emergency suspends the job.
// A subsequent decision must have a fresh trigger offer and a still-valid target.
struct Turn
{
    explicit Turn(Player* bot) : Bot(bot), Previous(Current) { Current = this; }
    ~Turn() { Current = Previous; }
    Turn(Turn const&) = delete;
    Turn& operator=(Turn const&) = delete;

    static Turn* For(Player* bot) { return Current && Current->Bot == bot ? Current : nullptr; }

    void Offer(Action* action) { Offers.push_back(action); }

    bool Offered(Action* action) const { return std::find(Offers.begin(), Offers.end(), action) != Offers.end(); }

    // A request alone says nothing about the live spline. Preserve only a verified point route.
    void ShareRoute(bool active, bool forced, float dx, float dy, float dz)
    {
        Travel = active && !forced && dx * dx + dy * dy + dz * dz < 1.0f;
    }

    bool Travel = false;

    bool BlocksSpacing(std::string_view source) const
    {
        return Defending &&
               (source.starts_with("enemy too close for spell") || source.starts_with("enemy too close for auto shot"));
    }

    struct Incoming
    {
        std::uint64_t Target;
        unsigned Remaining;
        float Amount;
    };
    bool CheckedHeals = false;
    std::vector<Incoming> Heals;

    bool Within(float x, float y, float extra = 0.0f) const
    {
        float r = Radius + extra;
        return !Defending || (x - X) * (x - X) + (y - Y) * (y - Y) <= r * r;
    }

    Player* Bot;
    Turn* Previous;
    std::vector<Action*> Offers;
    bool Focus = false;
    bool Channel = false;
    bool Defending = false;
    bool Recovery = false;
    bool AllowHealerRecovery = false;
    std::string_view ChannelName;
    unsigned Gap = 0;
    bool LocalTank = false;
    bool Coordinating = false;
    float X = 0.0f;
    float Y = 0.0f;
    float Radius = 0.0f;
    inline static thread_local Turn* Current = nullptr;
};

// Owner indices never depend on who is alive. Backups start after all primary slots.
inline int Holder(std::vector<bool> const& alive, int post, int posts)
{
    if (post < 1 || post > posts || posts > int(alive.size()))
        return -1;
    if (alive[post - 1])
        return post - 1;

    // Give each post its own line of relief. A new vacancy must not steal an existing backup.
    for (int i = posts + post - 1; i < int(alive.size()); i += posts)
        if (alive[i])
            return i;

    return -1;
}

// Switch only after a real crossing. An ordinary knockback should return to the old post.
inline bool Crossed(float home, float other, float radius)
{
    return other <= std::max(12.0f, radius * 2.0f) && home > other + std::max(20.0f, radius * 3.0f);
}

inline bool Pressure(float lowest, float mean, float drain, unsigned low, unsigned living, bool single)
{
    if (!living)
        return false;

    if (single)
        return lowest < 42.0f || (lowest < 60.0f && drain > 0.65f);

    return low >= std::min(2u, living) && (mean <= 55.0f || mean - 15.0f * drain < 45.0f);
}
}

#endif
