/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ARENA_PILLAR_H
#define PLAYERBOTS_ARENA_PILLAR_H

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

#include "ArenaFocus.h"
#include "MovementActions.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "RaidDecisionTrace.h"
#include "Timer.h"
#include "Trigger.h"

namespace ArenaCover
{
inline bool Enabled(ArenaFocus::Pressure const& view)
{
    return view.Settings.Enabled && view.Settings.UsePillars && view.HasCaster && view.Pillars &&
           !view.Pillars->empty();
}

inline bool Casting(Player* bot)
{
    return bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) || bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
}

inline bool NeedsAngle(Player* bot, ArenaFocus::Pressure const& view)
{
    Player* ally = view.Partner;
    if (!view.Settings.Enabled || !ally || !ally->IsAlive() || (ally->IsFullHealth() && !ally->IsInCombat()))
        return false;

    constexpr float healRange = 39.0f;
    return bot->GetExactDist(ally) > healRange || !bot->IsWithinLOSInMap(ally);
}

class LostAngleTrigger : public Trigger
{
public:
    explicit LostAngleTrigger(PlayerbotAI* ai) : Trigger(ai, "arena lost healing angle") {}
    bool IsActive() override { return NeedsAngle(bot, ArenaFocus::Observe(bot)); }
};

class RecoverAngleAction : public MovementAction
{
public:
    explicit RecoverAngleAction(PlayerbotAI* ai) : MovementAction(ai, "arena recover angle") {}
    bool isUseful() override
    {
        return !Casting(bot) && botAI->CanMove() && NeedsAngle(bot, ArenaFocus::Observe(bot)) &&
               (!_lastMove || GetMSTimeDiffToNow(_lastMove) >= 1200);
    }

    bool Execute(Event) override
    {
        auto const view = ArenaFocus::Observe(bot);
        if (!NeedsAngle(bot, view))
            return false;

        Player* ally = view.Partner;
        PathGenerator path(bot);
        if (!path.CalculatePath(ally->GetPositionX(), ally->GetPositionY(), ally->GetPositionZ()) ||
            path.GetPathType() != PATHFIND_NORMAL)
            return false;

        // Stop at the first healing angle with room for the partner to keep moving.
        for (auto const& p : path.GetPath())
        {
            if (ally->GetExactDist(p.x, p.y, p.z) > view.Settings.MaxPartnerDistance ||
                !ally->IsWithinLOS(p.x, p.y, p.z))
                continue;

            if (!MoveTo(bot->GetMapId(), p.x, p.y, p.z, false, false, true, true, MovementPriority::MOVEMENT_FORCED))
                return false;

            _lastMove = getMSTime();
            return true;
        }
        return false;
    }

private:
    uint32 _lastMove = 0;
};

inline bool SeekCover(Player* bot, ArenaFocus::Pressure const& view)
{
    // A healthy healer left in a duel still needs a chance to finish the game.
    return Enabled(view) && ((view.Partner && view.Partner->IsAlive()) || view.LivingEnemies > 1 ||
                             bot->GetHealthPct() < 75.0f || view.Attacker);
}

class ExposedTrigger : public Trigger
{
public:
    explicit ExposedTrigger(PlayerbotAI* ai) : Trigger(ai, "arena exposed") {}
    bool IsActive() override
    {
        auto const view = ArenaFocus::Observe(bot);
        return SeekCover(bot, view) && view.Caster;
    }
};

class PillarAction : public MovementAction
{
public:
    explicit PillarAction(PlayerbotAI* ai) : MovementAction(ai, "arena pillar") {}

    bool isUseful() override
    {
        if (Casting(bot) || !botAI->CanMove())
            return false;

        auto const view = ArenaFocus::Observe(bot);
        if (!SeekCover(bot, view) || !view.Caster || NeedsAngle(bot, view))
            return false;

        // A path can turn around a corner. Let the spline finish before choosing the next side.
        if (_lastRoute && (bot->isMoving() || GetMSTimeDiffToNow(_lastRoute) < 900))
            return false;

        return true;
    }

    bool Execute(Event) override
    {
        auto const view = ArenaFocus::Observe(bot);
        if (!SeekCover(bot, view) || !view.Caster)
            return false;

        Player* ally = view.Partner && view.Partner->IsAlive() ? view.Partner : nullptr;
        std::vector<Corner> options;
        for (auto const& pillar : *view.Pillars)
            AddCorners(view, pillar, ally, options);

        std::sort(options.begin(), options.end(), [](auto const& a, auto const& b) { return a.Cost < b.Cost; });
        for (auto const& goal : options)
        {
            PathGenerator path(bot);
            if (!path.CalculatePath(goal.X, goal.Y, goal.Z) || path.GetPathType() != PATHFIND_NORMAL ||
                path.GetPath().empty() || path.getPathLength() > MaxRoute)
                continue;

            if (ally && ally->GetHealthPct() < 85.0f && bot->IsWithinLOSInMap(ally) &&
                std::any_of(path.GetPath().begin(), path.GetPath().end(),
                            [&](auto const& point) { return !ally->IsWithinLOS(point.x, point.y, point.z); }))
                continue;

            RaidTrace::Note("escape", "pillar", {}, view.Caster, int(bot->GetPositionX() * 100),
                            int(bot->GetPositionY() * 100), int(bot->GetExactDist(view.Caster) * 100));
            if (!MoveTo(bot->GetMapId(), goal.X, goal.Y, goal.Z, false, false, true, true,
                        MovementPriority::MOVEMENT_COMBAT))
                return false;

            _lastRoute = getMSTime();
            return true;
        }
        RaidTrace::Note("hold", "arena pillar", options.empty() ? "no_healing_angle" : "no_pillar_path");
        return false;
    }

private:
    static constexpr float MaxRoute = 46.0f;
    struct Corner
    {
        float X, Y, Z, Cost;
    };

    void AddCorners(ArenaFocus::Pressure const& view, ArenaFocus::Pillar const& pillar, Player* ally,
                    std::vector<Corner>& options) const
    {
        if (bot->GetExactDist2d(pillar.X, pillar.Y) > MaxRoute + pillar.Radius)
            return;

        // Only plan from a currently visible threat. Sample both shoulders of the pillar's shadow.
        constexpr float increment = std::numbers::pi_v<float> / 18.0f;
        float const behind = view.Caster->GetAbsoluteAngle(pillar.X, pillar.Y);
        for (int side = -6; side <= 6; ++side)
        {
            float const angle = behind + side * increment;
            float const x = pillar.X + pillar.Radius * std::cos(angle);
            float const y = pillar.Y + pillar.Radius * std::sin(angle);
            float z = bot->GetPositionZ();
            float const distance = bot->GetExactDist2d(x, y);
            if (distance < 1.0f || distance > MaxRoute)
                continue;

            bot->UpdateAllowedPositionZ(x, y, z);
            if (view.Caster->IsWithinLOS(x, y, z))
                continue;

            float const partnerDistance = ally ? ally->GetExactDist(x, y, z) : 0.0f;
            if (ally && (partnerDistance > view.Settings.MaxPartnerDistance || !ally->IsWithinLOS(x, y, z)))
                continue;

            float const cost = distance + 0.25f * partnerDistance + 0.5f * std::abs(side);
            options.push_back({x, y, z, cost});
        }
    }

    uint32 _lastRoute = 0;
};
}  // namespace ArenaCover

#endif
