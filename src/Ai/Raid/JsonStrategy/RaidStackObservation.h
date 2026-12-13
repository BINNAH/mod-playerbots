#ifndef RAID_STACK_OBSERVATION_H
#define RAID_STACK_OBSERVATION_H

#include <atomic>

#include "MovementObservation.h"

class Player;

// Optional Lab sink. Never retain the player or use the observation to select an action.
struct RaidStackObservation
{
    float x;
    float y;
    float z;
    float radius;
    bool hasZ;
    bool hold;
    enum class Result
    {
        AlreadyInside,
        MoveTrue,
        MovingOnly,
        MoveFalse
    } result;
    MovementDispatch dispatch{};

    using Sink = void (*)(Player*, RaidStackObservation const&);
    inline static std::atomic<Sink> observer{nullptr};
};

#endif
