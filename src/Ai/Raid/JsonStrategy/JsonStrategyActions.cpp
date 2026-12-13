#include "JsonStrategyActions.h"

#include "CellImpl.h"
#include "CharmInfo.h"
#include "Config.h"            // sConfigMgr -- RaidJson.Debug gate for the climb log
#include "Creature.h"
#include "DynamicObject.h"
#include "GameObject.h"
#include "GameObjectModel.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "GroupControl.h"
#include "JsonStrategyLoader.h"  // RaidJsonMode (pull-epoch -- fresh-pull latch reset)
#include "JsonStrategyShapeUtil.h"
#include "JsonStrategyTriggers.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "PathGenerator.h"
#include "Playerbots.h"
#include "RaidCoordinator.h"
#include "RaidDecisionTrace.h"
#include "RaidExecution.h"
#include "RaidRelay.h"
#include "RaidRoute.h"
#include "RaidStackObservation.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

// ---------------------------------------------------------------------------
// orbit_point
// ---------------------------------------------------------------------------
void JsonOrbitPointAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _valid = false;

    float x = 0.0f, y = 0.0f, r = 40.0f;
    unsigned int segments = 16;
    int cw = 1;
    unsigned int interval = 0;
    int parsed = std::sscanf(qual.c_str(), "%f,%f,%f,%u,%d,%u", &x, &y, &r, &segments, &cw, &interval);
    if (parsed < 4 || segments == 0)
        return;

    center_x = x;
    center_y = y;
    radius = r;
    intervals = segments;
    clockwise = (cw != 0);
    _stepIntervalMs = (parsed >= 6) ? interval : 0u;
    _kiteTargets = JsonSplit(JsonKv(qual, "kite"), ',');
    _clearance = std::strtof(JsonKv(qual, "clearance").c_str(), nullptr);
    _maxDeviation = std::strtof(JsonKv(qual, "deviation").c_str(), nullptr);
    if (!_kiteTargets.empty() &&
        (_stepIntervalMs || _clearance <= 0.0f || _maxDeviation <= 0.0f || _maxDeviation >= radius))
        return;

    // A re-qualify (reload with edited params) is a fresh action — drop the clock.
    _lastStepMs = 0;
    _curWp = 0;
    _haveCurWp = false;

    waypoints.clear();
    for (uint32 i = 0; i < intervals; ++i)
    {
        float angle = 2.0f * (float)M_PI * i / intervals;
        waypoints.push_back(std::make_pair(center_x + std::cos(angle) * radius,
                                           center_y + std::sin(angle) * radius));
    }
    call_counters = 0;
    _valid = true;
}

uint32 JsonOrbitPointAction::GetCurrWaypoint()
{
    // Continuous (default): look 2 segments ahead on dense rings (>=12 segments)
    // so the kiting tank always sprints along a clean forward tangent without
    // decelerating at close waypoints.
    uint32 lookAhead = (_stepIntervalMs == 0 && intervals >= 12) ? 2u : 1u;
    uint32 step = clockwise ? lookAhead : (intervals - lookAhead);

    if (_stepIntervalMs == 0)
        return (FindNearestWaypoint() + step) % intervals;

    // Stepped: advance 1 slot per interval.
    uint32 stepOne = clockwise ? 1u : (intervals - 1u);
    uint32 now = getMSTime();
    uint32 reanchorGap = std::max<uint32>(30000u, _stepIntervalMs * 2u);
    if (!_haveCurWp || (now - _lastStepMs > reanchorGap))
    {
        _curWp = (FindNearestWaypoint() + stepOne) % intervals;
        _lastStepMs = now;
        _haveCurWp = true;
        return _curWp;
    }
    if (now - _lastStepMs >= _stepIntervalMs)
    {
        _curWp = (_curWp + stepOne) % intervals;
        _lastStepMs = now;
    }
    return _curWp;
}

bool JsonOrbitPointAction::Execute(Event event)
{
    if (!_valid)
        return false;

    if (!_kiteTargets.empty())
        return KitePack();

    // In continuous kite mode (e.g. Anub'Rekhan Locust Swarm, Gluth zombie kiting),
    // sprint forward at full 100% run speed (noBackpedal=true) instead of 55% backpedal,
    // and hold the tick even when MoveTo deduplicates an active spline so lower-priority
    // actions (reach melee / tank face) never pull the kiter back into the boss.
    if (_stepIntervalMs == 0)
    {
        uint32 next_point = GetCurrWaypoint();
        if (MoveTo(bot->GetMapId(), waypoints[next_point].first, waypoints[next_point].second,
                   bot->GetPositionZ(), false, false, false, false,
                   MovementPriority::MOVEMENT_COMBAT, false, false, /*noBackpedal=*/true))
        {
            call_counters += 1;
        }
        return true;
    }

    return RotateAroundTheCenterPointAction::Execute(event);
}

// ---------------------------------------------------------------------------
// position_vs_boss
// ---------------------------------------------------------------------------
void JsonPositionVsBossAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _valid = false;

    _boss = JsonKv(qual, "boss");
    _distance = (float)std::atof(JsonKv(qual, "distance", "0").c_str());
    _angleOffset = (float)std::atof(JsonKv(qual, "angle", "0").c_str());
    _onlyIfCloser = JsonKv(qual, "closer", "0") == "1";
    _onlyIfInFront = JsonKv(qual, "infront", "0") == "1";
    _maxDist = (float)std::atof(JsonKv(qual, "maxdist", "0").c_str());
    _lastMoveMs = 0;

    std::string anchor = JsonKv(qual, "anchor", "radial_out");
    _anchorRadial = false;
    if (anchor == "radial_out")
        _anchorRadial = true;
    else if (anchor == "behind")
        _baseAngle = (float)M_PI;
    else if (anchor == "front")
        _baseAngle = 0.0f;
    else if (anchor == "left")
        _baseAngle = (float)M_PI / 2.0f;
    else if (anchor == "right")
        _baseAngle = -(float)M_PI / 2.0f;
    else
        return;  // unknown anchor — leave invalid

    if (_distance <= 0.0f && !_onlyIfInFront)
        return;
    _valid = true;
}

bool JsonPositionVsBossAction::Execute(Event /*event*/)
{
    if (auto* turn = RaidExecution::Turn::For(bot); turn && turn->Defending)
        return false;

    if (!_valid)
        return false;

    std::string query = _boss;
    if (query.empty() || query == "*")
        query = RaidJsonMode::instance().EngagedBoss(bot->GetGUID());
    Unit* boss = (query.empty() || query == "*") ? AI_VALUE(Unit*, "boss target")
                                                 : AI_VALUE2(Unit*, "find target", query);
    if (!boss || !boss->IsAlive())
        return false;

    if (_onlyIfInFront)
    {
        // Never spin the boss if this bot currently has aggro!
        if (boss->GetVictim() == bot)
            return false;
        // Yield if this melee bot is currently killing a separate add (e.g. Spore, Web Wrap, Crypt Guard)
        Unit* curTarget = AI_VALUE(Unit*, "current target");
        if (curTarget && curTarget != boss && curTarget->IsAlive())
            return false;
        float dist2d = bot->GetExactDist2d(boss);
        if (_maxDist > 0.0f && dist2d > _maxDist)
            return false;
        // Already safely behind the boss (outside frontal 130-degree arc) -> yield immediately with 0 DPS loss!
        if (!boss->HasInArc(float(M_PI) * 0.72f, bot))
            return false;
        uint32 now = getMSTime();
        if (_lastMoveMs != 0 && now >= _lastMoveMs && (now - _lastMoveMs) < 550)
            return false;
        _lastMoveMs = now;
    }

    // "Maintain range": once already far enough out there's nothing to do, so
    // yield the tick to a lower-priority action (e.g. attacking).
    if (_onlyIfCloser && _distance > 0.0f && bot->GetExactDist2d(boss) >= _distance)
        return false;

    float moveDist = (_distance > 0.0f) ? _distance : std::max(3.5f, boss->GetCombatReach() + 1.2f);
    // radial_out keys off the boss->bot bearing (back off wherever you stand);
    // the facing modes key off the boss's orientation + the chosen base bearing.
    float angle = _anchorRadial ? boss->GetAngle(bot)
                                : boss->GetOrientation() + _baseAngle;
    angle += _angleOffset;
    if (_onlyIfInFront)
    {
        // Fan melee cleanly across a rear 45-degree arc so they don't stack on 1 pixel
        int slot = static_cast<int>(bot->GetGUID().GetCounter() % 7) - 3;
        angle += float(slot) * 0.13f;
    }

    float x = boss->GetPositionX() + std::cos(angle) * moveDist;
    float y = boss->GetPositionY() + std::sin(angle) * moveDist;
    float z = boss->GetPositionZ();

    return MoveTo(bot->GetMapId(), x, y, z, false, false, false, false,
                  MovementPriority::MOVEMENT_COMBAT);
}

// ---------------------------------------------------------------------------
// stack_point
// ---------------------------------------------------------------------------
void JsonStackPointAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _valid = false;

    float px = 0.0f, py = 0.0f, r = 5.0f, pz = 0.0f;
    int hold = 0;
    int parsed = std::sscanf(qual.c_str(), "%f,%f,%f,%d,%f", &px, &py, &r, &hold, &pz);
    if (parsed < 2)
        return;

    x = px;
    y = py;
    distance = (parsed >= 3 && r > 0.0f) ? r : 5.0f;
    _hold = (parsed >= 4 && hold != 0);
    _defend = JsonKv(qual, "defend") == "1";
    _localTank = JsonKv(qual, "local") == "1";
    _circle = std::sscanf(JsonKv(qual, "pivot").c_str(), "%f,%f", &_centerX, &_centerY) == 2;
    _post = std::atoi(JsonKv(qual, "post").c_str());
    _posts = std::atoi(JsonKv(qual, "posts").c_str());
    _roster = JsonKv(qual, "roster");
    _handoff = std::sscanf(JsonKv(qual, "peer").c_str(), "%f,%f,%f", &_peerX, &_peerY, &_peerZ) == 3;
    _hasZ = (parsed >= 5);
    _z = pz;
    _valid = true;
}

static void SharePointRoute(Player* bot, float x, float y, float z)
{
    auto* turn = RaidExecution::Turn::For(bot);
    if (!turn || !bot->isMoving() || !bot->movespline || bot->movespline->Finalized())
        return;

    auto const end = bot->movespline->FinalDestination();
    turn->ShareRoute(true, bot->Unit::IsFalling() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL), end.x - x, end.y - y,
                     end.z - z);
}

// Point movement waits for stationary casts. Yield a movement-interruptible rotation channel only
// after the motion master accepted a switch across the pivot. Ordinary corrections can wait.
static void YieldChannelForTransfer(Player* bot)
{
    auto* turn = RaidExecution::Turn::For(bot);
    if (!turn || turn->Channel || !turn->ChannelName.empty() || !bot->IsMovementPreventedByCasting() ||
        bot->HasUnitState(UNIT_STATE_NOT_MOVE | UNIT_STATE_LOST_CONTROL) || bot->Unit::IsFalling() ||
        bot->GetVehicle() || bot->IsCharmed() || bot->GetCharmGUID() ||
        bot->GetMotionMaster()->GetCurrentMovementGeneratorType() != POINT_MOTION_TYPE)
        return;

    Spell* spell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (!spell || spell->IsTriggered() || !spell->IsChannelActive())
        return;

    SpellInfo const* info = spell->GetSpellInfo();
    if (!(info->ChannelInterruptFlags & AURA_INTERRUPT_FLAG_MOVE))
        return;

    auto const guid = spell->m_targets.GetUnitTargetGUID();
    if (!guid || guid == bot->GetGUID())
    {
        if (!info->HasAura(SPELL_AURA_OBS_MOD_POWER))
            return;
    }
    else
    {
        Unit* target = ObjectAccessor::GetUnit(*bot, guid);
        if (!target || !bot->IsValidAttackTarget(target) ||
            !(info->HasAura(SPELL_AURA_PERIODIC_DAMAGE) || info->HasAura(SPELL_AURA_PERIODIC_TRIGGER_SPELL)))
            return;
    }

    bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
}

bool JsonStackPointAction::Execute(Event event)
{
    if (!_valid)
        return false;

    float goalX = x;
    float goalY = y;
    float goalZ = _z;
    if (_defend)
    {
        auto* turn = RaidExecution::Turn::For(bot);
        if (!turn || turn->Defending || (_post && !JsonDutyHolder(bot, _roster, _post, _posts)))
            return false;

        uint32 epoch = RaidJsonMode::instance().PullEpoch();
        if (_epoch != epoch)
        {
            _epoch = epoch;
            _reached = _atPeer = false;
        }

        float home = bot->GetExactDist(x, y, _z);
        if (home <= distance)
            _reached = true;

        if (_handoff && _reached)
        {
            float peer = bot->GetExactDist(_peerX, _peerY, _peerZ);
            if (_atPeer ? RaidExecution::Crossed(peer, home, distance) : RaidExecution::Crossed(home, peer, distance))
            {
                _atPeer = !_atPeer;
                RaidTrace::Note("handoff", _atPeer ? "peer" : "home");
            }

            if (_atPeer)
            {
                goalX = _peerX;
                goalY = _peerY;
                goalZ = _peerZ;
            }
        }

        if (RaidTrace::Active())
            RaidTrace::Note("station", "defend", {}, nullptr, int(goalX * 100), int(goalY * 100), int(goalZ * 100));

        turn->Defending = true;
        turn->LocalTank = _localTank && botAI->IsTank(bot);
        turn->X = goalX;
        turn->Y = goalY;
        turn->Radius = distance;
    }

    using Result = RaidStackObservation::Result;
    auto observe = RaidStackObservation::observer.load();
    MovementObservation movement(observe ? this : nullptr);
    auto finish = [&](Result result, bool handled)
    {
        if (!handled && result == Result::AlreadyInside)
            RaidTrace::Note("satisfied", "inside");

        if (observe)
            observe(bot, {goalX, goalY, goalZ, distance, _hasZ, _hold, result, movement.dispatch});
        return handled;
    };

    // Explicit anchor z (an ELEVATED spot, e.g. Thaddius's add platforms): move in
    // 3D. MoveInsideAction yields on 2D distance at the bot's CURRENT z, so a bot on
    // the floor below the platform thinks it has arrived and never climbs. Route to
    // (x,y,z) and only yield once within `distance` in 3D (the pathfinder climbs the
    // ramp, same as the C++ ThaddiusAttackNearestPetAction's MoveTo(tankPosZ)).
    if (_hasZ)
    {
        if (bot->GetExactDist(goalX, goalY, goalZ) > distance)
        {
            // Duplicate requests can also mean the core is still waiting for a cast to end.
            float nextX = goalX;
            float nextY = goalY;
            bool crossing = false;
            if (_circle)
            {
                // Route via the perpendicular on the clockwise side when changing opposing posts.
                float const dx = goalX - _centerX;
                float const dy = goalY - _centerY;
                float const along = (bot->GetPositionX() - _centerX) * dx + (bot->GetPositionY() - _centerY) * dy;
                if (along < -0.25f * (dx * dx + dy * dy))
                {
                    crossing = true;
                    nextX = _centerX - dy * 0.65f;
                    nextY = _centerY + dx * 0.65f;
                }
            }

            bool const issued = MoveTo(bot->GetMapId(), nextX, nextY, goalZ, false, false, false, _circle,
                                       MovementPriority::MOVEMENT_COMBAT, _circle, false, _circle);
            if (_defend && !_hold)
            {
                if (issued && crossing)
                    YieldChannelForTransfer(bot);
                SharePointRoute(bot, nextX, nextY, goalZ);
            }

            if (issued)
                return finish(Result::MoveTrue, true);
            if (bot->isMoving())
                return finish(Result::MovingOnly, true);
            return finish(Result::MoveFalse, _hold);
        }

        return finish(Result::AlreadyInside, _hold);
    }

    // MoveInsideAction returns true while still pathing to the point, false once
    // within `distance`. When parked, hold=1 keeps owning the tick (stand still)
    // so the bot doesn't fall through to generic combat and run off to the boss;
    // hold=0 yields so a lower-priority action can run.
    bool moved = MoveInsideAction::Execute(event);
    Result result = moved ? Result::MoveTrue : Result::MoveFalse;
    return finish(movement.dispatch.reason ? result : Result::AlreadyInside, moved || _hold);
}

// ---------------------------------------------------------------------------
// spread
// ---------------------------------------------------------------------------
void JsonSpreadAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _radius = 0.0f;
    _minInterval = 3000;
    _valid = false;

    float r = 0.0f;
    unsigned int interval = 3000;
    int parsed = std::sscanf(qual.c_str(), "%f,%u", &r, &interval);
    if (parsed >= 1 && r > 0.0f)
    {
        _radius = r;
        if (parsed >= 2)
            _minInterval = interval;
        _valid = true;
    }
}

bool JsonSpreadAction::Execute(Event /*event*/)
{
    if (!_valid)
        return false;

    GuidVector members = AI_VALUE(GuidVector, "group members");
    Unit* closest = nullptr;
    float best = _radius;
    for (ObjectGuid const& guid : members)
    {
        Unit* member = botAI->GetUnit(guid);
        if (!member || !member->IsAlive() || member == bot)
            continue;
        // Only spread from other ranged/healers — the melee/tank stack stays put.
        Player* memberPlayer = member->ToPlayer();
        if (!memberPlayer || (!botAI->IsRanged(memberPlayer) && !botAI->IsHeal(memberPlayer)))
            continue;
        float dist = bot->GetExactDist2d(member);
        if (dist < best)
        {
            best = dist;
            closest = member;
        }
    }

    if (closest)
        return FleePosition(closest->GetPosition(), _radius, _minInterval);
    return false;
}

// Match `unit` against `token`: an all-digit token compares the creature entry
// id, anything else the (case-insensitive) creature name.
static bool MatchesNameOrEntry(PlayerbotAI* botAI, Unit* unit, std::string const& token)
{
    if (token.empty())
        return false;
    if (token.find_first_not_of("0123456789") == std::string::npos)
        return unit->GetEntry() == (uint32)std::strtoul(token.c_str(), nullptr, 10);
    return botAI->EqualLowercaseName(unit->GetName(), token);
}

namespace
{
struct KiteThreat
{
    float X, Y;  // relative to the bot
    float Vx, Vy;
    float Clearance;
    bool Pursuing;

    float Risk(float dx, float dy, float seconds) const
    {
        // Closest approach along both motions, including crossings with a safe endpoint.
        float const rx = Vx * seconds - dx;
        float const ry = Vy * seconds - dy;
        float const lengthSquared = rx * rx + ry * ry;
        float const t = lengthSquared > 0.0f ? std::clamp(-(X * rx + Y * ry) / lengthSquared, 0.0f, 1.0f) : 0.0f;
        auto deficit = [&](float fraction)
        {
            float const gap = std::hypot(X + fraction * rx, Y + fraction * ry);
            return std::max(0.0f, Clearance - gap);
        };

        // When already surrounded, reward opening a gap even though every path starts in melee.
        float const closest = deficit(t);
        float const end = deficit(1.0f);
        return (closest * closest + end * end) * (Pursuing ? 1.0f : 0.5f);
    }
};
}  // namespace

bool JsonOrbitPointAction::KitePack()
{
    constexpr auto priority = MovementPriority::MOVEMENT_COMBAT;
    if (!IsMovingAllowed() || IsWaitingForLastMove(priority))
        return true;

    constexpr float lookAheadSeconds = 1.5f;
    constexpr float maxArc = 0.8f;
    constexpr std::array offsets = {0.0f, 0.5f, -0.5f, 1.0f, -1.0f};
    float const speed = bot->GetSpeed(MOVE_RUN);
    if (speed <= 0.0f)
        return true;

    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const angle = std::atan2(y - center_y, x - center_x);
    float const arc = std::min(maxArc, speed * lookAheadSeconds / radius);
    float const next = angle + (clockwise ? arc : -arc);
    float const cosNext = std::cos(next);
    float const sinNext = std::sin(next);

    std::vector<KiteThreat> threats;
    GuidVector const& nearby = AI_VALUE(GuidVector, "nearest npcs");
    for (ObjectGuid const& guid : nearby)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || !unit->GetVictim())
            continue;

        if (std::none_of(_kiteTargets.begin(), _kiteTargets.end(),
                         [&](auto const& token) { return MatchesNameOrEntry(botAI, unit, token); }))
            continue;

        float const reach = unit->GetMeleeRange(bot) + unit->GetLeewayBonusRange(bot);
        float const gap = std::max(_clearance, reach);
        float const pace = unit->isMoving() ? unit->GetSpeed(unit->IsWalking() ? MOVE_WALK : MOVE_RUN) : 0.0f;
        float const heading = unit->GetOrientation();
        threats.push_back({unit->GetPositionX() - x, unit->GetPositionY() - y, pace * std::cos(heading),
                           pace * std::sin(heading), gap, unit->GetVictim() == bot});
    }

    struct Route
    {
        float X, Y, Offset, Cost;
    };
    std::array<Route, offsets.size()> routes;
    for (size_t i = 0; i < offsets.size(); ++i)
    {
        float const offset = offsets[i] * _maxDeviation;
        float const goalX = center_x + (radius + offset) * cosNext;
        float const goalY = center_y + (radius + offset) * sinNext;
        float const dx = goalX - x;
        float const dy = goalY - y;
        float const length = std::hypot(dx, dy);
        float const seconds = std::min(lookAheadSeconds, length / speed);
        float const scale = speed * seconds / std::max(0.01f, length);
        float worst = 0.0f;
        float total = 0.0f;
        for (KiteThreat const& threat : threats)
        {
            float const risk = threat.Risk(dx * scale, dy * scale, seconds);
            worst = std::max(worst, risk);
            total += risk;
        }

        // Prefer the ring on clear stretches. Avoid trading one direct collision for many small gains.
        routes[i] = {goalX, goalY, offset, worst + total * 0.25f + offsets[i] * offsets[i]};
    }

    std::stable_sort(routes.begin(), routes.end(), [](Route const& a, Route const& b) { return a.Cost < b.Cost; });
    auto record = [&](char const* outcome)
    {
        if (RaidJsonMode::instance().IsTelemetryEnabled())
            RaidCoordinatorMgr::instance().GetFor(bot).RecordActionOutcome("orbit_point:kite", outcome);
    };

    for (Route const& route : routes)
    {
        float z = bot->GetPositionZ();
        bot->UpdateAllowedPositionZ(route.X, route.Y, z);
        if (!bot->IsWithinLOS(route.X, route.Y, z))
            continue;

        // Release the movement lock one reaction early so the next leg can start before the spline ends.
        if (MoveTo(bot->GetMapId(), route.X, route.Y, z, false, false, false, false, priority, true, false, true))
        {
            record(route.Offset > 0.0f ? "outside" : route.Offset < 0.0f ? "inside" : "on_ring");
            return true;
        }
    }

    record("no_move");
    return bot->isMoving();
}

void JsonRelayAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _names = JsonSplit(JsonKv(qual, "targets"), ',');
    _limit = std::atoi(JsonKv(qual, "stacks").c_str());
    if (_names.size() == 4 && std::sscanf(JsonKv(qual, "stations").c_str(), "%f,%f,%f,%f,%f", &_watchX[0], &_watchY[0],
                                          &_watchX[1], &_watchY[1], &_watchZ) != 5)
        _limit = 0;
}

namespace
{
using Relay = RaidCoordinator::Relay;

void ObserveSharedCast(Unit* source, Relay::SharedCast& slot, uint32 now)
{
    Spell* cast = source ? source->GetCurrentSpell(CURRENT_GENERIC_SPELL) : nullptr;
    SpellInfo const* info = cast ? cast->GetSpellInfo() : nullptr;
    if (!info || !info->HasAttribute(SPELL_ATTR0_CU_SHARE_DAMAGE) || !cast->m_targets.HasDst())
    {
        slot.Active = false;
        return;
    }

    if (slot.Active && slot.Spell == info->Id)
        return;

    auto const* dest = cast->m_targets.GetDstPos();
    slot.X = dest->GetPositionX();
    slot.Y = dest->GetPositionY();
    slot.Z = dest->GetPositionZ();
    slot.Radius = info->GetEffect(EFFECT_0).CalcRadius(source);
    slot.Active = true;
    slot.Period = slot.Spell == info->Id ? now - slot.Last : 0;
    slot.Spell = info->Id;
    slot.Last = now;
    RaidTrace::Note("destination", info->SpellName[0], "shared", source, int(slot.X * 100), int(slot.Y * 100),
                    int(slot.Radius * 100));
}

// Commit a stack to the observed destination, including members already moving through it.
bool WaitForShare(Relay const& state)
{
    float const span =
        std::hypot(state.Anchors[0].first - state.Anchors[1].first, state.Anchors[0].second - state.Anchors[1].second);
    for (auto const& cast : state.Shared)
    {
        if (cast.Active)
            return true;

        // Defer only when two observations put the next cast inside the crossing.
        // A missed prediction expires, even when the caster stops casting.
        uint32 const age = state.Updated - cast.Last;
        if (cast.Period && age < cast.Period + 300 && age + 1000.0f * span / 7.0f + 1000.0f >= cast.Period &&
            age > 2000)
            return true;
    }
    return false;
}

void AssignRelay(Player* bot, Relay& state, bool watch)
{
    std::vector<Player*> ranged;
    std::vector<Player*> healers;
    std::vector<Player*> tanks;
    std::vector<Player*> melee;
    for (GroupReference* ref = bot->GetGroup()->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || !member->IsAlive() || !member->IsInMap(bot))
            continue;

        PlayerbotAI* ai = GET_PLAYERBOT_AI(member);
        if (!ai)
            continue;

        if (ai->IsTank(member))
            tanks.push_back(member);
        else if (ai->IsHeal(member))
            healers.push_back(member);
        else if (ai->IsRanged(member))
            ranged.push_back(member);
        else
            melee.push_back(member);
    }

    // Snapshot once. Temporary health buffs and deaths must not reshuffle the line.
    // Order tanks by physical melee durability (main tank / armor / defense first) so
    // mobile melee primaries receive the toughest physical tanks and spell watches take the rest.
    auto tankMeleeScore = [](Player* member) -> double
    {
        PlayerbotAI* ai = GET_PLAYERBOT_AI(member);
        bool const isMt = ai && ai->IsMainTank(member);
        float const armor = member->GetArmor();
        float const def = member->GetSkillValue(SKILL_DEFENSE) + member->GetRatingBonusValue(CR_DEFENSE_SKILL);
        return (isMt ? 100000.0 : 0.0) + double(armor) + double(def) * 20.0;
    };
    std::stable_sort(tanks.begin(), tanks.end(),
                     [&](Player* a, Player* b) { return tankMeleeScore(a) > tankMeleeScore(b); });
    std::stable_sort(ranged.begin(), ranged.end(),
                     [](Player* a, Player* b) { return a->GetMaxHealth() > b->GetMaxHealth(); });
    // Rear support positions can be outside hostile spell range. Give healers
    // who recover mana by attacking an enemy first choice of close assignments.
    if (watch && healers.size() >= 4)
        std::stable_partition(healers.begin(), healers.begin() + 4,
                              [](Player* member) { return !GET_PLAYERBOT_AI(member)->HasSpell("shadowfiend"); });

    auto append = [&](std::vector<Player*> const& members)
    {
        for (Player* member : members)
        {
            Relay::Member slot{};
            slot.Guid = member->GetGUID();
            state.Team.push_back(slot);
        }
    };
    append(tanks);
    append(melee);
    append(ranged);
    append(healers);
    RaidRelay::AssignInitialSlots(state.Team, tanks.size(), melee.size(), ranged.size(), healers.size(), watch);
}

unsigned RelayLoad(Player* player, ObjectGuid source)
{
    unsigned stacks = 0;
    for (auto const& entry : player->GetAppliedAuras())
    {
        AuraApplication const* application = entry.second;
        Aura const* aura = application->GetBase();
        if (!application->IsPositive() && aura->GetCasterGUID() == source)
            stacks = std::max(stacks, unsigned(aura->GetStackAmount()));
    }
    return stacks;
}

// Re-evaluate from the usable floor. Players on raised terrain can be close
// enough for a heal and still be hidden by the lip of the platform.
void PlanSupportPoint(Player* bot, Relay const& state, std::array<Unit*, 4> const& enemies, Relay::Member& medic,
                      float dx, float dy, float sign, float& x, float& y, float& z)
{
    auto& plan = medic.Support;
    bool guardBlocked = false;
    if (plan.Valid && plan.Post == medic.Post && !medic.Reserve)
        for (auto const& member : state.Team)
            if (!member.Healer && !member.Reserve && member.Post == medic.Post)
                if (Player* g = ObjectAccessor::GetPlayer(*bot, member.Guid);
                    g && g->IsAlive() && g->GetExactDist(enemies[member.Post]) <= 34.0f &&
                    (bot->GetExactDist(g) > 39.0f || !bot->IsWithinLOSInMap(g)))
                {
                    guardBlocked = true;
                    break;
                }

    if (!plan.Checked || guardBlocked || state.Updated - plan.Checked >= 2000 || plan.Post != medic.Post)
    {
        std::vector<Player*> patients;
        for (auto const& member : state.Team)
        {
            if (member.Healer || member.Post < 2 || (!medic.Reserve && member.Post != medic.Post))
                continue;

            Player* player = ObjectAccessor::GetPlayer(*bot, member.Guid);
            if (!player || !player->IsAlive() || player->GetExactDist(enemies[member.Post]) > 34.0f)
                continue;

            patients.push_back(player);
            RaidTrace::Note("sight", bot->IsWithinLOSInMap(player) ? "visible" : "blocked", {}, player,
                            int(bot->GetExactDist(player) * 100), int(bot->GetPositionZ() * 100),
                            int(player->GetPositionZ() * 100));
        }

        // Prefer a stable point that covers both sides, then maximize patient
        // coverage. Avoid tracking a moving patient across the whole arena.
        int best = -1;
        int rejectedFloor = 0, rejectedRange = 0, rejectedSight = 0;
        float bestX = x, bestY = y, bestZ = z;
        for (float across : {0.f, -2.f, 2.f, -4.f, 4.f, -6.f, 6.f, -8.f, 8.f})
            for (float forward : {0.f, -2.f, 2.f, -4.f, 4.f, -6.f, 6.f, -8.f, 8.f})
            {
                float const px = x + dx * across + dy * sign * forward;
                float const py = y + dy * across - dx * sign * forward;
                float const floor = bot->GetMap()->GetHeight(px, py, z + 7.f, true, 12.f);
                if (std::abs(floor - z) > 5.f)
                {
                    ++rejectedFloor;
                    continue;
                }

                bool const frontsAlive = !state.Dead[0] || !state.Dead[1];
                float const ownClearance = frontsAlive ? 46.0f : 32.0f;
                float const minDist2 = medic.Post == 2 ? ownClearance : 46.0f;
                float const minDist3 = medic.Post == 3 ? ownClearance : 46.0f;
                bool const frontBlocked =
                    frontsAlive && state.Anchored &&
                    std::any_of(state.Anchors.begin(), state.Anchors.end(),
                                [&](auto const& pos) { return std::hypot(px - pos.first, py - pos.second) < 57.f; });
                if ((enemies[2] && enemies[2]->GetExactDist2d(px, py) < minDist2) ||
                    (enemies[3] && enemies[3]->GetExactDist2d(px, py) < minDist3) || frontBlocked)
                {
                    ++rejectedRange;
                    continue;
                }

                int sides = 0, count = 0;
                for (Player* patient : patients)
                {
                    if (patient->GetExactDist(px, py, floor) > 38.5f)
                        continue;

                    if (!bot->GetMap()->isInLineOfSight(
                            px, py, floor + bot->GetCollisionHeight(), patient->GetPositionX(), patient->GetPositionY(),
                            patient->GetPositionZ() + patient->GetCollisionHeight(), bot->GetPhaseMask(),
                            LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                    {
                        ++rejectedSight;
                        continue;
                    }

                    sides |= patient->GetExactDist(enemies[2]) < patient->GetExactDist(enemies[3]) ? 1 : 2;
                    ++count;
                }

                int const score = (sides == 3 ? 10000 : 0) + count * 200 +
                                  (plan.Valid && std::hypot(plan.X - px, plan.Y - py) < 1.f ? 60 : 0) + 40 -
                                  int(std::hypot(across, forward));
                if (score > best)
                {
                    best = score;
                    bestX = px;
                    bestY = py;
                    bestZ = floor;
                }
            }

        plan = {state.Updated, medic.Post, bestX, bestY, bestZ, best >= 0};
        RaidTrace::Note("placement", "rejected", {}, bot, rejectedFloor, rejectedRange, rejectedSight);
        RaidTrace::Note("placement", plan.Valid ? "selected" : "fallback", {}, bot, int(bestX * 100), int(bestY * 100),
                        int(bestZ * 100));
    }

    if (plan.Valid)
    {
        x = plan.X;
        y = plan.Y;
        z = plan.Z;
    }
}

// Compare direct heals against the cast that is actually aimed at the patient.
// A cast start and a positive gain are separate events in the reviewer trace.
bool TryTimelyHeal(PlayerbotAI* ai, Player* healer, Player* patient, Unit* source, Spell* incoming)
{
    int32 damage = 0;
    int32 remaining = 0;
    bool const melee = !incoming && source->GetVictim() == patient && source->IsWithinMeleeRange(patient);
    if (melee)
    {
        if (patient->GetHealthPct() >= 60.f)
            return false;

        remaining = source->getAttackTimer(BASE_ATTACK);
    }
    else
    {
        if (!incoming || incoming->m_targets.GetUnitTargetGUID() != patient->GetGUID() ||
            patient->GetHealthPct() >= 75.f)
            return false;

        auto const* hostile = incoming->GetSpellInfo();
        for (auto const& effect : hostile->GetEffects())
            if (effect.Effect == SPELL_EFFECT_SCHOOL_DAMAGE)
                damage += std::max(0, effect.BasePoints);
        if (!damage)
            return false;

        float const distance = std::max(
            5.f, source->GetDistance(patient->GetPositionX(), patient->GetPositionY(), patient->GetPositionZ()));
        int32 const flight = hostile->Speed > 0.f ? int32(1000.f * distance / hostile->Speed) : 0;
        remaining = std::max(0, incoming->GetCastTimeRemaining()) + flight;
    }

    auto known = [&](char const* name) -> SpellInfo const*
    {
        uint32 id = ai->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
        return id && healer->HasSpell(id) ? sSpellMgr->GetSpellInfo(id) : nullptr;
    };

    for (auto spell : {"holy light", "greater heal", "healing wave", "nourish", "healing touch"})
        if (auto const* info = known(spell))
        {
            int32 const duration = int32(info->CalcCastTime(healer));
            if (duration + 100 < remaining)
                return false;

            RaidTrace::Note("deadline", spell, "late", patient, remaining, duration, damage);
            break;
        }

    if (melee && !ai->HasAura("power word: shield", patient) && !ai->HasAura("weakened soul", patient) &&
        known("power word: shield") && ai->CanCastSpell("power word: shield", patient) &&
        ai->CastSpell("power word: shield", patient))
    {
        RaidTrace::Note("deadline", "power word: shield", "swing", patient, remaining);
        return true;
    }

    for (auto spell : {"flash of light", "flash heal", "lesser healing wave"})
    {
        auto const* info = known(spell);
        if (!info)
            continue;

        int32 const duration = int32(info->CalcCastTime(healer));
        auto const& effect = info->GetEffect(EFFECT_0);
        uint32 const estimate = healer->SpellHealingBonusDone(patient, info, std::max(0, effect.BasePoints), HEAL, 0);
        if (duration + 50 >= remaining || patient->GetHealth() + estimate <= uint32(damage))
        {
            RaidTrace::Note("deadline", spell, "insufficient", patient, remaining, duration, estimate);
            continue;
        }

        if (ai->CanCastSpell(spell, patient) && ai->CastSpell(spell, patient))
        {
            RaidTrace::Note("deadline", spell, melee ? "swing" : "selected", patient, remaining, duration, estimate);
            RaidTrace::Note("support", spell, "timely", patient);
            return true;
        }
    }
    return false;
}

bool SupportWatch(PlayerbotAI* ai, Player* healer, Unit* source, Relay const& state, int post)
{
    Spell* incoming = source->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    Player* patient = incoming ? ObjectAccessor::GetPlayer(*healer, incoming->m_targets.GetUnitTargetGUID()) : nullptr;
    if (!patient || !patient->IsAlive() || patient->GetGroup() != healer->GetGroup())
    {
        patient = nullptr;
        for (auto const& member : state.Team)
            if (member.Post == post && !member.Healer)
            {
                Player* guard = ObjectAccessor::GetPlayer(*healer, member.Guid);
                if (guard && guard->IsAlive() && guard->GetHealthPct() < 90.0f)
                {
                    patient = guard;
                    break;
                }
            }
    }

    if (!patient || healer->GetDistance(patient) > 40.0f || !healer->IsWithinLOSInMap(patient))
        return false;

    if (healer->IsNonMeleeSpellCast(false))
        return true;

    if (TryTimelyHeal(ai, healer, patient, source, incoming))
        return true;

    // Skip heavy-heal spam on near-full tanks when a single bolt is not lethal.
    // Non-tank ranged guards (<20k HP) can be 2-shot by bolts, so never skimp on them.
    bool const tankBuffer = patient->GetMaxHealth() >= 20000;
    if (tankBuffer && patient->GetHealthPct() >= 93.0f)
        return false;

    // Conserve mana with efficient heals only when a tank has a healthy buffer
    // or no hostile bolt is incoming on a topped-off guard.
    if ((tankBuffer && patient->GetHealthPct() >= 76.0f) || (!incoming && patient->GetHealthPct() >= 88.0f))
        for (auto spell : {"flash of light", "flash heal", "lesser healing wave", "nourish"})
            if (ai->HasSpell(spell) && ai->CanCastSpell(spell, patient) && ai->CastSpell(spell, patient))
            {
                RaidTrace::Note("support", spell, "efficient", patient);
                return true;
            }

    // A second hit can land before a reactive cast finishes. Use the observed cast target.
    for (auto spell : {"holy light", "greater heal", "healing wave", "nourish", "healing touch"})
        if (ai->HasSpell(spell) && ai->CanCastSpell(spell, patient) && ai->CastSpell(spell, patient))
        {
            RaidTrace::Note("support", spell, "watch", patient);
            return true;
        }

    return false;
}

bool HasPrimaryCoverage(Player* bot, Relay const& state, int post, Unit* primary, ObjectGuid except = {})
{
    if (!primary || state.Dead[post])
        return false;

    Unit* victim = primary->GetVictim();
    if (!victim || !victim->IsAlive())
        return false;

    for (auto const& other : state.Team)
    {
        if (!other.Healer || other.Post != post || other.Guid == except)
            continue;

        Player* backup = ObjectAccessor::GetPlayer(*bot, other.Guid);
        if (backup && backup->IsAlive() && !backup->isMoving() && backup->GetPowerPct(POWER_MANA) > 15.0f &&
            backup->GetExactDist(victim) <= 38.0f && backup->IsWithinLOSInMap(victim))
            return true;
    }
    return false;
}

void RotateHealer(Player* bot, Relay& state, std::array<Unit*, 4> const& enemies, ObjectGuid guardId, int post)
{
    Unit* enemy = enemies[post];
    Player* guard = ObjectAccessor::GetPlayer(*bot, guardId);
    if (!guard)
        return;

    Relay::Member* local = nullptr;
    Relay::Member* outgoing = nullptr;
    Relay::Member* incoming = nullptr;
    float best = 60.0f;
    for (auto& member : state.Team)
    {
        if (!member.Healer || member.Reserve)
            continue;

        Player* player = ObjectAccessor::GetPlayer(*bot, member.Guid);
        if (!player || !player->IsAlive())
            continue;

        if (member.Post == post)
        {
            if (member.ReturnPost >= 0)
                outgoing = &member;
            else
                local = &member;
        }
        else if (member.Post < 2 && player->GetExactDist(enemy) < 90.0f && player->GetPowerPct(POWER_MANA) > best &&
                 HasPrimaryCoverage(bot, state, member.Post, enemies[member.Post], member.Guid))
        {
            incoming = &member;
            best = player->GetPowerPct(POWER_MANA);
        }
    }

    // A healer passing through range may still be moving for several seconds.
    // Require a visible positive cast on a guard from the new position.
    if (outgoing && !local)
        outgoing->ReturnPost = -1;
    if (!local)
        return;

    Player* player = ObjectAccessor::GetPlayer(*bot, local->Guid);
    // A rear bridge reserve can take over a low-mana watch without drawing either
    // primary front healer away. Require stationary range, LOS, healthy guard, and clear mana margin.
    if (!outgoing && player->GetPowerPct(POWER_MANA) < 35.f && guard->GetHealthPct() >= 50.f)
        for (auto& spare : state.Team)
        {
            if (!spare.Healer || !spare.Reserve || spare.Post < 2)
                continue;
            Player* backup = ObjectAccessor::GetPlayer(*bot, spare.Guid);
            if (!backup || !backup->IsAlive() || backup->isMoving() ||
                backup->GetPowerPct(POWER_MANA) < std::max(30.f, player->GetPowerPct(POWER_MANA) + 20.f))
                continue;

            if (backup->GetExactDist(guard) > 39.f || !backup->IsWithinLOSInMap(guard))
                continue;

            if (Spell* help = backup->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                help && help->GetSpellInfo()->IsPositive())
                if (Player* target = ObjectAccessor::GetPlayer(*bot, help->m_targets.GetUnitTargetGUID());
                    target && target->IsAlive())
                    RaidTrace::Note("coverage", "receiving", help->GetSpellInfo()->SpellName[0], target, post,
                                    help->GetCastTimeRemaining(), int(target->GetHealthPct()));
            RaidTrace::Note("relief", "standby", {}, player, post, int(player->GetPowerPct(POWER_MANA)));
            std::swap(spare.Post, local->Post);
            std::swap(spare.Reserve, local->Reserve);
            local->Support.Valid = spare.Support.Valid = false;
            local->Support.Checked = spare.Support.Checked = 0;
            RaidTrace::Note("relief", "takeover", {}, backup, post, int(backup->GetPowerPct(POWER_MANA)));
            return;
        }

    Spell* cast = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (outgoing && guard->GetHealthPct() >= 65.0f && cast && cast->GetSpellInfo()->IsPositive() &&
        !player->isMoving() && player->GetExactDist(guard) <= 39.0f && player->IsWithinLOSInMap(guard) &&
        std::any_of(state.Team.begin(), state.Team.end(),
                    [&](auto const& member) {
                        return member.Post == post && !member.Healer &&
                               member.Guid == cast->m_targets.GetUnitTargetGUID();
                    }))
    {
        outgoing->Post = outgoing->ReturnPost;
        outgoing->ReturnPost = -1;
        RaidTrace::Note("relief", "ready", {}, player, post);
    }
    else if (!outgoing && incoming && player->GetPowerPct(POWER_MANA) < 40.0f)
    {
        RaidTrace::Note("coverage", "reserved", {}, enemies[incoming->Post]->GetVictim(), incoming->Post, post);
        local->ReturnPost = incoming->Post;
        incoming->Post = post;
        RaidTrace::Note("relief", "approach", {}, ObjectAccessor::GetPlayer(*bot, incoming->Guid), post);
    }
}

void RefreshRelay(Player* bot, Relay& state, std::array<Unit*, 4> const& enemies, unsigned limit)
{
    for (int post : {0, 1})
        ObserveSharedCast(enemies[post], state.Shared[post], state.Updated);

    // Remember separate tank positions through a crossing. Following the moving enemies
    // instead would bring both groups to the midpoint and expose them to both debuffs.
    if (!state.Anchored && enemies[0] && enemies[1] && enemies[0]->GetVictim() && enemies[1]->GetVictim())
    {
        float const span = enemies[0]->GetExactDist2d(enemies[1]);
        if (span > 20.0f)
        {
            float const extra = std::clamp((70.0f - span) / 2.0f, 0.0f, 12.0f);
            for (int i : {0, 1})
            {
                float const x = enemies[i]->GetPositionX();
                float const y = enemies[i]->GetPositionY();
                state.Anchors[i] = {x + extra * (x - enemies[1 - i]->GetPositionX()) / span,
                                    y + extra * (y - enemies[1 - i]->GetPositionY()) / span};
            }
            // Prefer a point clear of the entire watch formation, including reserves.
            // Test progressively shorter pulls when a wall or a ledge limits the lane.
            if (enemies[2] && enemies[3])
            {
                float const width = enemies[2]->GetExactDist2d(enemies[3]);
                if (width > 50.0f)
                {
                    float const dx = (enemies[3]->GetPositionX() - enemies[2]->GetPositionX()) / width;
                    float const dy = (enemies[3]->GetPositionY() - enemies[2]->GetPositionY()) / width;
                    float const sign = (enemies[0]->GetPositionX() - enemies[2]->GetPositionX()) * dy <
                                               (enemies[0]->GetPositionY() - enemies[2]->GetPositionY()) * dx
                                           ? -1.0f
                                           : 1.0f;
                    int const other = enemies[0]->GetExactDist2d(enemies[2]) > enemies[0]->GetExactDist2d(enemies[3]);
                    for (int i : {0, 1})
                    {
                        Unit* watch = enemies[2 + (i ^ other)];
                        constexpr float watchDepth = 34.0f;
                        constexpr float clearance = 55.0f;
                        constexpr float slack = 8.0f;  // melee stop distance plus movement tolerance
                        float const z = watch->GetPositionZ();
                        for (float depth :
                             {watchDepth + clearance + slack, watchDepth + clearance, 87.0f, 70.0f, 62.0f})
                        {
                            float const x = watch->GetPositionX() + dy * sign * depth;
                            float const y = watch->GetPositionY() - dx * sign * depth;
                            float const floor = bot->GetMap()->GetHeight(x, y, z + 2.0f, true, 7.0f);
                            if (std::abs(floor - z) > 1.5f ||
                                !bot->GetMap()->isInLineOfSight(x, y, floor + 1.0f, enemies[i]->GetPositionX(),
                                                                enemies[i]->GetPositionY(), z + 1.0f,
                                                                bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                                                VMAP::ModelIgnoreFlags::Nothing))
                                continue;

                            state.Anchors[i] = {x, y};
                            RaidTrace::Note("lane", "anchor", {}, enemies[i], int(x * 100), int(y * 100), int(depth));
                            break;
                        }
                    }
                }
            }
            state.Anchored = true;
        }
    }

    auto isAlive = [&](Relay::Member const& m) -> bool
    {
        Player* player = ObjectAccessor::GetPlayer(*bot, m.Guid);
        return player && player->IsAlive();
    };
    auto const transitions = RaidRelay::ReconcilePosts(state.Team, state.Dead, bool(state.Targets[2]), isAlive);
    for (auto const& ev : transitions)
    {
        Player* player = ObjectAccessor::GetPlayer(*bot, state.Team[ev.MemberIndex].Guid);
        char const* reason = ev.Reason == RaidRelay::TransitionReason::FoldToFront        ? "fold_front"
                             : ev.Reason == RaidRelay::TransitionReason::RedeployRearTank ? "redeploy_rear_tank"
                             : ev.Reason == RaidRelay::TransitionReason::DistributeToRear ? "distribute_rear"
                             : ev.Reason == RaidRelay::TransitionReason::FoldToRear       ? "fold_rear"
                                                                                          : "rebalance_rear";
        if (player)
            RaidTrace::Note("transition", reason, {}, player, ev.FromPost, ev.ToPost);
    }

    std::array<bool, 4> covered{};
    std::array<bool, 4> medic{};
    std::array<Relay::Member*, 4> guards{};
    std::array<Relay::Member*, 4> reserves{};
    RaidRelay::SelectRearRoles(state.Team, guards, reserves, isAlive);
    for (auto& member : state.Team)
    {
        Player* player = ObjectAccessor::GetPlayer(*bot, member.Guid);
        if (!player || !player->IsAlive())
            continue;

        int const post = member.Post;
        Unit* enemy = enemies[post];
        if (!enemy || !enemy->IsAlive())
            continue;

        if (member.Healer && member.Reserve)
            continue;

        if (member.Healer)
            medic[post] = true;
        else
        {
            if (post >= 2)
                covered[post] |= member.Reserve && player->GetExactDist(enemy) <= 32.0f;
            else if (member.Tank && enemy->GetVictim() == player)
                covered[post] = player->GetExactDist2d(state.Anchors[post].first, state.Anchors[post].second) < 8.0f &&
                                player->GetExactDist(enemy) < 12.0f;
        }

        // Observe every source even when it is not assigned. Reassigning a player or
        // moving a primary cannot turn a previously handled exposure into a new one.
        if (member.Healer)
            continue;

        int const pair = post / 2;
        for (int source : {0, 1, 2, 3})
        {
            if (!enemies[source])
                continue;

            unsigned const stacks = RelayLoad(player, state.Targets[source]);
            unsigned const previous = std::exchange(member.Exposure[source], stacks);
            if (previous == stacks)
                continue;

            RaidTrace::Note("exposure", enemies[source]->GetName(), {}, player, post, previous, stacks);
            if (state.Crossing[pair] || previous >= limit || stacks < limit)
                continue;

            if (source == post)
            {
                state.Pending[pair] = true;
                RaidTrace::Note("exchange", "threshold", enemies[source]->GetName(), player, pair, post, stacks);
            }
        }
    }

    bool const frontsAlive = !state.Dead[0] || !state.Dead[1];
    if (enemies[2] || enemies[3])
        for (int post : {2, 3})
        {
            if (!enemies[post] || state.Dead[post])
                continue;

            if (guards[post] && !state.Crossing[0] && !state.Crossing[1])
                RotateHealer(bot, state, enemies, guards[post]->Guid, post);

            if (frontsAlive)
                if (auto* backup = reserves[post];
                    backup && !state.Crossing[1] && (!guards[post] || !guards[post]->Tank))
                {
                    auto* guard = guards[post];
                    auto* player = guard ? ObjectAccessor::GetPlayer(*bot, guard->Guid) : nullptr;
                    auto* next = ObjectAccessor::GetPlayer(*bot, backup->Guid);
                    Spell* cast = enemies[post]->GetCurrentSpell(CURRENT_GENERIC_SPELL);
                    if (next && (!player || (cast && cast->m_targets.GetUnitTargetGUID() == guard->Guid &&
                                             next->GetExactDist(enemies[post]) <= 33.0f && next->GetHealthPct() > 85.0f)))
                    {
                        backup->Reserve = false;
                        if (guard)
                            guard->Reserve = true;
                        RaidTrace::Note("rotation", "watch", {}, next, post);
                    }
                }

            for (bool healer : {false, true})
            {
                if (healer && medic[post])
                    continue;

                unsigned occupied = 0;
                float best = std::numeric_limits<float>::max();
                Relay::Member* relief = nullptr;
                for (auto& member : state.Team)
                {
                    if (member.Healer != healer)
                        continue;

                    Player* player = ObjectAccessor::GetPlayer(*bot, member.Guid);
                    if (!player || !player->IsAlive())
                        continue;

                    if (member.Post == post)
                    {
                        if (!member.Healer || !member.Reserve)
                            ++occupied;
                        continue;
                    }

                    if (member.Tank)
                        continue;

                    if (frontsAlive)
                    {
                        if (member.Post >= 2 || (!healer && !PlayerbotAI::IsRanged(player)))
                            continue;

                        if (healer && !HasPrimaryCoverage(bot, state, member.Post, enemies[member.Post], member.Guid))
                            continue;
                    }
                    else
                    {
                        // With all front bosses dead, only pull emergency coverage from the peer rear post
                        // when this living post is completely unstaffed and the peer has >=2 matching members.
                        if (occupied > 0 || member.Post < 2 || (healer && member.Reserve))
                            continue;
                        unsigned peerCount = 0;
                        for (auto const& other : state.Team)
                            if (other.Post == member.Post && other.Healer == healer &&
                                (!other.Healer || !other.Reserve) && isAlive(other))
                                ++peerCount;
                        if (peerCount < 2)
                            continue;
                    }

                    float const dist = player->GetExactDist(enemies[post]);
                    if (dist < best)
                    {
                        best = dist;
                        relief = &member;
                    }
                }
                bool const replace =
                    frontsAlive && !healer && !reserves[post] && occupied >= 1 && !state.Crossing[1] && !state.Dead[post ^ 1];
                if ((!occupied || replace) && relief)
                {
                    relief->Post = post;
                    relief->Reserve = replace && guards[post];
                    RaidTrace::Note("relief",
                                    healer    ? "healer"
                                    : replace ? "reserve"
                                              : "ranged",
                                    {}, ObjectAccessor::GetPlayer(*bot, relief->Guid), post);
                }
            }
        }

    auto isRangedMember = [&](Relay::Member const& m) -> bool
    {
        Player* player = ObjectAccessor::GetPlayer(*bot, m.Guid);
        return player && PlayerbotAI::IsRanged(player);
    };

    for (int pair : {0, 1})
    {
        int const first = pair * 2;
        if (state.Dead[first] || state.Dead[first + 1] || !enemies[first] || !enemies[first + 1])
            continue;

        bool const waiting = state.Crossing[pair];
        if (pair && waiting)
        {
            uint32 const elapsed = state.Updated >= state.CrossingStart[pair] ? state.Updated - state.CrossingStart[pair] : 0;
            auto const decision = RaidRelay::EvaluateRearRelease(state.Team, covered, elapsed, 12000, isAlive);
            if (decision.Reassigned)
                RaidTrace::Note("release", "reassign", {}, enemies[first], pair, state.Generation[pair]);

            if (decision.Action == RaidRelay::ReleaseAction::Wait)
                continue;

            if (decision.Action != RaidRelay::ReleaseAction::Release)
            {
                char const* why =
                    decision.Action == RaidRelay::ReleaseAction::HoldTimeout ? "timeout_hold" : "hold";
                for (int side : {2, 3})
                    if (!decision.SideCovered[side - 2])
                        RaidTrace::Note("release", why, {}, enemies[side], pair, state.Generation[pair], side);
                state.Crossing[pair] = false;
                state.Pending[pair] = false;
                RaidTrace::Note("swap", "aborted", why, enemies[first], pair, state.Generation[pair]);
                continue;
            }
        }
        else if (waiting ? !covered[first] || !covered[first + 1] : !state.Pending[pair] || (!pair && WaitForShare(state)))
            continue;

        if (pair && !waiting)
        {
            RaidRelay::EnsureRearVanguard(state.Team, state.Dead, isAlive, isRangedMember);
            bool hasAnyReserve = std::any_of(state.Team.begin(), state.Team.end(),
                                             [&](auto const& m) { return !m.Healer && m.Post >= 2 && m.Reserve && isAlive(m); });
            if (!hasAnyReserve)
            {
                state.Pending[pair] = false;
                RaidTrace::Note("release", "hold", "no_vanguard", enemies[first], pair, state.Generation[pair]);
                continue;
            }
        }

        state.Pending[pair] = false;
        if (!waiting)
        {
            ++state.Generation[pair];
            state.CrossingStart[pair] = state.Updated;
        }

        // For mobile primaries, exchange enemies between fixed stacks. Only tanks
        // close the distance to acquire the opposite victim and bring it home.
        if (pair == 0 && !waiting)
            std::swap(state.Anchors[0], state.Anchors[1]);

        for (auto& member : state.Team)
            if (member.Post / 2 == pair &&
                (pair ? ((!member.Healer || (!frontsAlive && waiting)) && member.Reserve != waiting) : !waiting))
                member.Post ^= 1;

        if (waiting)
            for (int side : {first, first + 1})
                RaidTrace::Note("release", "covered", {}, enemies[side], pair, state.Generation[pair], side);

        state.Crossing[pair] = !waiting;
        RaidTrace::Note("swap", waiting ? "arrived" : "loaded", {}, enemies[first], pair, state.Generation[pair]);
    }
}
}  // namespace

bool JsonRelayAction::Execute(Event /*event*/)
{
    auto* turn = RaidExecution::Turn::For(bot);
    if (!turn || turn->Defending || !bot->GetGroup() || !isUseful())
        return false;

    auto& state = RaidCoordinatorMgr::instance().GetFor(bot).GetRelay();
    uint32 const epoch = RaidJsonMode::instance().PullEpoch();
    uint32 const now = getMSTime();
    if (state.Epoch != epoch || state.Key != qualifier || now - state.Updated > 10000)
    {
        state = {};
        state.Epoch = epoch;
        state.Key = qualifier;
        AssignRelay(bot, state, _names.size() == 4);
    }

    std::array<Unit*, 4> enemies{};
    for (size_t i = 0; i < _names.size(); ++i)
    {
        auto& guid = state.Targets[i];
        if (!guid)
            for (ObjectGuid const& candidate : AI_VALUE(GuidVector, "nearest npcs"))
            {
                Unit* unit = botAI->GetUnit(candidate);
                if (unit && unit->IsAlive() && MatchesNameOrEntry(botAI, unit, _names[i]))
                {
                    guid = candidate;
                    break;
                }
            }

        if (!guid || state.Dead[i])
            continue;

        enemies[i] = ObjectAccessor::GetUnit(*bot, guid);
        if (enemies[i] && !enemies[i]->IsAlive())
        {
            state.Dead[i] = true;
            if (state.Crossing[i / 2])
                RaidTrace::Note("release", "source died", {}, enemies[i], i / 2, state.Generation[i / 2], i);
            state.Crossing[i / 2] = state.Pending[i / 2] = false;
            enemies[i] = nullptr;
        }
    }

    if (!state.Updated || now - state.Updated >= 150)
    {
        state.Updated = now;
        RefreshRelay(bot, state, enemies, _limit);
    }

    auto const it = std::find_if(state.Team.begin(), state.Team.end(),
                                 [&](auto const& member) { return member.Guid == bot->GetGUID(); });
    if (it == state.Team.end())
        return false;

    int const post = it->Post;
    Unit* enemy = enemies[post];
    if (!enemy)
        return false;

    bool const healer = it->Healer;
    bool const tank = it->Tank;
    bool const frontsAlive = !state.Dead[0] || !state.Dead[1];
    // Stationary rear casters always require standoff for healers (and ranged/guards) even
    // after both front bosses die, so healers never walk into bolt range.
    bool const guarding = post >= 2 && (frontsAlive || healer || tank || PlayerbotAI::IsRanged(bot));
    float gx = enemy->GetPositionX();
    float gy = enemy->GetPositionY();
    float gz = enemy->GetPositionZ();
    if (post < 2 && state.Anchored && !state.Dead[1 - post])
    {
        gx = state.Anchors[post].first;
        gy = state.Anchors[post].second;
    }
    if (guarding)
    {
        gx = _watchX[post - 2];
        gy = _watchY[post - 2];
        gz = _watchZ;
        int const peer = 3 - post;
        float const span = std::max(1.0f, std::hypot(_watchX[peer] - gx, _watchY[peer] - gy));
        float const dx = (_watchX[peer] - gx) / span;
        float const dy = (_watchY[peer] - gy) / span;
        float const inset = std::min(healer ? (frontsAlive ? 26.0f : 12.0f) : 4.0f, span * 0.38f);
        float frontX = 0.0f;
        float frontY = 0.0f;
        bool hasFrontRef = false;
        if (Unit* front = enemies[0] ? enemies[0] : enemies[1])
        {
            frontX = front->GetPositionX();
            frontY = front->GetPositionY();
            hasFrontRef = true;
        }
        else if (state.Anchored)
        {
            frontX = 0.5f * (state.Anchors[0].first + state.Anchors[1].first);
            frontY = 0.5f * (state.Anchors[0].second + state.Anchors[1].second);
            hasFrontRef = true;
        }
        float const sign = hasFrontRef && (frontX - gx) * dy < (frontY - gy) * dx ? -1.0f : 1.0f;
        float const depth = (healer         ? (it->Reserve ? 34.0f : frontsAlive ? 42.0f : 34.0f)
                             : tank         ? (frontsAlive ? 18.0f : 3.0f)
                             : it->Reserve  ? 30.0f
                             : frontsAlive  ? 23.0f
                                            : 26.0f) *
                            sign;
        gx += dx * inset + dy * depth;
        gy += dy * inset - dx * depth;
        if (healer && it->Reserve)
        {
            gx += dx * (0.5f * span - inset);
            gy += dy * (0.5f * span - inset);
        }
        if (healer && span >= 50.0f && enemies[2] && enemies[3])
            PlanSupportPoint(bot, state, enemies, *it, dx, dy, sign, gx, gy, gz);
    }
    else if (post >= 2 && !healer && !tank)
    {
        // Melee DPS closing on a rear caster after both fronts die: stop slightly back
        // from the tank (3y) so the tank stays nearest for single-target bolts.
        float const dist = bot->GetExactDist2d(gx, gy);
        if (dist > 5.0f)
        {
            gx += (bot->GetPositionX() - gx) * (4.5f / dist);
            gy += (bot->GetPositionY() - gy) * (4.5f / dist);
        }
    }

    turn->Defending = true;
    if (post < 2)
        for (int source : {0, 1})
        {
            auto const& cast = state.Shared[source];
            if (!cast.Active || cast.Radius <= 0)
                continue;

            float const distance = bot->GetExactDist(cast.X, cast.Y, cast.Z);
            if (distance > cast.Radius && (source != post || distance > cast.Radius + 10.0f))
                continue;

            turn->X = cast.X;
            turn->Y = cast.Y;
            turn->Radius = cast.Radius * 0.8f;
            RaidTrace::Note("commit", "share", {}, enemies[source], post, int(distance * 100), bot->isMoving());
            if (distance > turn->Radius)
                MoveTo(bot->GetMapId(), cast.X, cast.Y, cast.Z, false, false, false, false,
                       MovementPriority::MOVEMENT_COMBAT, false, false, true);
            else if (bot->isMoving())
                bot->StopMoving();

            return !healer;
        }

    // Confirm pickup before dragging. A tank from the other assignment cannot satisfy this post.
    Unit* victim = enemy->GetVictim();
    bool const held =
        victim && std::any_of(state.Team.begin(), state.Team.end(),
                              [&](auto const& member)
                              { return member.Tank && member.Post == post && member.Guid == victim->GetGUID(); });
    bool const pickup = tank && post < 2 && !held && bot->IsValidAttackTarget(enemy);
    turn->LocalTank = tank && !pickup;
    turn->X = gx;
    turn->Y = gy;
    // A two-yard correction can restore sight across a ledge. An ordinary
    // stack tolerance would silently accept the blocked position.
    turn->Radius = guarding ? (healer ? (it->Support.Valid ? 0.8f : 3.f) : 1.5f) : 3.f;
    RaidTrace::Note("relay", healer ? "heal" : tank ? "tank" : "attack", {}, enemy, post, int(gx * 100), int(gy * 100));
    if (pickup && bot->GetExactDist(enemy) <= 29.0f)
    {
        if (AI_VALUE(Unit*, "current target") != enemy)
            return Attack(enemy);

        if (victim && botAI->DoSpecificAction("taunt spell", Event(), true))
        {
            RaidTrace::Note("taunt", "request", {}, enemy, post, state.Generation[0]);
            return true;
        }
    }

    if (pickup && victim)
    {
        gx = enemy->GetPositionX();
        gy = enemy->GetPositionY();
        if (state.Crossing[0])
        {
            turn->X = gx;
            turn->Y = gy;
            RaidTrace::Note("exchange", "close", {}, enemy, post, state.Generation[0], int(bot->GetExactDist(enemy)));
            if (bot->GetExactDist(enemy) < 25.0f)
            {
                if (bot->isMoving())
                    bot->StopMoving();

                return true;
            }
        }
    }

    // Let a committed local heal finish before moving the new owner.
    if (guarding && healer && !it->Reserve)
        if (Spell* heal = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            heal && heal->GetSpellInfo()->IsPositive() && heal->GetCastTimeRemaining() <= 550)
            return true;

    if (bot->GetExactDist(gx, gy, gz) > turn->Radius)
    {
        bool const moved = MoveTo(bot->GetMapId(), gx, gy, gz, false, false, false, false,
                                  MovementPriority::MOVEMENT_COMBAT, false, false, true);
        if (moved && guarding && state.Crossing[1] && it->Reserve && !healer)
            YieldChannelForTransfer(bot);

        SharePointRoute(bot, gx, gy, gz);
        if (moved || bot->isMoving())
            return true;
    }

    // Distant groups can have a different local recovery target than the raid leader.
    if (healer && !bot->IsNonMeleeSpellCast(false))
    {
        float const manaPct = bot->GetPowerPct(POWER_MANA);
        if (manaPct < 60.0f && botAI->HasSpell("shadowfiend") && botAI->CanCastSpell("shadowfiend", enemy) &&
            botAI->CastSpell("shadowfiend", enemy))
        {
            RaidTrace::Note("recovery", "shadowfiend", "local", enemy);
            return true;
        }
        if (manaPct < 55.0f && botAI->HasSpell("mana tide totem") && botAI->CanCastSpell("mana tide totem", bot) &&
            botAI->CastSpell("mana tide totem", bot))
        {
            RaidTrace::Note("recovery", "mana tide totem", "local", bot);
            return true;
        }
        if (manaPct < 55.0f && botAI->HasSpell("innervate"))
        {
            Player* lowestMedic = bot;
            float lowestMana = manaPct;
            for (auto const& member : state.Team)
            {
                if (!member.Healer)
                    continue;
                Player* ally = ObjectAccessor::GetPlayer(*bot, member.Guid);
                if (!ally || !ally->IsAlive() || bot->GetDistance(ally) > 38.0f || botAI->HasAura("innervate", ally))
                    continue;
                if (ally->GetPowerPct(POWER_MANA) < lowestMana)
                {
                    lowestMana = ally->GetPowerPct(POWER_MANA);
                    lowestMedic = ally;
                }
            }
            if (lowestMana < 55.0f && !botAI->HasAura("innervate", lowestMedic) &&
                botAI->CanCastSpell("innervate", lowestMedic) && botAI->CastSpell("innervate", lowestMedic))
            {
                RaidTrace::Note("recovery", "innervate", "local", lowestMedic);
                return true;
            }
        }
        if (manaPct < 60.0f && botAI->HasSpell("divine plea") && botAI->CanCastSpell("divine plea", bot) &&
            (!victim || !victim->IsPlayer() || victim->GetHealthPct() >= 75.0f) &&
            botAI->CastSpell("divine plea", bot))
        {
            RaidTrace::Note("recovery", "divine plea", "local", bot);
            return true;
        }
    }

    if (healer && guarding && !it->Reserve)
        return SupportWatch(botAI, bot, enemy, state, post);

    // Bridge reserve healer actively scans all living rear guards/tanks and active
    // bolt targets on both rear posts, healing the most endangered patient in range+LOS.
    if (healer && guarding && it->Reserve)
    {
        int bestPost = -1;
        float lowestHp = 90.0f;
        auto consider = [&](Player* cand, int rp)
        {
            if (!cand || !cand->IsAlive() || cand->GetGroup() != bot->GetGroup() || bot->GetDistance(cand) > 40.0f ||
                !bot->IsWithinLOSInMap(cand))
                return;
            if (cand->GetHealthPct() < lowestHp)
            {
                lowestHp = cand->GetHealthPct();
                bestPost = rp;
            }
        };
        for (int rp : {2, 3})
        {
            if (!enemies[rp] || state.Dead[rp])
                continue;
            if (Spell* inc = enemies[rp]->GetCurrentSpell(CURRENT_GENERIC_SPELL))
                consider(ObjectAccessor::GetPlayer(*bot, inc->m_targets.GetUnitTargetGUID()), rp);
            for (auto const& member : state.Team)
                if (!member.Healer && member.Post == rp)
                    consider(ObjectAccessor::GetPlayer(*bot, member.Guid), rp);
        }
        if (bestPost >= 2)
            return SupportWatch(botAI, bot, enemies[bestPost], state, bestPost);
    }

    // Front healers cover whichever front boss's victim is locally within 40y + LOS
    // (critical during pair-0 tank crossings, when the local tank still holds the peer boss).
    if (healer && post < 2 && !bot->IsNonMeleeSpellCast(false))
    {
        Player* localTank = nullptr;
        Unit* tankEnemy = nullptr;
        for (int fp : {post, post ^ 1})
        {
            if (!enemies[fp] || state.Dead[fp])
                continue;
            Unit* v = enemies[fp]->GetVictim();
            if (!v || !v->IsPlayer() || !v->IsAlive() || v->ToPlayer()->GetGroup() != bot->GetGroup())
                continue;
            if (bot->GetDistance(v) >= 40.0f || !bot->IsWithinLOSInMap(v))
                continue;
            if (!localTank || v->GetHealthPct() < localTank->GetHealthPct())
            {
                localTank = v->ToPlayer();
                tankEnemy = enemies[fp];
            }
        }
        if (localTank && localTank->GetHealthPct() < 80.0f)
        {
            if (TryTimelyHeal(botAI, bot, localTank, tankEnemy, nullptr))
                return true;

            if (localTank->GetHealthPct() >= 68.0f && bot->GetPowerPct(POWER_MANA) < 45.0f)
                for (auto spell : {"flash of light", "penance", "flash heal", "lesser healing wave", "nourish"})
                    if (botAI->HasSpell(spell) && botAI->CanCastSpell(spell, localTank) &&
                        botAI->CastSpell(spell, localTank))
                    {
                        RaidTrace::Note("support", spell, "primary_efficient", localTank);
                        return true;
                    }

            for (auto spell : {"holy light", "penance", "healing wave", "swiftmend", "nourish", "greater heal"})
                if (botAI->HasSpell(spell) && botAI->CanCastSpell(spell, localTank) &&
                    botAI->CastSpell(spell, localTank))
                {
                    RaidTrace::Note("support", spell, "primary", localTank);
                    return true;
                }
        }
    }

    if (healer || !bot->IsValidAttackTarget(enemy))
        return false;

    turn->Focus = true;
    if (post < 2 && !tank && !held &&
        std::any_of(state.Team.begin(), state.Team.end(),
                    [&](auto const& member)
                    {
                        if (!member.Tank || member.Post != post)
                            return false;

                        Player* owner = ObjectAccessor::GetPlayer(*bot, member.Guid);
                        return owner && owner->IsAlive();
                    }))
        return true;

    if (AI_VALUE(Unit*, "current target") != enemy)
        return Attack(enemy);

    return false;
}

// ---------------------------------------------------------------------------
// attack
// ---------------------------------------------------------------------------
void JsonAttackAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _targetsCsv = JsonKv(qual, "targets");
    _targetTokens = JsonSplit(_targetsCsv, ',');
    _excludeTokens = JsonSplit(JsonKv(qual, "exclude"), ',');
    _boss = JsonKv(qual, "boss");
    _nearestDetect = JsonKv(qual, "detect") == "nearest";
    _nearestSelect = JsonKv(qual, "select") == "nearest";
    _sticky = JsonKv(qual, "sticky", "1") != "0";
    _own = JsonKv(qual, "own") == "1";
    _maxHpPct = (float)std::atof(JsonKv(qual, "maxhp", "0").c_str());
    _maxRange = (float)std::atof(JsonKv(qual, "maxrange", "0").c_str());
}

bool JsonAttackAction::Execute(Event /*event*/)
{
    Unit* target = nullptr;
    Unit* current = context->GetValue<Unit*>("current target")->Get();

    auto isExcluded = [this](Unit* u) -> bool
    {
        if (!u || _excludeTokens.empty())
            return false;
        for (std::string const& ex : _excludeTokens)
            if (MatchesNameOrEntry(botAI, u, ex))
                return true;
        return false;
    };

    if (!_targetTokens.empty())
    {
        // Detection source: the threat list, or a nearby-NPC scan that also sees
        // OFF-THREAT objects (cocoons, freshly-spawned adds no one has aggro on).
        GuidVector candidates = _nearestDetect ? AI_VALUE(GuidVector, "nearest npcs")
                                               : AI_VALUE(GuidVector, "attackers");

        Unit* best = nullptr;
        float bestMetric = 0.0f;
        bool currentMatches = false;
        for (ObjectGuid const& guid : candidates)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || isExcluded(unit))
                continue;

            bool match = false;
            for (std::string const& token : _targetTokens)
                if (MatchesNameOrEntry(botAI, unit, token))
                {
                    match = true;
                    break;
                }
            if (!match || !bot->IsValidAttackTarget(unit))
                continue;

            // Optional candidate filters: only adds at/below a HP% (e.g. the 5%
            // Decimate chow) and/or within a range. When these zero out every
            // candidate the action falls back to the boss below, so "burst the
            // decimated chow, else tunnel the boss" needs no separate phase gate.
            if (_maxHpPct > 0.0f && unit->GetHealthPct() > _maxHpPct)
                continue;
            if (_maxRange > 0.0f && bot->GetExactDist2d(unit) > _maxRange)
                continue;

            if (unit == current)
                currentMatches = true;

            // Lower wins for both metrics: nearest distance, or lowest health %.
            float metric = _nearestSelect ? bot->GetExactDist2d(unit) : unit->GetHealthPct();
            if (!best || metric < bestMetric)
            {
                best = unit;
                bestMetric = metric;
            }
        }

        target = (currentMatches && _sticky) ? current : best;
    }

    // None of the priority targets up — fall back to the boss so DPS don't idle.
    if (!target && !_boss.empty())
    {
        std::string bossQuery = _boss;
        if (bossQuery == "*")
            bossQuery = RaidJsonMode::instance().EngagedBoss(bot->GetGUID());
        Unit* bossU = bossQuery.empty() ? AI_VALUE(Unit*, "boss target")
                                        : AI_VALUE2(Unit*, "find target", bossQuery);
        if (bossU && !isExcluded(bossU) && bot->IsValidAttackTarget(bossU))
            target = bossU;
    }

    if (!target)
        return false;

    auto* turn = RaidExecution::Turn::For(bot);
    if (turn && turn->LocalTank && !turn->Within(target->GetPositionX(), target->GetPositionY(), 12.0f))
    {
        RaidTrace::Note("guard", "attack", "remote", target);
        return false;
    }

    RaidTrace::Note("focus", {}, {}, target);
    if (current == target)
    {
        if (turn && _own)
        {
            turn->Focus = true;
            RaidTrace::Note("duty", "focus", {}, target);
        }
        RaidTrace::Note("satisfied", "target", {}, target);
        return false;
    }

    return Attack(target);
}

// ---------------------------------------------------------------------------
// move_to_target
// ---------------------------------------------------------------------------
void JsonMoveToTargetAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _targetsCsv = JsonKv(qual, "target");
    _boss = JsonKv(qual, "boss");
    // Default detect = nearest (proximity scan): the point of this shape is to run
    // to something the bot does NOT threaten yet (the pull), where a threat scan
    // would find nothing. "threat" is opt-in for the in-combat "close on my add".
    _nearestDetect = (JsonKv(qual, "detect", "nearest") != "threat");
    _distance = (float)std::atof(JsonKv(qual, "distance", "0").c_str());
    _thenCsv = JsonKv(qual, "then");
    _waitForCombat = JsonKv(qual, "wait") == "1";
    _crossGap = JsonKv(qual, "gap") == "1";
    _lastLogMs = 0;
    _reached = false;
    _everReached = false;
    _valid = !(_targetsCsv.empty() && _boss.empty());
}

bool JsonMoveToTargetAction::CrossGap(Unit* target)
{
    uint32 const now = getMSTime();
    if (_jumpedAt && bot->movespline && !bot->movespline->Finalized() && now - _jumpedAt < 4000)
        return true;

    float const z = bot->GetPositionZ();
    float const drop = z - target->GetPositionZ();
    if (drop < 4.0f || drop > 13.0f)
        return false;

    if (!_crossing.Ready)
    {
        if (_searchedAt && now - _searchedAt < 1500)
            return false;

        _searchedAt = now;
        auto height = [&](float x, float y)
        {
            return bot->GetMap()->GetHeight(bot->GetPhaseMask(), x, y, z + 2.0f, true, 30.0f);
        };
        _crossing = RaidRoute::FindCrossing({bot->GetPositionX(), bot->GetPositionY(), z},
                                            {target->GetPositionX(), target->GetPositionY(), target->GetPositionZ()},
                                            height);
        auto const& lip = _crossing.From;
        RaidTrace::Note("route", _crossing.Ready ? "lip" : "no gap", {}, target, int(lip.X * 100),
                        int(lip.Y * 100), int(lip.Z * 100));
        if (!_crossing.Ready)
            return false;
    }

    auto const& from = _crossing.From;
    auto const& to = _crossing.To;
    if (now - _searchedAt > 9000)
    {
        _crossing = {};
        return false;
    }

    if (bot->GetExactDist(from.X, from.Y, from.Z) > 1.25f)
    {
        MoveTo(bot->GetMapId(), from.X, from.Y, from.Z, false, false, false, true,
               MovementPriority::MOVEMENT_COMBAT, true, false, true);
        return true;
    }

    if (bot->GetExactDist2d(to.X, to.Y) > 14.0f || !bot->IsWithinLOS(to.X, to.Y, to.Z + 2.0f))
    {
        RaidTrace::Note("route", "obstructed", {}, target);
        _crossing = {};
        return false;
    }

    if (JumpTo(bot->GetMapId(), to.X, to.Y, to.Z, MovementPriority::MOVEMENT_COMBAT))
    {
        RaidTrace::Note("jump", "issued", {}, target, int(to.X * 100), int(to.Y * 100), int(to.Z * 100));
        _jumpedAt = now;
        _crossing = {};
    }
    return true;
}

bool JsonMoveToTargetAction::Execute(Event /*event*/)
{
    if (!_valid)
        return false;

    // FRESH-PULL RESET: when `.rjson pull` is called the RaidJsonMode pull-epoch
    // bumps; on mismatch with this action's last-seen, clear BOTH latches so we
    // re-climb to the NAMED `target` (re-establishes the MT/OT split). Required
    // because re-pulling a wipe doesn't clear the bot's IsInCombat() flag, so the
    // existing `!IsInCombat() && far` reset failed and `_everReached` survived --
    // seen in the kill-attempt log (2026-05-28): Gheed had _everReached=true from
    // a prior swap and headed to STALAGG on re-pull (his `then` nearest add) while
    // Luucious headed to FEUGEN, leaving each tank on the WRONG add and the add
    // they were *supposed* to tank with no one on it (DPS/healers there died).
    uint32 epoch = RaidJsonMode::instance().PullEpoch();
    if (epoch != _lastSeenPullEpoch)
    {
        _lastSeenPullEpoch = epoch;
        _crossing = {};
        _searchedAt = _jumpedAt = 0;
        _reached = false;
        _everReached = false;
    }

    // Pick the NEAREST live creature matching `target`. The candidate source is a
    // proximity scan by default so it sees off-threat adds (the pull); falls back
    // to the boss by name when no named target is alive.
    // After the bot has engaged once (_everReached), a rule with a `then` set re-paths
    // to the NEAREST of that set instead of the original named `target` -- so a tank
    // thrown to the other platform by Magnetic Pull climbs to the add it landed on, not
    // back to its original. Before the first reach, `target` drives the climb so the
    // initial MT/OT split holds.
    std::string const& activeCsv = (_everReached && !_thenCsv.empty()) ? _thenCsv : _targetsCsv;
    Unit* target = nullptr;
    if (!activeCsv.empty())
    {
        std::vector<std::string> tokens = JsonSplit(activeCsv, ',');
        GuidVector candidates = _nearestDetect ? AI_VALUE(GuidVector, "nearest npcs")
                                               : AI_VALUE(GuidVector, "attackers");
        float bestDist = 0.0f;
        for (ObjectGuid const& guid : candidates)
        {
            Unit* unit = botAI->GetUnit(guid);
            // A feigning add can still be alive while the next phase is already moving us away.
            if (!unit || !unit->IsAlive() || unit->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
                continue;
            bool match = false;
            for (std::string const& token : tokens)
                if (MatchesNameOrEntry(botAI, unit, token))
                {
                    match = true;
                    break;
                }
            if (!match)
                continue;
            float d = bot->GetExactDist(unit);
            if (!target || d < bestDist)
            {
                target = unit;
                bestDist = d;
            }
        }
        // Named triggers may resolve a target beyond the proximity cache during a crossing.
        if (!target && _crossGap)
            for (auto const& token : tokens)
            {
                Unit* named = AI_VALUE2(Unit*, "find target", token);
                if (!named || !named->IsAlive() || named->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
                    continue;

                if (!target || bot->GetExactDist(named) < bot->GetExactDist(target))
                    target = named;
            }
    }
    if (!target && !_boss.empty())
        target = AI_VALUE2(Unit*, "find target", _boss);

    if (!target)
        return false;

    if (_crossGap && !_reached && CrossGap(target))
        return true;

    float dist3d = bot->GetExactDist(target);

    // Climb-then-hand-off LATCH (per-bot). This action's only job is to CLIMB the bot
    // up to its add; once it has REACHED the add, the proven in-combat C++ owns
    // positioning from there (parks ranged at the anchor, swaps tanks on Magnetic
    // Pull). Driving past that point dragged healers off the anchor chasing the
    // moving add, and hauled a tank back to its original add after a swap. We latch
    // on REACHING -- NOT on "in combat": a bot flagged in combat early (an off-tank
    // taunting, or anyone caught by Static Field AoE while still on the ramp) must
    // keep climbing, not hand off to the C++ -- whose MoveTo can't climb -- and get
    // stuck at the bottom (the Magicguyman case). Re-arm only when plainly reset:
    // out of combat AND far from the add (a wipe / fresh pull), so the latch persists
    // through the whole engagement, including a Magnetic Pull that legitimately
    // throws a tank far from its NAMED add (it then tanks the nearest add via C++).
    if (!bot->IsInCombat() && dist3d > _distance + 10.0f)
    {
        // Genuine reset (wipe / fresh pull): out of combat AND far. Clear BOTH latches
        // so the next pull re-climbs to the named `target` and re-establishes the split.
        _reached = false;
        _everReached = false;
    }
    else if (_reached && !_thenCsv.empty() && dist3d > _distance + 40.0f)
    {
        // SWAP RECOVERY (in combat): a Magnetic Pull flung this tank far off its add
        // (e.g. z~338, 80y away). The in-combat C++ MoveTo can't climb back, so re-arm
        // the per-tick latch to drive a fresh exact_waypoint climb to the (now nearest,
        // via `then`) add. _everReached stays set, so it heads to the add it was thrown
        // onto, not the original. 40 > any normal melee jitter, so steady tanking (dist
        // ~6) never trips it -- only a real fling does.
        _reached = false;
    }
    if (dist3d <= _distance + 0.5f)
    {
        _reached = true;
        _everReached = true;
    }

    // Debug instrumentation, gated behind `RaidJson.Debug` (default OFF) and throttled
    // to ~1/s per bot. Watch the climb: the bot's Z should rise toward the target's Z;
    // reached=1 means handed off to the C++. Off by default because a 25-man pull spams
    // ~25 lines/sec to the console -- set `RaidJson.Debug = 1` in playerbots.conf and
    // `.reload config` when you actually need to watch a climb.
    uint32 now = getMSTime();
    bool throttleOk = (now - _lastLogMs > 1000);
    if (throttleOk)
        _lastLogMs = now;
    bool logTick = throttleOk && sConfigMgr->GetOption<bool>("RaidJson.Debug", false);
    if (logTick)
    {
        LOG_INFO("playerbots",
                 "[RaidJson][move_to_target] {} -> {} (entry {}): bot=({:.1f},{:.1f},{:.1f}) "
                 "target=({:.1f},{:.1f},{:.1f}) dist={:.1f} stopAt={:.1f} reached={} combat={}",
                 bot->GetName(), target->GetName(), target->GetEntry(),
                 bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(),
                 target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(),
                 dist3d, _distance, _reached ? 1 : 0, bot->IsInCombat() ? 1 : 0);
    }

    // Reached the add -> hand off: yield every tick so the in-combat C++ owns it.
    if (_reached)
        return false;

    // End the approach outside aggro range even if the next AI update comes late.
    if (_waitForCombat && !target->IsInCombat() && target->IsCreature())
    {
        constexpr float ApproachBuffer = 6.0f;
        float const stop = target->ToCreature()->GetAttackDistance(bot) + target->GetCombatReach() +
                           bot->GetCombatReach() + ApproachBuffer;
        if (dist3d <= stop + 1.0f || bot->isMoving())
            return true;

        G3D::Vector3 const goal(target->GetPositionX(), target->GetPositionY(), target->GetPositionZ());
        PathGenerator path(bot);
        if (!path.CalculatePath(goal.x, goal.y, goal.z) || (path.GetPathType() & PATHFIND_NOPATH))
            return true;

        // Follow the ramp up to its first intersection with the stop radius. The
        // target need not be in line of sight from the waiting point.
        G3D::Vector3 end(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        for (auto const& point : path.GetPath())
        {
            if ((point - goal).squaredLength() < stop * stop)
            {
                float const advance = (end - goal).length() - stop;
                if (advance > 0.0f)
                    end += (point - end).direction() * advance;

                break;
            }

            end = point;
        }

        MoveTo(bot->GetMapId(), end.x, end.y, end.z, false, false, false, true,
               MovementPriority::MOVEMENT_COMBAT);

        return true;
    }

    // Path to the unit's ACTUAL position with exact_waypoint=TRUE. This is the
    // crux: the default flags route MoveTo through SearchForBestPath, which DROPS
    // the destination Z and re-snaps to the SHORTEST-path surface -- from the floor
    // that's the slime directly under an elevated platform, so the bot walks across
    // the hazard to the spot UNDER the add and never climbs (CONFIRMED in the log:
    // bots reached the add's x,y but stayed at z~292 while the add sat at z~312).
    // exact_waypoint skips that snap and keeps the add's literal Z, so recast routes
    // up the ramp to the platform poly. generatePath stays on, so it's still a real
    // navmesh path (no straight-line clip). We aim at the unit's exact spot (not the
    // Unit-overload's stop-short point, which would land mid-air short of the ledge)
    // and rely on the distance yield above to stop once on top.
    bool issued = MoveTo(bot->GetMapId(),
                         target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(),
                         false, false, false, /*exact_waypoint=*/true,
                         MovementPriority::MOVEMENT_COMBAT);
    if (_crossGap && !_waitForCombat)
        SharePointRoute(bot, target->GetPositionX(), target->GetPositionY(), target->GetPositionZ());

    if (!issued && logTick)
        LOG_INFO("playerbots",
                 "[RaidJson][move_to_target] {} MoveTo({}) issued no fresh spline (dist={:.1f}) "
                 "-- throttled/duplicate; HOLDING tick to stay on the climb",
                 bot->GetName(), target->GetName(), dist3d);
    // HOLD the tick while still en route (we're past `distance`), even when this
    // call issued no fresh spline. A throttled/duplicate MoveTo returns false but the
    // bot is already mid-path; if we yielded here, a lower-priority action (autopilot
    // move / idle drink-and-loot / formation) would grab the tick and drag the bot
    // off the ramp -- the up/down oscillation seen in the logs (movetotarget FAILED
    // 7427x vs OK 205x). Owning the tick until arrival keeps the climb monotonic.
    return true;
}

// ---------------------------------------------------------------------------
// support_kite
// ---------------------------------------------------------------------------
void JsonSupportKiteAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _add = JsonKv(qual, "add");
    _spell = JsonKv(qual, "spell");
    _recover = JsonKv(qual, "recover");
    _radius = std::strtof(JsonKv(qual, "radius").c_str(), nullptr);
    _minHpPct = std::strtof(JsonKv(qual, "minhp").c_str(), nullptr);
    _intervalMs = std::strtoul(JsonKv(qual, "interval").c_str(), nullptr, 10);
    _lastCast = 0;
}

bool JsonSupportKiteAction::isUseful() { return !_add.empty() && !_spell.empty() && botAI->HasSpell(_spell); }

bool JsonSupportKiteAction::Execute(Event /*event*/)
{
    uint32 const id = AI_VALUE2(uint32, "spell id", _spell);
    SpellInfo const* info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
    if (!info || !bot->HasSpell(id) || info->PowerType != bot->getPowerType())
        return false;

    // Only follow adds already held by a friendly tank. Never attack an add for resources.
    std::vector<Unit*> pack;
    GuidVector const& nearby = AI_VALUE(GuidVector, "nearest npcs");
    for (ObjectGuid const& guid : nearby)
    {
        Unit* add = botAI->GetUnit(guid);
        if (!add || !add->IsAlive() || add->GetHealthPct() < _minHpPct || !MatchesNameOrEntry(botAI, add, _add))
            continue;

        Unit* victim = add->GetVictim();
        Player* tank = victim ? victim->ToPlayer() : nullptr;
        if (tank && tank != bot && bot->IsInRaidWith(tank) && botAI->IsTank(tank))
            pack.push_back(add);
    }
    if (pack.empty())
        return false;

    auto record = [&](char const* outcome)
    {
        if (RaidJsonMode::instance().IsTelemetryEnabled())
            RaidCoordinatorMgr::instance().GetFor(bot).RecordActionOutcome("support_kite:" + _spell, outcome);
    };

    // Yield to the regular rotation to replenish power on the boss when the recovery spell is unavailable.
    if (info->CalcPowerCost(bot, info->GetSchoolMask()) > int32(bot->GetPower(bot->getPowerType())))
    {
        if (!_recover.empty() && botAI->CastSpell(_recover, bot))
        {
            record("recover");
            return true;
        }
        record("low_power");
        return false;
    }

    Unit* center = nullptr;
    size_t bestCount = 0;
    float bestDistance = std::numeric_limits<float>::max();
    for (Unit* candidate : pack)
    {
        size_t const count = std::count_if(pack.begin(), pack.end(),
                                           [&](Unit* other) { return candidate->GetExactDist2d(other) <= _radius; });
        float const distance = bot->GetExactDist2d(candidate);
        if (count > bestCount || (count == bestCount && distance < bestDistance))
        {
            center = candidate;
            bestCount = count;
            bestDistance = distance;
        }
    }

    uint32 const now = getMSTime();
    if (bestDistance <= _radius && (!_lastCast || now - _lastCast >= _intervalMs) && botAI->CastSpell(_spell, bot))
    {
        _lastCast = now;
        record("cast");
        return true;
    }

    // Aim slightly ahead of the moving pack. Keep control between pulses so combat movement cannot drag us away.
    constexpr auto priority = MovementPriority::MOVEMENT_COMBAT;
    if (center && bestDistance > _radius * 0.4f && IsMovingAllowed() && !IsWaitingForLastMove(priority))
    {
        float const lead = center->isMoving() ? std::min(_radius * 0.5f, center->GetSpeed(MOVE_RUN) * 0.6f) : 0.0f;
        float const x = center->GetPositionX() + lead * std::cos(center->GetOrientation());
        float const y = center->GetPositionY() + lead * std::sin(center->GetOrientation());
        float z = center->GetPositionZ();
        bot->UpdateAllowedPositionZ(x, y, z);
        if (MoveTo(bot->GetMapId(), x, y, z, false, false, false, false, priority, true, false, true))
            record("follow");
    }
    return true;
}

// ---------------------------------------------------------------------------
// snare_area
// ---------------------------------------------------------------------------
void JsonSnareAreaAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _spells.clear();
    for (std::string const& s : JsonSplit(JsonKv(qual, "spells"), ','))
        _spells.push_back(s);
    _add = JsonKv(qual, "add");
    _boss = JsonKv(qual, "boss");
    std::string const target = JsonKv(qual, "target", "self");
    _targetMode = TargetMode::Self;
    if (target == "nearest")
        _targetMode = TargetMode::Nearest;
    else if (target == "leak")
        _targetMode = TargetMode::Leak;
    else if (target == "loose")
        _targetMode = TargetMode::Loose;
    else if (target == "incoming")
        _targetMode = TargetMode::Incoming;
    else if (target == "cluster")
        _targetMode = TargetMode::Cluster;
    _range = (float)std::atof(JsonKv(qual, "range", "0").c_str());
    _maxHpPct = (float)std::atof(JsonKv(qual, "maxhp", "0").c_str());
    _minHpPct = (float)std::atof(JsonKv(qual, "minhp", "0").c_str());
}

bool JsonSnareAreaAction::Execute(Event /*event*/)
{
    if (_spells.empty() || _add.empty())
        return false;

    // Off-threat-visible scan: chow are not on a kiter's / off-tank's threat list.
    GuidVector npcs = AI_VALUE(GuidVector, "nearest npcs");

    Unit* castTarget = nullptr;

    if (_targetMode == TargetMode::Self)
    {
        bool anyInRange = false;
        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || !MatchesNameOrEntry(botAI, unit, _add))
                continue;
            if (_maxHpPct > 0.0f && unit->GetHealthPct() > _maxHpPct)
                continue;
            if (_minHpPct > 0.0f && unit->GetHealthPct() < _minHpPct)
                continue;
            if (_range <= 0.0f || bot->GetExactDist2d(unit) <= _range)
            {
                anyInRange = true;
                break;
            }
        }
        if (!anyInRange)
            return false;
        castTarget = bot;
    }
    else if (_targetMode == TargetMode::Cluster)
    {
        Unit* bossRef = bot;
        if (!_boss.empty())
        {
            for (ObjectGuid const& guid : npcs)
            {
                Unit* unit = botAI->GetUnit(guid);
                if (unit && unit->IsAlive() && MatchesNameOrEntry(botAI, unit, _boss))
                {
                    bossRef = unit;
                    break;
                }
            }
        }

        std::vector<Unit*> candidates;
        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || !MatchesNameOrEntry(botAI, unit, _add))
                continue;
            if (_maxHpPct > 0.0f && unit->GetHealthPct() > _maxHpPct)
                continue;
            if (_minHpPct > 0.0f && unit->GetHealthPct() < _minHpPct)
                continue;
            if (_range > 0.0f && bot->GetExactDist2d(unit) > _range)
                continue;
            candidates.push_back(unit);
        }
        if (candidates.empty())
            return false;

        Unit* best = nullptr;
        uint32 bestNeighbors = 0;
        float bestDist = std::numeric_limits<float>::max();
        for (Unit* cand : candidates)
        {
            uint32 neighbors = 0;
            for (Unit* other : candidates)
                if (cand->GetExactDist2d(other) <= 10.0f)
                    ++neighbors;
            float dist = bossRef->GetExactDist2d(cand);
            if (!best || neighbors > bestNeighbors || (neighbors == bestNeighbors && dist < bestDist))
            {
                best = cand;
                bestNeighbors = neighbors;
                bestDist = dist;
            }
        }
        castTarget = best;
    }
    else
    {
        bool const incoming = _targetMode == TargetMode::Incoming;
        bool const intercept = incoming || _targetMode == TargetMode::Leak || _targetMode == TargetMode::Loose;
        Unit* ref = bot;
        if (intercept)
        {
            ref = nullptr;
            for (ObjectGuid const& guid : npcs)
            {
                Unit* unit = botAI->GetUnit(guid);
                if (unit && unit->IsAlive() && !_boss.empty() && MatchesNameOrEntry(botAI, unit, _boss))
                {
                    ref = unit;
                    break;
                }
            }
            if (!ref)
                return false;
        }

        struct Cand
        {
            Unit* unit;
            uint8 tier;  // 0 = targeting boss (fresh leak!), 1 = targeting non-tank/non-self, 2 = already held by tank or self
            float dist;
        };
        std::vector<Cand> cands;
        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive() || !MatchesNameOrEntry(botAI, unit, _add))
                continue;
            if (_maxHpPct > 0.0f && unit->GetHealthPct() > _maxHpPct)
                continue;
            if (_minHpPct > 0.0f && unit->GetHealthPct() < _minHpPct)
                continue;
            float const dist = incoming ? bot->GetExactDist2d(unit) : ref->GetExactDist2d(unit);
            if (_range > 0.0f && dist > _range)
                continue;
            uint8 tier = 1;
            if (intercept)
            {
                Unit* v = unit->GetVictim();
                if (!v || v == ref)
                    tier = 0;  // untagged / running straight at boss
                else if (v == bot)
                    tier = 2;  // already held by this kiter
                else
                {
                    Player* vp = v->ToPlayer();
                    if (vp && botAI->IsTank(vp))
                        tier = 2;  // already held by a tank
                }
            }
            if ((incoming && tier != 0) || (_targetMode == TargetMode::Loose && tier == 2))
                continue;
            cands.push_back({unit, tier, dist});
        }
        if (cands.empty())
            return false;

        std::sort(cands.begin(), cands.end(), [](Cand const& a, Cand const& b) {
            if (a.tier != b.tier)
                return a.tier < b.tier;
            return a.dist < b.dist;
        });

        // Try candidates in priority order so an out-of-range add on the far side of the room
        // never blocks intercepting an untanked leak right in front of this bot.
        for (Cand const& c : cands)
        {
            if (incoming)
            {
                // Reserve just this target while the projectile is in flight. Release immediately on failure.
                auto& coord = RaidCoordinatorMgr::instance().GetFor(bot);
                std::string const slot = "incoming:" + std::to_string(c.unit->GetGUID().GetCounter());
                if (!coord.TryClaimSlot(slot, bot->GetGUID(), 1000u, 1, bot->GetName(), _add))
                    continue;
                for (std::string const& spell : _spells)
                {
                    if (botAI->CastSpell(spell, c.unit))
                    {
                        if (RaidJsonMode::instance().IsTelemetryEnabled())
                            coord.RecordActionOutcome("snare_area:incoming", bot->GetName());
                        return true;
                    }
                }
                coord.ReleaseSlot(slot, bot->GetGUID());
                continue;
            }
            for (std::string const& spell : _spells)
                if (botAI->CastSpell(spell, c.unit))
                {
                    if (intercept && RaidJsonMode::instance().IsTelemetryEnabled())
                    {
                        char const* key = _targetMode == TargetMode::Loose ? "snare_area:loose" : "snare_area:leak";
                        constexpr std::array outcomes = {"untagged_or_boss", "other", "tank_or_self"};
                        RaidCoordinatorMgr::instance().GetFor(bot).RecordActionOutcome(key, outcomes[c.tier]);
                    }
                    return true;
                }
        }
        return false;
    }

    // Try each listed spell in order; the first the bot knows and has off cooldown
    // fires (CastSpell returns false otherwise), so one rule serves every class.
    for (std::string const& spell : _spells)
        if (botAI->CastSpell(spell, castTarget))
            return true;

    return false;
}

// ---------------------------------------------------------------------------
// tank_swap
// ---------------------------------------------------------------------------
void JsonTankSwapAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _aura = JsonKv(qual, "aura");
    _boss = JsonKv(qual, "boss");
    _stacks = (uint32)std::strtoul(JsonKv(qual, "stacks", "1").c_str(), nullptr, 10);
    if (_stacks == 0)
        _stacks = 1;
    _nearestDetect = JsonKv(qual, "detect") == "nearest";
    _watchMainTank = JsonKv(qual, "watch") == "maintank";
}

bool JsonTankSwapAction::Execute(Event /*event*/)
{
    if (_aura.empty() || !botAI->IsTank(bot))
        return false;

    Unit* boss = nullptr;
    if (_nearestDetect)
    {
        // Proximity find so a taunter that never threatens the boss (a Gluth chow
        // off-tank) can still locate him.
        GuidVector npcs = AI_VALUE(GuidVector, "nearest npcs");
        for (ObjectGuid const& guid : npcs)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (unit && unit->IsAlive() && MatchesNameOrEntry(botAI, unit, _boss))
            {
                boss = unit;
                break;
            }
        }
    }
    else
    {
        boss = AI_VALUE2(Unit*, "find target", _boss);
    }
    if (!boss)
        return false;

    Unit* victim = boss->GetVictim();

    // I'm the ACTIVE tank (the boss is on me): hold it and go ham. Re-acquire the
    // boss if I drifted off it, otherwise YIELD so my own rotation pounds it
    // (nothing else is wired for the dedicated swap tank, so the tick falls through
    // to its normal combat = full threat/DPS on the boss).
    if (victim == bot)
    {
        if (bot->GetVictim() != boss)
            return Attack(boss);
        return false;
    }

    // I'm an OFF tank. Whose load triggers my taunt?
    //   watch=victim (default): the boss's current victim -> symmetric ping-pong,
    //     each tank takes over when the other hits the cap (standard 2-tank swap).
    //   watch=maintank: the designated main tank, and only the PRIMARY relief tank
    //     (assist #0) acts, so several off-tanks don't all pile on (one covers
    //     while the MT detoxes).
    bool eligible = _watchMainTank ? botAI->IsAssistTankOfIndex(bot, 0) : true;
    Unit* watched = _watchMainTank ? AI_VALUE(Unit*, "main tank") : victim;

    // checkStack (5th arg) returns the aura only at >= _stacks stacks, so the null
    // check is the "watched tank is loaded?" gate.
    if (eligible && watched && watched != bot &&
        botAI->GetAura(_aura, watched, false, false, (int)_stacks))
    {
        // Take over: get on the boss, then FORCE the class taunt. DoSpecificAction
        // bypasses relevance, so a suppressed auto-taunt elsewhere can't block it.
        if (bot->GetVictim() != boss)
            return Attack(boss);
        return botAI->DoSpecificAction("taunt spell", Event(), true);
    }

    // Not my turn. The MAIN tank YIELDS so its own attack/stack rules keep it
    // tanking the boss (and holding threat to take back) — it must engage on the
    // pull, not stand idle. A dedicated swap OFF tank STANDS READY (owns the tick)
    // so it doesn't fall through to generic combat and hit the boss before the swap
    // is due. A non-eligible off tank (maintank-mode, not the relief tank) yields so
    // its other rules (e.g. holding adds) run instead.
    if (botAI->IsMainTank(bot))
        return false;
    return eligible;
}

// ---------------------------------------------------------------------------
// tank_adds
// ---------------------------------------------------------------------------
void JsonTankAddsAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _addName = JsonKv(qual, "add");
    _bossName = JsonKv(qual, "boss");
}

bool JsonTankAddsAction::Execute(Event /*event*/)
{
    if (_addName.empty())
        return false;

    // Only the first off-tank shepherds adds; others stay on their jobs.
    if (!botAI->IsAssistTankOfIndex(bot, 0))
        return false;

    GuidVector attackers = AI_VALUE(GuidVector, "attackers");
    std::vector<Unit*> adds;
    for (ObjectGuid const& guid : attackers)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsAlive() && botAI->EqualLowercaseName(unit->GetName(), _addName))
            adds.push_back(unit);
    }
    if (adds.empty())
        return false;

    // Rally point: where the main tank holds the boss (so adds get cleaved on
    // the boss). Fall back to the boss's own position.
    bool haveRally = false;
    float rallyX = 0.0f, rallyY = 0.0f, rallyZ = 0.0f;
    Unit* mt = AI_VALUE(Unit*, "main tank");
    if (mt && mt->IsAlive() && mt != bot)
    {
        rallyX = mt->GetPositionX();
        rallyY = mt->GetPositionY();
        rallyZ = mt->GetPositionZ();
        haveRally = true;
    }
    else if (!_bossName.empty())
    {
        if (Unit* boss = AI_VALUE2(Unit*, "find target", _bossName))
        {
            rallyX = boss->GetPositionX();
            rallyY = boss->GetPositionY();
            rallyZ = boss->GetPositionZ();
            haveRally = true;
        }
    }

    // Prefer the nearest add not already held by a tank; else keep beating the
    // nearest so we hold threat while moving.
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
        bool heldByTank = victim && victim->ToPlayer() && botAI->IsTank(victim->ToPlayer());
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

    if (haveRally && bot->GetExactDist2d(rallyX, rallyY) > 5.0f)
        return MoveTo(bot->GetMapId(), rallyX, rallyY, rallyZ, false, false, false, false,
                      MovementPriority::MOVEMENT_COMBAT);

    return false;
}

// ---------------------------------------------------------------------------
// timed_safe_zone  (generic form of HeiganDanceAction)
// ---------------------------------------------------------------------------
static Unit* ActFindBoss(PlayerbotAI* botAI, AiObjectContext* context, std::string const& bossName);

bool JsonTimedSafeZoneAction::FindCover(float& x, float& y, float& z)
{
    Unit* source = ActFindBoss(botAI, context, _coverSource);
    if (!source || !source->IsAlive() || !bot->IsInMap(source))
        return false;

    constexpr float searchRange = 80.0f;
    constexpr float maxHeightDifference = 5.0f;
    float best = searchRange;
    bool found = false;
    auto const floor = [this](float px, float py, float pz)
    { return bot->GetMap()->GetHeight(px, py, pz + 2.0f, true, 7.0f); };
    auto const blocked = [this](RaidRoute::Edge from, RaidRoute::Edge to)
    {
        return !bot->GetMap()->isInLineOfSight(from.X, from.Y, from.Z, to.X, to.Y, to.Z, bot->GetPhaseMask(),
                                               LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::M2);
    };
    RaidRoute::Edge const origin{source->GetPositionX(), source->GetPositionY(), source->GetPositionZ()};
    std::list<WorldObject*> objects;
    Acore::AllWorldObjectsInRange check(bot, searchRange);
    Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(bot, objects, check,
                                                                           GRID_MAP_TYPE_MASK_GAMEOBJECT);
    Cell::VisitObjects(bot, searcher, searchRange);

    uint32 visible = 0;
    // A summoned blocker can predate the marker and outlive the marked player.
    for (WorldObject* object : objects)
    {
        GameObject* block = object->ToGameObject();
        if (!block || block->GetOwnerGUID() != source->GetGUID() || !block->isSpawned() || !block->m_model ||
            !block->m_model->isEnabled() || !bot->CanSeeOrDetect(block, false, true) ||
            std::abs(block->GetPositionZ() - bot->GetPositionZ()) > maxHeightDifference)
            continue;

        ++visible;
        RaidRoute::Edge goal;
        RaidRoute::Edge const center{block->GetPositionX(), block->GetPositionY(), block->GetPositionZ()};
        if (!RaidRoute::Shadow(origin, center, _coverOffset, bot->GetCollisionHeight(), floor, blocked, goal))
            continue;

        float const travel = bot->GetExactDist2d(goal.X, goal.Y);
        if (travel >= best)
            continue;

        best = travel;
        x = goal.X;
        y = goal.Y;
        z = goal.Z;
        found = true;
    }

    if (_blockCount && ((!_coverSeen && visible < _blockCount) || !found))
        return false;

    // Committing to shelter ends melee on the source, even when the shadow is in reach.
    if (found && bot->GetVictim() == source && bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING))
    {
        bot->AttackStop();
        RaidTrace::Note("cover_pause", _coverAura, {}, source);
    }

    if (RaidTrace::Active() && (found || !_coverSeen))
        RaidTrace::Note("cover", _coverAura, found ? "block" : "fallback", source, int(x * 100), int(y * 100),
                        int(_tol * 100));

    return found;
}

bool JsonTimedSafeZoneAction::DynamicCover()
{
    auto* turn = RaidExecution::Turn::For(bot);
    if (!turn || turn->Defending)
        return false;
    if (botAI->HasAura(_coverAura, bot))
    {
        _coverSeen = true;
        return false;
    }

    float x, y, z;
    bool const shelter = FindCover(x, y, z);
    if (!shelter)
    {
        if (_coverSeen)
        {
            RaidTrace::Note("cover_release", _coverAura);
            return false;
        }

        auto& coordinator = RaidCoordinatorMgr::instance().GetFor(bot);
        if (!coordinator.SpreadSlot(bot, _spread, _interval, x, y))
            return false;

        z = bot->GetMapHeight(x, y, bot->GetPositionZ() + 2.0f, true, 7.0f);
        if (std::abs(z - bot->GetPositionZ()) > 5.0f)
            return false;
        RaidTrace::Note("stage", _coverAura, {}, nullptr, int(x * 100), int(y * 100), int(z * 100));
    }
    else
        _coverSeen = true;

    turn->Defending = true;
    turn->X = x;
    turn->Y = y;
    turn->Radius = _tol;
    // A rotation attack can re-enable melee even without moving. Leave the healing queue open.
    if (bot->GetExactDist2d(x, y) <= _tol)
        return shelter && !botAI->IsHeal(bot);

    bool const issued = MoveTo(bot->GetMapId(), x, y, z, false, false, false, true, MovementPriority::MOVEMENT_COMBAT,
                               true, false, true);
    if (issued && shelter)
        YieldChannelForTransfer(bot);
    SharePointRoute(bot, x, y, z);
    return issued || bot->isMoving();
}

void JsonTimedSafeZoneAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _zones.clear();
    _pattern.clear();
    _repeatFrom = static_cast<uint32>(std::strtoul(JsonKv(qual, "repeat", "0").c_str(), nullptr, 10));
    _coverAura = JsonKv(qual, "cover");
    _coverSource = JsonKv(qual, "source");
    _blockCount = uint32(std::atoi(JsonKv(qual, "count", "0").c_str()));
    _spread = float(std::atof(JsonKv(qual, "spread", "0").c_str()));
    _coverOffset = static_cast<float>(std::atof(JsonKv(qual, "offset", "0").c_str()));
    _routeEpoch = RaidJsonMode::instance().PullEpoch();
    _valid = false;
    // A re-qualify (reload with edited params) is a fresh action — drop the clock.
    _phaseStartMs = 0;
    _lastSeenMs = 0;

    for (std::string const& tok : JsonSplit(JsonKv(qual, "zones"), ','))
        _zones.push_back((float)std::atof(tok.c_str()));
    for (std::string const& tok : JsonSplit(JsonKv(qual, "pattern"), ','))
        _pattern.push_back((uint8)std::atoi(tok.c_str()));

    _z = (float)std::atof(JsonKv(qual, "z", "0").c_str());
    _firstAt = (uint32)std::strtoul(JsonKv(qual, "first", "0").c_str(), nullptr, 10);
    _interval = (uint32)std::strtoul(JsonKv(qual, "interval", "0").c_str(), nullptr, 10);
    _hold = JsonKv(qual, "hold") == "1";
    _castWhileMoving = JsonKv(qual, "cw") == "1";
    std::string tol = JsonKv(qual, "tol", "5.0");
    _tol = (float)std::atof(tol.c_str());

    if (_blockCount)
    {
        _tol = 1.0f;
        _valid = !_coverAura.empty() && _spread > 0.0f && _interval > 0;
        return;
    }

    // Need an even, non-empty zone list, a pattern, a positive interval, and every
    // pattern index must resolve to a zone we actually have.
    if (_zones.size() >= 2 && (_zones.size() % 2 == 0) && _repeatFrom < _pattern.size() && _interval > 0)
    {
        _valid = true;
        for (uint8 idx : _pattern)
            if ((size_t)idx * 2 + 1 >= _zones.size())
            {
                _valid = false;
                break;
            }
    }
}

bool JsonTimedSafeZoneAction::Execute(Event /*event*/)
{
    if (!_valid)
        return false;

    uint32 now = getMSTime();

    // Per-bot phase clock. The rule's trigger only lets this run during its phase,
    // so the action sits dormant for the whole *other* phase. Anchor on first run
    // and re-anchor after a long idle gap (the dormancy between same-phase windows)
    // — that gap IS the phase boundary. The threshold must stay well above a single
    // cast/channel: a casting bot parks its AI (nextCheckDelay = castTime) so this
    // isn't re-entered for the cast's duration; at a low threshold every nuke would
    // look like a phase change and reset the clock every cast. 30s clears the
    // longest channel yet sits under any same-phase dormancy. (Mirrors the proven
    // HeiganDanceAction threshold reasoning.)
    constexpr uint32 kStaleGapMs = 30000;
    uint32 epoch = RaidJsonMode::instance().PullEpoch();
    bool fresh = (_phaseStartMs == 0 || _routeEpoch != epoch);
    _routeEpoch = epoch;
    bool longGap = (_lastSeenMs != 0) && (now - _lastSeenMs > kStaleGapMs);
    if (fresh || longGap)
    {
        _phaseStartMs = now;
        _coverSeen = false;
    }
    _lastSeenMs = now;

    if (_blockCount)
        return DynamicCover();

    // Which eruption are we on, and therefore which zone is safe. Before the first
    // eruption the safe zone is pattern[0]; after it the index walks the pattern.
    uint32 elapsed = now - _phaseStartMs;
    uint32 k = (elapsed < _firstAt) ? 0u : (elapsed - _firstAt) / _interval + 1u;
    uint8 idx = _pattern[RaidRoute::Step(k, _pattern.size(), _repeatFrom)];
    float x = _zones[idx * 2];
    float y = _zones[idx * 2 + 1];
    float z = _z;
    if (!_coverAura.empty() && k > 0)
    {
        if (botAI->HasAura(_coverAura, bot))
        {
            _coverSeen = true;
            return false;
        }

        bool const found = FindCover(x, y, z);
        if (_coverSeen && !found)
        {
            RaidTrace::Note("cover_release", _coverAura);
            return false;
        }

        _coverSeen = found;
        if (RaidJsonMode::instance().IsTelemetryEnabled())
            RaidCoordinatorMgr::instance().GetFor(bot).RecordActionOutcome("take_cover", found ? "block" : "fallback");
    }

    // Already on the safe zone.
    if (bot->IsWithinDist2d(x, y, _tol))
    {
        // Tight cadence (hold=1): own the tick rather than hand back — a started
        // cast parks the AI past the next eruption, so the bot would eat a wave
        // mid-cast. Interrupt anything carried in and hold. Costs nothing when the
        // boss is unattackable for the phase anyway.
        if (_hold)
        {
            bot->CastStop();
            return true;
        }
        // Loose cadence (hold=0): yield so DPS / heal rotations run between
        // eruptions — there's ample time to cast and still relocate.
        return false;
    }

    // En route to the safe zone.
    if (_castWhileMoving)
    {
        // Yield the tick so the bot's own rotation fires INSTANTS while we
        // relocate. PlayerbotAI::CanCastSpell refuses cast-time spells while the
        // bot is moving, so only instants come out -- no risk of rooting mid-cast
        // into an eruption. A companion json-raid `suppress` rule must zero the
        // movement-hijackers (avoid aoe / reach spell / combat formation move /
        // flee) for this phase, else they'd grab the yielded tick and pull the bot
        // off-route. The MoveTo movement generator persists across the yielded
        // ticks; we re-issue it each tick (deduped) so the dance keeps steering at
        // top relevance and just hands the *rest* of the tick to the rotation.
        // Don't InterruptSpell here -- starting the move already cancels any
        // carried-in cast-time spell, and we want this tick's instant to land.
        MoveTo(bot->GetMapId(), x, y, z, false, false, false, false,
               MovementPriority::MOVEMENT_COMBAT);
        return false;
    }

    // Default: hold the tick. MoveTo returns false once the move is a duplicate,
    // and yielding there would let a lower-priority cast halt the bot mid-floor.
    // Holding keeps the dance owning movement until the bot reaches the safe zone.
    bot->CastStop();
    MoveTo(bot->GetMapId(), x, y, z, false, false, false, false,
           MovementPriority::MOVEMENT_COMBAT);
    return true;
}

// ---------------------------------------------------------------------------
// Helpers shared by Phase 3 actions
// ---------------------------------------------------------------------------
static std::string ActToLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

static bool ActIsDigits(std::string const& s)
{
    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

static bool ActIEquals(std::string const& a, std::string const& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

static Unit* ActFindBoss(PlayerbotAI* botAI, AiObjectContext* context, std::string const& bossName)
{
    std::string query = bossName;
    if (query.empty() || query == "*")
    {
        if (Player* bot = botAI ? botAI->GetBot() : nullptr)
            query = RaidJsonMode::instance().EngagedBoss(bot->GetGUID());
        if (query.empty() || query == "*")
            return AI_VALUE(Unit*, "boss target");
    }
    if (Unit* u = AI_VALUE2(Unit*, "find target", query))
        return u;
    GuidVector npcs = AI_VALUE(GuidVector, "nearest npcs");
    for (ObjectGuid const& g : npcs)
    {
        Unit* u = botAI->GetUnit(g);
        if (u && u->IsAlive() && MatchesNameOrEntry(botAI, u, query))
            return u;
    }
    return nullptr;
}

static Unit* ActFindLowestGroupMember(PlayerbotAI* botAI, AiObjectContext* context, bool tanksOnly,
                                      std::string const& aura = "", bool auraPresent = true, float maxRange = 0.0f)
{
    Player* bot = botAI->GetBot();
    GuidVector members = AI_VALUE(GuidVector, "group members");
    Unit* best = nullptr;
    float bestHp = 101.0f;
    for (ObjectGuid const& g : members)
    {
        Unit* u = botAI->GetUnit(g);
        if (!u || !u->IsAlive())
            continue;
        if (maxRange > 0.0f && u != bot && bot->GetExactDist2d(u) > maxRange)
            continue;
        if (tanksOnly)
        {
            Player* p = u->ToPlayer();
            if (!p || !botAI->IsTank(p))
                continue;
        }
        if (!aura.empty())
        {
            bool has = botAI->HasAura(aura, u);
            if (has != auraPresent)
                continue;
        }
        float hp = u->GetHealthPct();
        if (hp < bestHp)
        {
            bestHp = hp;
            best = u;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
// avoid_aoe_ground (proactive DynamicObject ground-AoE dodge)
// ---------------------------------------------------------------------------
void JsonAvoidAoeGroundAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _spellTokens = JsonSplit(JsonKv(qual, "spells"), ',');
    _minRadius = (float)std::atof(JsonKv(qual, "radius", "8.0").c_str());
    if (_minRadius < 2.0f)
        _minRadius = 2.0f;
    _minInterval = (uint32)std::strtoul(JsonKv(qual, "interval", "700").c_str(), nullptr, 10);
}

bool JsonAvoidAoeGroundAction::Execute(Event /*event*/)
{
    std::list<WorldObject*> objs;
    float const searchRadius = 35.0f;
    Acore::AllWorldObjectsInRange check(bot, searchRadius);
    Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(
        bot, objs, check, GRID_MAP_TYPE_MASK_DYNAMICOBJECT);
    Cell::VisitObjects(bot, searcher, searchRadius);

    DynamicObject* threatObj = nullptr;
    float threatEscapeRadius = 0.0f;
    float nearestDist = std::numeric_limits<float>::max();

    for (WorldObject* obj : objs)
    {
        if (obj->GetTypeId() != TYPEID_DYNAMICOBJECT)
            continue;
        DynamicObject* dynObj = static_cast<DynamicObject*>(obj);

        // Skip friendly AoEs (player Consecration, Blizzard, D&D, etc.)
        Unit* caster = dynObj->GetCaster();
        if (caster)
        {
            if (caster->ToPlayer() && !bot->IsHostileTo(caster))
                continue;
            if (!bot->IsHostileTo(caster))
                continue;
        }

        uint32 sid = dynObj->GetSpellId();
        SpellInfo const* info = sSpellMgr->GetSpellInfo(sid);

        if (!_spellTokens.empty())
        {
            bool match = false;
            for (std::string const& tok : _spellTokens)
            {
                if (ActIsDigits(tok))
                {
                    if (sid == (uint32)std::strtoul(tok.c_str(), nullptr, 10))
                    {
                        match = true;
                        break;
                    }
                }
                else if (info && ActIEquals(std::string(info->SpellName[0]), tok))
                {
                    match = true;
                    break;
                }
            }
            if (!match)
                continue;
        }

        float dangerRadius = std::max(dynObj->GetRadius() + 2.5f, _minRadius);
        float dist = bot->GetExactDist2d(dynObj);
        if (dist <= dangerRadius && dist < nearestDist)
        {
            nearestDist = dist;
            threatObj = dynObj;
            threatEscapeRadius = dangerRadius + 2.0f;
        }
    }

    if (!threatObj)
        return false;

    // Cancel non-instant casts so casters immediately step out of Rain of Fire / Void Zones
    if (bot->HasUnitState(UNIT_STATE_CASTING))
        bot->CastStop();

    bool fled = FleePosition(threatObj->GetPosition(), threatEscapeRadius, _minInterval);
    if (RaidJsonMode::instance().IsTelemetryEnabled())
        RaidCoordinatorMgr::instance().GetFor(bot).RecordActionOutcome("avoid_aoe_ground", fled ? "fled" : "flee_throttled");
    return fled;
}

static std::string ActClassifySpellReject(Player* bot, PlayerbotAI* botAI, AiObjectContext* context,
                                          std::string const& spellName, Unit* target)
{
    if (!bot || !botAI)
        return "invalid";
    if (bot->HasAuraType(SPELL_AURA_MOD_SILENCE))
        return "silenced";
    if (bot->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING))
        return "cc_stunned";
    if (bot->HasUnitState(UNIT_STATE_CASTING))
        return "already_casting";

    uint32 sid = context->GetValue<uint32>("spell id", spellName)->Get();
    if (sid == 0)
        return "spell_id_zero";

    if (bot->GetSpellHistory()->HasCooldown(sid))
        return "on_cd";

    if (target && target != bot)
    {
        if (!bot->IsWithinLOSInMap(target))
            return "no_los";

        if (SpellInfo const* info = sSpellMgr->GetSpellInfo(sid))
        {
            bool positive = !bot->IsHostileTo(target);
            float maxR = info->GetMaxRange(positive, bot);
            if (maxR > 0.0f && bot->GetExactDist2d(target) > maxR + 1.5f)
                return "out_of_range";
        }
    }

    if (target && target->HasAura(25771) &&
        (spellName == "lay on hands" || spellName == "hand of protection" || spellName == "divine shield"))
        return "forbearance";

    if (SpellInfo const* info = sSpellMgr->GetSpellInfo(sid))
    {
        if (info->PowerType == POWER_MANA)
        {
            int32 cost = info->CalcPowerCost(bot, info->GetSchoolMask());
            if (cost > 0 && int32(bot->GetPower(POWER_MANA)) < cost)
                return "no_mana";
        }
    }
    return "can_cast_false";
}

// ---------------------------------------------------------------------------
// coordinated_cd (RaidCoordinator staggered CD rotation)
// ---------------------------------------------------------------------------
void JsonCoordinatedCdAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _channel = JsonKv(qual, "channel", "raid_cd");
    _pressure = JsonKv(qual, "pressure") == "1";
    _spells = JsonSplit(JsonKv(qual, "spells"), ',');
    _targetMode = JsonKv(qual, "target", "self");
    _durationMs = (uint32)std::strtoul(JsonKv(qual, "dur", "10000").c_str(), nullptr, 10);
    _gapMs = (uint32)std::strtoul(JsonKv(qual, "gap", "8000").c_str(), nullptr, 10);
    _autoCancelMs = std::strtoul(JsonKv(qual, "cancel", "0").c_str(), nullptr, 10);
    _callout = JsonKv(qual, "callout");
}

Unit* JsonCoordinatedCdAction::RecoveryTarget()
{
    Group* group = bot->GetGroup();
    if (!group || !bot->IsInCombat() || bot->HasUnitState(UNIT_STATE_CASTING))
        return nullptr;

    bool single = _targetMode == "lowest_mana_healer";
    bool party = _spells.front() == "mana tide totem";
    float sum = 0.0f;
    float lowest = 100.0f;
    unsigned living = 0;
    unsigned low = 0;
    Player* target = nullptr;
    for (ObjectGuid const& id : AI_VALUE(GuidVector, "group members"))
    {
        Unit* member = botAI->GetUnit(id);
        Player* healer = member ? member->ToPlayer() : nullptr;
        if (!healer || !healer->IsAlive() || !botAI->IsHeal(healer) || !healer->GetMaxPower(POWER_MANA) ||
            !bot->IsInMap(healer) || bot->GetExactDist(healer) > (party ? 30.0f : 40.0f) ||
            (party && group->GetMemberGroup(id) != group->GetMemberGroup(bot->GetGUID())))
            continue;

        float mana = 100.0f * healer->GetPower(POWER_MANA) / healer->GetMaxPower(POWER_MANA);
        sum += mana;
        ++living;
        low += mana < 60.0f;
        if (mana < lowest && (!single || (!botAI->HasAura("innervate", healer) && bot->IsWithinLOSInMap(healer))))
        {
            target = healer;
            lowest = mana;
        }
    }

    if (!living || !target)
        return nullptr;

    float mean = sum / living;
    uint32 now = getMSTime();
    uint32 epoch = RaidJsonMode::instance().PullEpoch();
    if (_manaEpoch != epoch || !_sampleMs || now - _sampleMs > 15000)
    {
        _sampleMs = now;
        _manaEpoch = epoch;
        _meanMana = mean;
        _drain = 0.0f;
    }
    else if (now - _sampleMs >= 3000)
    {
        _drain = (_meanMana - mean) * 1000.0f / (now - _sampleMs);
        _meanMana = mean;
        _sampleMs = now;
    }

    bool needed = RaidExecution::Pressure(lowest, mean, _drain, low, living, single);
    RaidTrace::Note("pressure", _spells.front(), needed ? "needed" : "wait", target, int(lowest * 10), int(mean * 10),
                    int(_drain * 100));
    if (!needed)
        return nullptr;

    return single ? target : bot;
}

bool JsonCoordinatedCdAction::Execute(Event /*event*/)
{
    if (_spells.empty())
        return false;

    // Check if this bot actually knows at least one spell in the list so telemetry
    // isn't polluted by other classes matching broad roles (e.g. role: "all").
    bool knowsAny = false;
    for (std::string const& sp : _spells)
    {
        if (botAI->HasSpell(sp))
        {
            knowsAny = true;
            break;
        }
    }
    if (!knowsAny)
        return false;

    RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
    std::string const actKey = "coordinated_cd:" + _channel;
    if (_pressure)
    {
        if (auto* turn = RaidExecution::Turn::For(bot))
            turn->Recovery = true;

        uint32 sid = context->GetValue<uint32>("spell id", _spells.front())->Get();
        if (!sid || bot->GetSpellHistory()->HasCooldown(sid))
        {
            RaidTrace::Note("recovery", _spells.front(), sid ? "cooldown" : "unknown");
            return false;
        }
    }

    if (!coord.IsCooldownChannelAvailable(_channel, bot->GetGUID(), _gapMs))
    {
        coord.RecordActionOutcome(actKey, "channel_busy");
        return false;
    }

    Unit* targetUnit = bot;
    if (_pressure)
    {
        targetUnit = RecoveryTarget();
        if (!targetUnit)
            return false;

        if (auto* turn = RaidExecution::Turn::For(bot); turn && _targetMode == "lowest_mana_healer")
        {
            turn->AllowHealerRecovery = true;
            turn->ChannelName = _channel;
            turn->Gap = _gapMs;
        }
    }
    else if (_targetMode == "maintank")
        targetUnit = AI_VALUE(Unit*, "main tank");
    else if (_targetMode == "lowest_tank")
        targetUnit = ActFindLowestGroupMember(botAI, context, true, "", true, 40.0f);
    else if (_targetMode == "lowest_raid")
        targetUnit = ActFindLowestGroupMember(botAI, context, false, "", true, 40.0f);

    if (!targetUnit || !targetUnit->IsAlive())
    {
        coord.RecordActionOutcome(actKey, "no_target");
        return false;
    }

    if (targetUnit != bot && bot->GetExactDist2d(targetUnit) > 40.0f)
    {
        coord.RecordActionOutcome(actKey, "out_of_range_40y");
        return false;
    }

    std::string lastReject = "all_on_cd_or_blocked";
    for (std::string const& spell : _spells)
    {
        if (!botAI->HasSpell(spell))
            continue;

        // If this is an instant-cast emergency cooldown (e.g. Guardian Spirit, Lay on Hands,
        // Hand of Sacrifice, Icebound Fortitude) and the bot is mid-cast on a regular spell,
        // cancel the current cast so the emergency save fires immediately instead of being
        // blocked by `already_casting`!
        bool stoppedCast = false;
        if (bot->HasUnitState(UNIT_STATE_CASTING))
        {
            uint32 sid = context->GetValue<uint32>("spell id", spell)->Get();
            SpellInfo const* sinfo = sid ? sSpellMgr->GetSpellInfo(sid) : nullptr;
            if (sinfo && sinfo->CalcCastTime() == 0 && !bot->GetSpellHistory()->HasCooldown(sid))
            {
                bot->CastStop();
                stoppedCast = true;
            }
        }

        if (!botAI->CanCastSpell(spell, targetUnit))
        {
            lastReject = ActClassifySpellReject(bot, botAI, context, spell, targetUnit);
            (void)stoppedCast;
            continue;
        }

        if (!coord.TryClaimCooldown(_channel, bot->GetGUID(), _durationMs, _gapMs, bot->GetName(), spell, false))
        {
            coord.RecordActionOutcome(actKey, "channel_busy");
            return false;
        }

        if (botAI->CastSpell(spell, targetUnit))
        {
            coord.RecordCooldownSuccess(_channel, bot->GetName(), spell);
            coord.RecordActionOutcome(actKey, "ok");
            if (!_callout.empty())
                coord.AnnounceCallout(bot, "cd:" + _channel, _callout);

            // Mirror the client cancel-aura restrictions. Never remove another player's buff.
            if (_autoCancelMs && targetUnit == bot)
            {
                uint32 const id = context->GetValue<uint32>("spell id", spell)->Get();
                ObjectGuid const guid = bot->GetGUID();
                uint32 const epoch = RaidJsonMode::instance().PullEpoch();
                bot->m_Events.AddEventAtOffset([guid, id, epoch, actKey]()
                {
                    Player* player = ObjectAccessor::FindPlayer(guid);
                    if (!player || !player->IsInWorld() || RaidJsonMode::instance().PullEpoch() != epoch)
                        return;

                    Aura const* aura = player->GetOwnedAura(id, guid);
                    SpellInfo const* info = aura ? aura->GetSpellInfo() : nullptr;
                    if (!info || !info->IsPositive() || info->IsPassive() || info->IsChanneled() ||
                        info->HasAttribute(SPELL_ATTR0_NO_AURA_CANCEL))
                    {
                        RaidCoordinatorMgr::instance().GetFor(player).RecordActionOutcome(actKey, "cancel_skipped");
                        return;
                    }

                    RaidCoordinatorMgr::instance().GetFor(player).RecordActionOutcome(actKey, "cancel");
                    player->RemoveOwnedAura(id, guid, 0, AURA_REMOVE_BY_CANCEL);
                }, Milliseconds(_autoCancelMs));
            }

            return true;
        }

        // Cast failed unexpectedly -> release slot so another bot can step in immediately
        coord.ReleaseCooldown(_channel, bot->GetGUID());
        lastReject = "cast_failed";
    }

    coord.RecordActionOutcome(actKey, lastReject);
    return false;
}

// ---------------------------------------------------------------------------
// cast_on_unit (targeted spell / dispel / external / interrupt with optional slot)
// ---------------------------------------------------------------------------
void JsonCastOnUnitAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _spells = JsonSplit(JsonKv(qual, "spells"), ',');
    _targetSpec = JsonKv(qual, "target", "boss");
    _boss = JsonKv(qual, "boss");
    _aura = JsonKv(qual, "aura");
    _auraPresent = (JsonKv(qual, "has", "1") != "0");
    _nearestDetect = (JsonKv(qual, "detect", "nearest") != "threat");
    _maxRange = (float)std::atof(JsonKv(qual, "range", "35.0").c_str());
    _claimSlot = JsonKv(qual, "slot");
    _claimTtlMs = (uint32)std::strtoul(JsonKv(qual, "ttl", "3000").c_str(), nullptr, 10);
    _moveToRange = (JsonKv(qual, "move", "1") != "0");
}

Unit* JsonCastOnUnitAction::ResolveTarget()
{
    if (_targetSpec == "self")
        return bot;
    if (_targetSpec == "controlled_teammate")
    {
        RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
        Player* nearest = nullptr;
        float bestDistance = std::numeric_limits<float>::max();
        for (ObjectGuid const& guid : AI_VALUE(GuidVector, "group members"))
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!GroupControl::IsControlledTeammate(bot, unit) || !unit->IsAlive() || !bot->IsInMap(unit) ||
                GroupControl::IsCovered(unit))
                continue;

            float const distance = bot->GetDistance(unit);
            if (distance >= bestDistance || (_maxRange > 0.0f && distance > _maxRange) ||
                (!_aura.empty() && botAI->HasAura(_aura, unit) != _auraPresent))
                continue;

            if (!_claimSlot.empty() && !coord.IsSlotAvailable(_claimSlot + ":" + unit->GetName(), bot->GetGUID(), 1))
                continue;

            if (!bot->IsWithinLOSInMap(unit))
                continue;

            nearest = unit->ToPlayer();
            bestDistance = distance;
        }

        return nearest;
    }
    if (_targetSpec == "maintank")
        return AI_VALUE(Unit*, "main tank");
    if (_targetSpec == "offtank")
    {
        GuidVector members = AI_VALUE(GuidVector, "group members");
        for (ObjectGuid const& g : members)
        {
            Unit* u = botAI->GetUnit(g);
            Player* p = u ? u->ToPlayer() : nullptr;
            if (p && p->IsAlive() && botAI->IsAssistTank(p))
                return p;
        }
        return nullptr;
    }
    if (_targetSpec == "lowest_tank")
        return ActFindLowestGroupMember(botAI, context, true, _aura, _auraPresent, _maxRange);
    if (_targetSpec == "lowest_raid" || _targetSpec == "debuffed")
        return ActFindLowestGroupMember(botAI, context, false, _aura, _auraPresent, _maxRange);
    if (_targetSpec == "lowest_mana_healer")
    {
        Unit* best = nullptr;
        float bestMana = 75.0f; // only target healers below 75% mana
        GuidVector members = AI_VALUE(GuidVector, "group members");
        for (ObjectGuid const& g : members)
        {
            Unit* u = botAI->GetUnit(g);
            Player* p = u ? u->ToPlayer() : nullptr;
            if (!p || !p->IsAlive() || !botAI->IsHeal(p))
                continue;
            if (p->GetMaxPower(POWER_MANA) == 0)
                continue;
            if (_maxRange > 0.0f && bot->GetDistance(p) > _maxRange)
                continue;
            if (!_aura.empty() && (botAI->HasAura(_aura, p) != _auraPresent))
                continue;
            float mp = float(double(p->GetPower(POWER_MANA)) * 100.0 / double(p->GetMaxPower(POWER_MANA)));
            if (mp < bestMana)
            {
                bestMana = mp;
                best = p;
            }
        }
        return best;
    }
    if (_targetSpec == "lowest_subgroup" || _targetSpec == "weakest_party")
    {
        Group* grp = bot->GetGroup();
        if (!grp)
            return ActFindLowestGroupMember(botAI, context, false, _aura, _auraPresent);

        struct SgStat
        {
            uint8 sg = 0;
            float hpSum = 0.0f;
            uint32 count = 0;
            float lowestHp = 101.0f;
            Unit* lowestUnit = nullptr;
        };
        SgStat stats[MAX_RAID_SUBGROUPS];
        for (uint8 i = 0; i < MAX_RAID_SUBGROUPS; ++i)
            stats[i].sg = i;

        GuidVector members = AI_VALUE(GuidVector, "group members");
        for (ObjectGuid const& g : members)
        {
            Unit* u = botAI->GetUnit(g);
            Player* p = u ? u->ToPlayer() : nullptr;
            if (!p || !p->IsAlive())
                continue;
            if (p->GetMapId() != bot->GetMapId() || p->GetInstanceId() != bot->GetInstanceId())
                continue;
            if (_maxRange > 0.0f && bot->GetExactDist2d(p) > _maxRange)
                continue;
            if (!_aura.empty() && (botAI->HasAura(_aura, p) != _auraPresent))
                continue;
            uint8 sg = grp->GetMemberGroup(p->GetGUID());
            if (sg >= MAX_RAID_SUBGROUPS)
                continue;
            float hp = p->GetHealthPct();
            stats[sg].hpSum += hp;
            ++stats[sg].count;
            if (hp < stats[sg].lowestHp)
            {
                stats[sg].lowestHp = hp;
                stats[sg].lowestUnit = p;
            }
        }

        std::vector<SgStat*> ranked;
        for (uint8 i = 0; i < MAX_RAID_SUBGROUPS; ++i)
            if (stats[i].count > 0 && stats[i].lowestUnit)
                ranked.push_back(&stats[i]);
        if (ranked.empty())
            return nullptr;

        std::sort(ranked.begin(), ranked.end(), [](SgStat const* a, SgStat const* b)
        {
            return (a->hpSum / (float)a->count) < (b->hpSum / (float)b->count);
        });

        RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
        if (!_claimSlot.empty())
        {
            for (SgStat const* st : ranked)
            {
                std::string sgKey = _claimSlot + ":g" + std::to_string(st->sg);
                if (coord.IsSlotAvailable(sgKey, bot->GetGUID(), 1))
                    return st->lowestUnit;
            }
        }
        return ranked.front()->lowestUnit;
    }
    if (_targetSpec == "dead_maintank" || _targetSpec == "dead_tank" ||
        _targetSpec == "dead_healer" || _targetSpec == "dead_raid")
    {
        GuidVector members = AI_VALUE(GuidVector, "group members");
        Unit* best = nullptr;
        int bestPrio = 99;
        for (ObjectGuid const& g : members)
        {
            Unit* u = botAI->GetUnit(g);
            Player* p = u ? u->ToPlayer() : nullptr;
            if (!p || p->IsAlive())
                continue;
            if (p->GetMapId() != bot->GetMapId() || p->GetInstanceId() != bot->GetInstanceId())
                continue;
            int prio = 99;
            if (botAI->IsMainTank(p))
                prio = 0;
            else if (botAI->IsTank(p) && _targetSpec != "dead_maintank")
                prio = 1;
            else if (botAI->IsHeal(p) && (_targetSpec == "dead_healer" || _targetSpec == "dead_raid"))
                prio = 2;
            else if (_targetSpec == "dead_raid")
                prio = 3;
            if (prio < bestPrio)
            {
                bestPrio = prio;
                best = p;
            }
        }
        return best;
    }
    if (_targetSpec == "boss")
    {
        Unit* b = ActFindBoss(botAI, context, _boss);
        if (b && !_aura.empty() && (botAI->HasAura(_aura, b) != _auraPresent))
            return nullptr;
        return b;
    }
    if (_targetSpec == "casting")
    {
        GuidVector cands = _nearestDetect ? AI_VALUE(GuidVector, "nearest npcs") : AI_VALUE(GuidVector, "attackers");
        for (ObjectGuid const& g : cands)
        {
            Unit* u = botAI->GetUnit(g);
            if (!u || !u->IsAlive() || !bot->IsHostileTo(u))
                continue;
            if (u->GetCurrentSpell(CURRENT_GENERIC_SPELL) || u->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
                return u;
        }
        return nullptr;
    }

    // Named creature or entry id
    GuidVector cands = _nearestDetect ? AI_VALUE(GuidVector, "nearest npcs") : AI_VALUE(GuidVector, "attackers");
    Unit* best = nullptr;
    float bestDist = std::numeric_limits<float>::max();
    for (ObjectGuid const& g : cands)
    {
        Unit* u = botAI->GetUnit(g);
        if (!u || !u->IsAlive() || !MatchesNameOrEntry(botAI, u, _targetSpec))
            continue;
        if (!_aura.empty() && (botAI->HasAura(_aura, u) != _auraPresent))
            continue;
        float d = bot->GetExactDist2d(u);
        if (d < bestDist)
        {
            bestDist = d;
            best = u;
        }
    }
    return best;
}

bool JsonCastOnUnitAction::Execute(Event /*event*/)
{
    if (_spells.empty())
        return false;

    // Verify we actually know at least one listed spell before claiming a slot, moving, or logging telemetry
    std::string chosenSpell;
    for (std::string const& sp : _spells)
    {
        if (botAI->HasSpell(sp))
        {
            chosenSpell = sp;
            break;
        }
    }
    if (chosenSpell.empty())
        return false;

    RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
    std::string const actKey = "cast_on_unit:" + (_claimSlot.empty() ? _targetSpec : _claimSlot);
    bool const wantDead = (_targetSpec.rfind("dead_", 0) == 0);

    Unit* target = ResolveTarget();
    if (!target || (wantDead ? target->IsAlive() : !target->IsAlive()))
    {
        coord.RecordActionOutcome(actKey, "no_target");
        return false;
    }

    if (auto* turn = RaidExecution::Turn::For(bot);
        turn && turn->LocalTank && _targetSpec == "boss" &&
        !turn->Within(target->GetPositionX(), target->GetPositionY(), 12.0f))
    {
        RaidTrace::Note("guard", chosenSpell, "remote pickup", target);
        return false;
    }

    bool const pickup = _targetSpec == "boss" && RaidExecution::IsTaunt(chosenSpell);
    auto* route = RaidExecution::Turn::For(bot);
    bool const travelling = route && route->Travel;
    if (travelling && !pickup)
        return false;

    if (pickup && coord.ProtectsVictim(botAI, target))
    {
        RaidTrace::Note("guard", chosenSpell, "confirmed handoff", target);
        return false;
    }

    // An inactive boss can still have a victim. Don't claim a rescue slot or chase it through an add phase.
    if (_targetSpec == "boss" && !bot->IsValidAttackTarget(target))
    {
        coord.RecordActionOutcome(actKey, "not_attackable");
        return false;
    }

    // Hold the tick if we are already channeling/casting one of our target spells (e.g. 2s Rebirth)
    if (Spell* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL))
    {
        if (SpellInfo const* curInfo = cur->GetSpellInfo())
        {
            for (std::string const& sp : _spells)
                if (ActIEquals(std::string(curInfo->SpellName[0]), sp))
                    return true;
        }
    }

    bool const controlling = _targetSpec == "controlled_teammate";
    bool const approaching = _moveToRange && _maxRange > 0.0f && bot->GetExactDist2d(target) > _maxRange;
    // A corpse can be in range but hidden by terrain. Preserve the druid's form and let
    // a peer with sight respond. A real approach or pending cast still owns the corpse.
    if (wantDead && !approaching && _spells.size() == 1 && ActIEquals(chosenSpell, "rebirth") &&
        !bot->IsWithinLOSInMap(target, VMAP::ModelIgnoreFlags::M2))
    {
        if (!_claimSlot.empty())
            coord.ReleaseSlot(_claimSlot + ":" + target->GetName(), bot->GetGUID());

        RaidTrace::Note("guard", chosenSpell, "corpse out of sight", target);
        coord.RecordActionOutcome(actKey, "no_los");
        return false;
    }

    std::string commitKey = controlling && !_claimSlot.empty() ? _claimSlot + ":" + target->GetName() : "";
    if (!_claimSlot.empty() && !controlling)
    {
        // Never steal a shared claim slot (e.g. Battle Rez / Hand of Freedom / Taunt)
        // if ALL candidate spells are currently on cooldown for this bot!
        bool anyOffCd = false;
        for (std::string const& sp : _spells)
        {
            if (!botAI->HasSpell(sp))
                continue;
            uint32 sid = context->GetValue<uint32>("spell id", sp)->Get();
            if (sid && !bot->GetSpellHistory()->HasCooldown(sid))
            {
                anyOffCd = true;
                break;
            }
        }
        if (!anyOffCd)
        {
            coord.RecordActionOutcome(actKey, "on_cd");
            return false;
        }

        // For Battle Rez (`dead_*`), key the claim per dead target so two Druids
        // can simultaneously rez two different corpses without double-rezzing the same one!
        // For `lowest_subgroup` / `weakest_party`, key the claim per 5-man subgroup so
        // multiple Priests Prayer-of-Healing simultaneously heal DIFFERENT injured parties!
        std::string slotKey = _claimSlot;
        if (wantDead)
        {
            slotKey = _claimSlot + ":" + target->GetName();
        }
        else if (_targetSpec == "lowest_subgroup" || _targetSpec == "weakest_party")
        {
            if (Group* grp = bot->GetGroup())
                slotKey = _claimSlot + ":g" + std::to_string(grp->GetMemberGroup(target->GetGUID()));
        }
        // An approach is not a commitment. All rescue triggers share one lease per enemy.
        if (pickup)
            commitKey = "taunt:" + target->GetGUID().ToString();

        if (pickup ? !coord.IsSlotAvailable(commitKey, ObjectGuid::Empty, 1)
                   : !coord.TryClaimSlot(slotKey, bot->GetGUID(), _claimTtlMs, 1, bot->GetName(), chosenSpell))
        {
            if (pickup)
                RaidTrace::Note("busy", commitKey, {}, target);

            coord.RecordActionOutcome(actKey, "slot_busy");
            return false;
        }
    }

    if (approaching)
    {
        if (travelling)
            return false;

        coord.RecordActionOutcome(actKey, "moving_to_range");
        return MoveNear(target, std::max(5.0f, _maxRange - 3.0f), MovementPriority::MOVEMENT_COMBAT);
    }

    std::string lastReject = "cast_failed";
    for (std::string const& sp : _spells)
    {
        if (!botAI->HasSpell(sp))
            continue;

        uint32 controlTtl = _claimTtlMs;
        if (controlling)
        {
            uint32 const id = AI_VALUE2(uint32, "spell id", sp);
            SpellInfo const* info = sSpellMgr->GetSpellInfo(id);
            if (!info || !GroupControl::IsControlSpell(*info) || bot->GetSpellHistory()->HasCooldown(id))
                continue;

            float const range = info->GetMaxRange(false, bot);
            if (range > 0.0f && !bot->IsWithinCombatRange(target, range))
            {
                lastReject = "out_of_range";
                continue;
            }

            controlTtl = std::max(controlTtl, info->CalcCastTime(bot));
        }

        // Druids in Cat/Bear/Moonkin/Travel form cannot cast Rebirth; drop non-Tree shapeshift first!
        if (wantDead && bot->GetShapeshiftForm() != FORM_NONE && !bot->HasAura(33891))
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);

        // If this is a Battle Rez (`dead_*`) or off-CD emergency cast and we're mid-cast
        // on a different filler spell, cancel it so Rebirth / Taunt fires immediately!
        if (!travelling && bot->HasUnitState(UNIT_STATE_CASTING))
        {
            uint32 sid = context->GetValue<uint32>("spell id", sp)->Get();
            SpellInfo const* sinfo = sid ? sSpellMgr->GetSpellInfo(sid) : nullptr;
            if (sid && !bot->GetSpellHistory()->HasCooldown(sid) && (wantDead || (sinfo && sinfo->CalcCastTime() == 0)))
                bot->CastStop();
        }

        if (!botAI->CanCastSpell(sp, target))
        {
            lastReject = ActClassifySpellReject(bot, botAI, context, sp, target);
            continue;
        }
        if (botAI->CastSpell(sp, target))
        {
            // The map serializes dispatch. Neither a failed control nor a failed taunt owns its target.
            // An instant cast can finish without landing. Allow one short propagation window
            // for a victim update, then let a backup answer a still-active rescue trigger.
            if (pickup && target->GetVictim() != bot &&
                !target->HasAuraTypeWithCaster(SPELL_AURA_MOD_TAUNT, bot->GetGUID()))
                controlTtl = std::min(controlTtl, 150u);

            if (!commitKey.empty())
                coord.TryClaimSlot(commitKey, bot->GetGUID(), controlTtl, 1, bot->GetName(), sp);

            coord.RecordActionOutcome(actKey, "ok");
            return true;
        }
        lastReject = "cast_failed";
    }
    coord.RecordActionOutcome(actKey, lastReject);
    return false;
}

// ---------------------------------------------------------------------------
// charm_and_cast (Mind Control an add, walk into range, cast its pet spell)
// ---------------------------------------------------------------------------
void JsonCharmAndCastAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _add = JsonKv(qual, "add");
    _addLower = ActToLower(_add);
    _charmSpell = JsonKv(qual, "charm", "mind control");
    _petSpell = JsonKv(qual, "petspell");
    _sequence = JsonKv(qual, "sequence") == "1";
    _protect = JsonKv(qual, "protect");
    _petSpellIsId = ActIsDigits(_petSpell);
    _petSpellId = _petSpellIsId ? (uint32)std::strtoul(_petSpell.c_str(), nullptr, 10) : 0;
    _targetSpec = JsonKv(qual, "target", "boss");
    _boss = JsonKv(qual, "boss");
    _castRange = (float)std::atof(JsonKv(qual, "range", "10.0").c_str());
    _claimTtlMs = (uint32)std::strtoul(JsonKv(qual, "ttl", "15000").c_str(), nullptr, 10);
}

uint32 JsonCharmAndCastAction::ResolvePetSpellId(Unit* charm, Unit* target) const
{
    Unit const* diffRef = target ? target : charm;
    if (_petSpellIsId && _petSpellId != 0)
    {
        uint32 diffId = sSpellMgr->GetSpellIdForDifficulty(_petSpellId, diffRef);
        return diffId ? diffId : _petSpellId;
    }

    // Search creature's spell bar by case-insensitive name
    if (Creature* cr = charm->ToCreature())
    {
        for (uint32 i = 0; i < MAX_CREATURE_SPELLS; ++i)
        {
            uint32 sid = cr->m_spells[i];
            if (!sid)
                continue;
            if (SpellInfo const* info = sSpellMgr->GetSpellInfo(sid))
            {
                if (ActIEquals(std::string(info->SpellName[0]), _petSpell))
                {
                    uint32 diffId = sSpellMgr->GetSpellIdForDifficulty(sid, diffRef);
                    return diffId ? diffId : sid;
                }
            }
        }
    }
    return 0;
}

bool JsonCharmAndCastAction::Execute(Event /*event*/)
{
    if (_add.empty() || _petSpell.empty())
        return false;

    RaidCoordinator& coord = RaidCoordinatorMgr::instance().GetFor(bot);
    std::string const slotKey = "charm:" + _addLower;
    std::string const actKey = "charm_and_cast:" + _addLower;

    // Step 1: If we ALREADY have a charmed creature, control it and cast the pet spell!
    if (Unit* charm = bot->GetCharm())
    {
        if (!charm->IsAlive())
        {
            coord.ReleaseSlot(slotKey, bot->GetGUID());
            coord.RecordActionOutcome(actKey, "charm_died");
            return false;
        }

        // Refresh our claim while actively holding the charm
        coord.TryClaimSlot(slotKey, bot->GetGUID(), _claimTtlMs, 1, bot->GetName(), "holding_charm");

        Unit* castTarget = nullptr;
        if (_targetSpec == "self")
            castTarget = charm;
        else if (_targetSpec == "boss")
            castTarget = ActFindBoss(botAI, context, _boss);
        else
            castTarget = ActFindBoss(botAI, context, _targetSpec);

        if (!castTarget || !castTarget->IsAlive())
            return true; // hold channel briefly

        uint32 spellId = ResolvePetSpellId(charm, castTarget);
        RaidTrace::Note("control", _petSpell, {}, charm, spellId);
        RaidTrace::Note("pet_target", _petSpell, {}, castTarget, spellId);
        if (!spellId)
        {
            coord.RecordActionOutcome(actKey, "pet_spell_not_found");
            return true;
        }

        // Walk the charmed add within range of the boss/target before casting
        float dist = charm->GetExactDist2d(castTarget);
        if (castTarget != charm && dist > _castRange)
        {
            coord.RecordActionOutcome(actKey, "pet_moving");
            charm->GetMotionMaster()->MovePoint(0, castTarget->GetPositionX(), castTarget->GetPositionY(),
                                                castTarget->GetPositionZ());
            return true; // keep channeling Mind Control; do NOT yield to DPS spells!
        }

        if (!_protect.empty() && !botAI->HasAura(_protect, charm))
        {
            RaidTrace::Note("guard", _petSpell, "missing protection", charm);
            return true;
        }

        // In range! Cast the pet ability (self-centered AoE like Widow's Embrace or targeted spell)
        if (!charm->GetSpellHistory()->HasCooldown(spellId))
        {
            ObjectGuid const holder = charm->GetGUID();
            ObjectGuid const enemy = castTarget->GetGUID();
            RaidTrace::Note("pet_attempt", _petSpell, "direct", castTarget, spellId);
            SpellCastResult res = charm->CastSpell(castTarget, spellId, false);
            if (!_sequence && res != SPELL_CAST_OK)
            {
                RaidTrace::Note("pet_attempt", _petSpell, "self", charm, spellId);
                res = charm->CastSpell(charm, spellId, false);
            }
            if (!_sequence && res != SPELL_CAST_OK)
            {
                RaidTrace::Note("pet_attempt", _petSpell, "triggered", castTarget, spellId);
                res = charm->CastSpell(castTarget, spellId, true);
            }

            RaidTrace::Note("pet_result", _petSpell, {}, nullptr, spellId, res);
            if (res == SPELL_CAST_OK)
            {
                if (!_protect.empty())
                    coord.RecordHandoff(enemy, holder, bot->GetGUID(), _protect, _claimTtlMs);

                // Lock out starting a NEW charm on this add type for _claimTtlMs
                // (even by this same bot!) so one pre_cast_window never chain-sacrifices
                // multiple adds (e.g. all 4 Faerlina Worshippers in one window).
                coord.TryClaimCooldown("charm_cd:" + _addLower, bot->GetGUID(), _claimTtlMs, _claimTtlMs,
                                       bot->GetName(), std::to_string(spellId), true);
                coord.ReleaseSlot(slotKey, bot->GetGUID());
                coord.RecordActionOutcome(actKey, "pet_cast_ok");
                coord.AnnounceCallout(bot, "charm:" + _addLower, "Widow's Embrace / charm ability fired!", 10000);
            }
            else
            {
                coord.RecordActionOutcome(actKey, "pet_cast_failed");
            }
        }
        else
        {
            RaidTrace::Note("pet_cooldown", _petSpell, {}, charm, spellId);
            if (_sequence)
            {
                if (auto* turn = RaidExecution::Turn::For(bot))
                    turn->Channel = true;

                return false;
            }
        }

        return true;
    }

    // Step 2: Not charming yet — make sure we know Mind Control before recording telemetry
    if (!botAI->HasSpell(_charmSpell))
        return false;

    // Respect post-cast charm cooldown so we never chain-sacrifice multiple adds in a single window.
    if (!coord.IsCooldownChannelAvailable("charm_cd:" + _addLower, ObjectGuid::Empty, _claimTtlMs))
    {
        coord.RecordActionOutcome(actKey, "charm_cd_active");
        return false;
    }

    // Locate an alive, uncharmed target add (check both attackers and nearest npcs)
    Unit* addUnit = nullptr;
    float bestDist = std::numeric_limits<float>::max();
    auto scanList = [&](GuidVector const& list)
    {
        for (ObjectGuid const& g : list)
        {
            Unit* u = botAI->GetUnit(g);
            if (!u || !u->IsAlive() || u->IsCharmed())
                continue;
            if (!MatchesNameOrEntry(botAI, u, _add))
                continue;
            float d = bot->GetExactDist2d(u);
            if (d < bestDist)
            {
                bestDist = d;
                addUnit = u;
            }
        }
    };
    scanList(AI_VALUE(GuidVector, "attackers"));
    if (!addUnit)
        scanList(AI_VALUE(GuidVector, "nearest npcs"));

    if (!addUnit)
    {
        coord.RecordActionOutcome(actKey, "no_add_alive");
        return false;
    }

    // Mutual exclusion via RaidCoordinator: only ONE priest claims the charm slot!
    if (!coord.TryClaimSlot(slotKey, bot->GetGUID(), _claimTtlMs, 1, bot->GetName(), _charmSpell))
    {
        coord.RecordActionOutcome(actKey, "slot_busy");
        return false;
    }

    // Mind Control has a 20-30y range; move closer if needed
    if (bestDist > 20.0f)
    {
        coord.RecordActionOutcome(actKey, "moving_to_add");
        if (bot->HasUnitState(UNIT_STATE_CASTING))
            bot->CastStop();
        return MoveNear(addUnit, 16.0f, MovementPriority::MOVEMENT_COMBAT);
    }

    // If we are already casting Mind Control, hold the tick so we don't interrupt ourselves
    if (Spell* cur = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL))
        if (SpellInfo const* info = cur->GetSpellInfo())
            if (ActIEquals(std::string(info->SpellName[0]), _charmSpell))
            {
                coord.RecordActionOutcome(actKey, "mc_casting");
                return true;
            }

    if (bot->HasUnitState(UNIT_STATE_CASTING))
        bot->CastStop();

    bool ok = botAI->CastSpell(_charmSpell, addUnit);
    coord.RecordActionOutcome(actKey, ok ? "mc_cast_ok" : ActClassifySpellReject(bot, botAI, context, _charmSpell, addUnit));
    return ok;
}

// ---------------------------------------------------------------------------
// park_add (off-tank holds named adds at an offset AWAY from boss/raid)
// ---------------------------------------------------------------------------
void JsonParkAddAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _addTokens = JsonSplit(JsonKv(qual, "add"), ',');
    _boss = JsonKv(qual, "boss");
    _hasPos = (JsonKv(qual, "haspos", "0") == "1");
    _x = (float)std::atof(JsonKv(qual, "x", "0").c_str());
    _y = (float)std::atof(JsonKv(qual, "y", "0").c_str());
    _z = (float)std::atof(JsonKv(qual, "z", "0").c_str());
    _offset = (float)std::atof(JsonKv(qual, "offset", "25.0").c_str());
    _angle = (float)std::atof(JsonKv(qual, "angle", "3.14159").c_str());
    _taunt = (JsonKv(qual, "taunt", "1") != "0");
    _tankIndex = std::atoi(JsonKv(qual, "index", "-1").c_str());
}

bool JsonParkAddAction::Execute(Event /*event*/)
{
    if (_addTokens.empty())
        return false;
    if (_tankIndex >= 0 && !botAI->IsAssistTankOfIndex(bot, (uint32)_tankIndex))
        return false;

    std::vector<Unit*> adds;
    auto collectFrom = [&](GuidVector const& list)
    {
        for (ObjectGuid const& g : list)
        {
            Unit* u = botAI->GetUnit(g);
            if (!u || !u->IsAlive() || u->IsCharmed())
                continue;
            bool match = false;
            for (std::string const& tok : _addTokens)
                if (MatchesNameOrEntry(botAI, u, tok))
                {
                    match = true;
                    break;
                }
            if (!match)
                continue;
            if (std::find(adds.begin(), adds.end(), u) == adds.end())
                adds.push_back(u);
        }
    };
    collectFrom(AI_VALUE(GuidVector, "attackers"));
    if (adds.empty())
        collectFrom(AI_VALUE(GuidVector, "nearest npcs"));
    if (adds.empty())
        return false;

    // Determine stable park coordinates: either explicit (x, y, z) or offset away from boss
    bool havePark = _hasPos;
    float parkX = _x, parkY = _y, parkZ = _z;
    if (!havePark)
    {
        if (Unit* boss = ActFindBoss(botAI, context, _boss))
        {
            float baseX = boss->GetPositionX();
            float baseY = boss->GetPositionY();
            float baseZ = boss->GetPositionZ();
            float bearing = _angle;
            if (Creature* cr = boss->ToCreature())
            {
                Position const& home = cr->GetHomePosition();
                baseX = home.GetPositionX();
                baseY = home.GetPositionY();
                baseZ = home.GetPositionZ();
                bearing = home.GetOrientation() + _angle;
            }
            parkX = baseX + std::cos(bearing) * _offset;
            parkY = baseY + std::sin(bearing) * _offset;
            parkZ = baseZ;
            havePark = true;
        }
    }

    // Prefer an add not yet held by any tank; else keep threat on nearest add
    Unit* loose = nullptr;
    Unit* nearest = nullptr;
    float looseDist = std::numeric_limits<float>::max();
    float nearestDist = std::numeric_limits<float>::max();
    for (Unit* add : adds)
    {
        float d = bot->GetExactDist2d(add);
        if (d < nearestDist)
        {
            nearestDist = d;
            nearest = add;
        }
        Unit* v = add->GetVictim();
        bool heldByTank = v && v->ToPlayer() && botAI->IsTank(v->ToPlayer());
        if (!heldByTank && d < looseDist)
        {
            looseDist = d;
            loose = add;
        }
    }

    Unit* target = loose ? loose : nearest;
    if (!target)
        return false;

    if (bot->GetVictim() != target)
        return Attack(target);

    if (_taunt && target->GetVictim() != bot)
        return botAI->DoSpecificAction("taunt spell", Event(), true);

    if (havePark && bot->GetExactDist2d(parkX, parkY) > 6.0f)
        return MoveTo(bot->GetMapId(), parkX, parkY, parkZ, false, false, false, false,
                      MovementPriority::MOVEMENT_COMBAT);

    // Parked and holding threat -> yield so normal tank rotation builds threat on the parked add
    return false;
}

// ---------------------------------------------------------------------------
// seek_object (move to nearest GameObject or NPC: Ice Blocks, Spores, Portals)
// ---------------------------------------------------------------------------
void JsonSeekObjectAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _objToken = JsonKv(qual, "obj");
    _isNpc = (JsonKv(qual, "kind", "go") == "npc");
    _searchRange = (float)std::atof(JsonKv(qual, "range", "60.0").c_str());
    _stopDist = (float)std::atof(JsonKv(qual, "dist", "2.5").c_str());
    _hold = (JsonKv(qual, "hold", "0") == "1");
}

bool JsonSeekObjectAction::Execute(Event /*event*/)
{
    if (_objToken.empty())
        return false;

    WorldObject* best = nullptr;
    float bestDist = std::numeric_limits<float>::max();

    if (_isNpc)
    {
        GuidVector npcs = AI_VALUE(GuidVector, "nearest npcs");
        for (ObjectGuid const& g : npcs)
        {
            Unit* u = botAI->GetUnit(g);
            if (!u || !u->IsAlive() || !MatchesNameOrEntry(botAI, u, _objToken))
                continue;
            float d = bot->GetExactDist2d(u);
            if (d <= _searchRange && d < bestDist)
            {
                bestDist = d;
                best = u;
            }
        }
    }
    else
    {
        std::list<WorldObject*> objs;
        Acore::AllWorldObjectsInRange check(bot, _searchRange);
        Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(
            bot, objs, check, GRID_MAP_TYPE_MASK_GAMEOBJECT);
        Cell::VisitObjects(bot, searcher, _searchRange);

        bool isId = ActIsDigits(_objToken);
        uint32 entry = isId ? (uint32)std::strtoul(_objToken.c_str(), nullptr, 10) : 0;
        for (WorldObject* obj : objs)
        {
            if (obj->GetTypeId() != TYPEID_GAMEOBJECT)
                continue;
            GameObject* go = static_cast<GameObject*>(obj);
            bool match = isId ? (go->GetEntry() == entry) : botAI->EqualLowercaseName(go->GetName(), _objToken);
            if (!match)
                continue;
            float d = bot->GetExactDist2d(go);
            if (d < bestDist)
            {
                bestDist = d;
                best = go;
            }
        }
    }

    if (!best)
        return false;

    if (bestDist <= _stopDist)
        return _hold;

    return MoveTo(bot->GetMapId(), best->GetPositionX(), best->GetPositionY(), best->GetPositionZ(),
                  false, false, false, false, MovementPriority::MOVEMENT_COMBAT);
}

// ---------------------------------------------------------------------------
// avoid_object (flee from nearest GameObject or NPC within radius)
// ---------------------------------------------------------------------------
void JsonAvoidObjectAction::Qualify(std::string const qual)
{
    Qualified::Qualify(qual);
    _objToken = JsonKv(qual, "obj");
    _isNpc = (JsonKv(qual, "kind", "go") == "npc");
    _radius = (float)std::atof(JsonKv(qual, "radius", "8.0").c_str());
    _minInterval = (uint32)std::strtoul(JsonKv(qual, "interval", "700").c_str(), nullptr, 10);
}

bool JsonAvoidObjectAction::Execute(Event /*event*/)
{
    if (_objToken.empty())
        return false;

    WorldObject* nearest = nullptr;
    float bestDist = _radius;

    if (_isNpc)
    {
        GuidVector npcs = AI_VALUE(GuidVector, "nearest npcs");
        for (ObjectGuid const& g : npcs)
        {
            Unit* u = botAI->GetUnit(g);
            if (!u || !u->IsAlive() || !MatchesNameOrEntry(botAI, u, _objToken))
                continue;
            float d = bot->GetExactDist2d(u);
            if (d < bestDist)
            {
                bestDist = d;
                nearest = u;
            }
        }
    }
    else
    {
        std::list<WorldObject*> objs;
        Acore::AllWorldObjectsInRange check(bot, _radius + 5.0f);
        Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(
            bot, objs, check, GRID_MAP_TYPE_MASK_GAMEOBJECT);
        Cell::VisitObjects(bot, searcher, _radius + 5.0f);

        bool isId = ActIsDigits(_objToken);
        uint32 entry = isId ? (uint32)std::strtoul(_objToken.c_str(), nullptr, 10) : 0;
        for (WorldObject* obj : objs)
        {
            if (obj->GetTypeId() != TYPEID_GAMEOBJECT)
                continue;
            GameObject* go = static_cast<GameObject*>(obj);
            bool match = isId ? (go->GetEntry() == entry) : botAI->EqualLowercaseName(go->GetName(), _objToken);
            if (!match)
                continue;
            float d = bot->GetExactDist2d(go);
            if (d < bestDist)
            {
                bestDist = d;
                nearest = go;
            }
        }
    }

    if (!nearest)
        return false;

    if (bot->HasUnitState(UNIT_STATE_CASTING))
        bot->CastStop();

    return FleePosition(nearest->GetPosition(), _radius + 2.0f, _minInterval);
}
