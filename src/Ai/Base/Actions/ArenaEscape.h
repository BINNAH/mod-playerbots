/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ARENA_ESCAPE_H
#define PLAYERBOTS_ARENA_ESCAPE_H

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

#include "ArenaFocus.h"
#include "ArenaPillar.h"
#include "MovementActions.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "RaidDecisionTrace.h"
#include "Timer.h"
#include "Trigger.h"

class ArenaPressureTrigger : public Trigger
{
public:
    explicit ArenaPressureTrigger(PlayerbotAI* ai) : Trigger(ai, "arena melee pressure") {}

    bool IsActive() override
    {
        auto const view = ArenaFocus::Observe(bot);
        return view.Settings.Enabled && view.Attacker;
    }
};

class ArenaEscapeAction : public MovementAction
{
public:
    explicit ArenaEscapeAction(PlayerbotAI* ai) : MovementAction(ai, "arena escape") {}

    bool isUseful() override
    {
        auto const view = ArenaFocus::Observe(bot);
        if (!view.Settings.Enabled || !view.Attacker)
            return false;

        if (!botAI->CanMove())
            return Hold("controlled");

        if (ArenaCover::Casting(bot))
            return Hold("casting");

        if (bot->isMoving())
            return Hold("moving");

        if (ArenaCover::Enabled(view) && !view.Caster)
            return Hold("in_cover");

        if (_lastStep && GetMSTimeDiffToNow(_lastStep) < view.Settings.RepeatMs)
            return Hold("recover");

        if (view.Attacker->HasUnitState(UNIT_STATE_CONTROLLED) || view.Attacker->IsPolymorphed())
            return Hold("attacker_cc");

        if (view.Partner && view.Partner->IsAlive() && view.Partner->GetVictim() == view.Attacker &&
            view.Partner->IsWithinMeleeRange(view.Attacker) && !view.Partner->HasUnitState(UNIT_STATE_CONTROLLED) &&
            bot->GetExactDist(view.Partner) <= view.Settings.PeelDistance && bot->IsWithinLOSInMap(view.Partner))
            return Hold("partner_peeling");

        return true;
    }

    bool Execute(Event) override
    {
        auto const view = ArenaFocus::Observe(bot);
        if (!view.Settings.Enabled || !view.Attacker)
            return false;

        auto const step = ChooseStep(view);
        if (!step)
            return Hold("no_safe_path");

        RaidTrace::Note("escape", step->Goal, {}, view.Attacker, int(bot->GetPositionX() * 100),
                        int(bot->GetPositionY() * 100), int(bot->GetExactDist(view.Attacker) * 100));
        if (!MoveTo(bot->GetMapId(), step->X, step->Y, step->Z, false, false, true, true,
                    MovementPriority::MOVEMENT_COMBAT))
            return false;

        _lastStep = getMSTime();
        _heading = step->Heading;
        return true;
    }

private:
    struct Step
    {
        float X, Y, Z, Heading, Score;
        char const* Goal;
    };

    static bool Hold(char const* reason)
    {
        RaidTrace::Note("hold", "arena escape", reason);
        return false;
    }

    std::optional<Step> ChooseStep(ArenaFocus::Pressure const& view) const
    {
        auto const& settings = view.Settings;
        Player* ally = view.Partner && view.Partner->IsAlive() ? view.Partner : nullptr;
        Player* attacker = view.Attacker;
        float const away = attacker->GetAbsoluteAngle(bot);
        float const toward = ally ? bot->GetAbsoluteAngle(ally) : away;
        float const initial = ally ? bot->GetExactDist2d(ally) : 0.0f;
        constexpr uint32 memoryMs = 8000;
        constexpr int directions = 12;
        bool const recent = _lastStep && GetMSTimeDiffToNow(_lastStep) < memoryMs;
        std::optional<Step> best;
        for (int i = 0; i < directions; ++i)
        {
            float const angle = toward + i * (2.0f * std::numbers::pi_v<float> / directions);
            float const alignment = std::cos(angle - away);
            float const continuity = recent ? std::cos(angle - _heading) : 0.0f;
            // Allow a sidestep around a pursuer between us and the partner. Avoid doubling back.
            if (alignment < -0.55f || continuity < -0.5f)
                continue;

            float const dx = settings.Step * std::cos(angle);
            float const dy = settings.Step * std::sin(angle);
            float const x = bot->GetPositionX() + dx;
            float const y = bot->GetPositionY() + dy;
            float z = bot->GetPositionZ();
            bot->UpdateAllowedPositionZ(x, y, z);
            float const remaining = ally ? ally->GetExactDist(x, y, z) : 0.0f;
            if (remaining > settings.MaxPartnerDistance || attacker->GetExactDist(x, y, z) <= settings.Contact ||
                (initial > settings.Step + settings.PeelDistance && remaining >= initial))
                continue;

            if (!bot->IsWithinLOS(x, y, z) || (ally && !ally->IsWithinLOS(x, y, z)))
                continue;

            // Prefer breaking the second enemy's sight. Without a partner, look ahead for nearby cover.
            bool const breaksSight = view.OtherEnemy && !view.OtherEnemy->IsWithinLOS(x, y, z);
            bool const cover = !ally && !bot->IsWithinLOS(x + 2.0f * dx, y + 2.0f * dy, z);
            float const bonus = breaksSight ? 1.0f : cover ? 0.5f : 0.0f;
            // Aim beside the partner. Scoring distance to their exact position makes us cross and reverse.
            float const spacing = ally ? std::abs(remaining - settings.PeelDistance) : 0.0f;
            float const score = settings.Step * (0.5f * alignment + 0.25f * continuity + bonus) - spacing;
            if (best && score <= best->Score)
                continue;

            PathGenerator path(bot);
            if (!path.CalculatePath(x, y, z) || path.GetPathType() != PATHFIND_NORMAL ||
                path.getPathLength() > settings.Step * 1.25f)
                continue;

            auto const& points = path.GetPath();
            if (points.empty() ||
                (ally && std::any_of(points.begin(), points.end(),
                                     [&](auto const& p) { return !ally->IsWithinLOS(p.x, p.y, p.z); })))
                continue;

            char const* goal = breaksSight ? "break_los" : cover ? "cover" : ally ? "partner" : "separate";
            best = Step{x, y, z, angle, score, goal};
        }
        return best;
    }

    uint32 _lastStep = 0;
    float _heading = 0.0f;
};

#endif
