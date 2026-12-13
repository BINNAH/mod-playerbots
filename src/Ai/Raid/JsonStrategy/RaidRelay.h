/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RAID_RELAY_H
#define PLAYERBOTS_RAID_RELAY_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// Pure relay assignment and phase-transition logic shared between production
// (JsonStrategyActions.cpp) and deterministic offline tests (tools/test_raid_relay.cpp).
namespace RaidRelay
{
enum class TransitionReason
{
    None,
    FoldToFront,
    RedeployRearTank,
    DistributeToRear,
    FoldToRear,
    RebalanceRear
};

struct TransitionEvent
{
    std::size_t MemberIndex = 0;
    int FromPost = 0;
    int ToPost = 0;
    TransitionReason Reason = TransitionReason::None;
};

struct MemberInfo
{
    int Home = 0;
    int Post = 0;
    bool Healer = false;
    bool Tank = false;
    bool Ranged = false;
    bool Reserve = false;
    bool Alive = true;
};

// Initial post and reserve assignment from role-bucketed member indices.
// Tanks: 0->P0, 1->P1, 2->P3 (rear soak), 3->P2 (rear soak), 4+->alternating P0/P1.
// Melee: alternating P0/P1.
// Ranged (sorted by descending max HP): with watch, 0->P2 guard, 1->P3 guard, 2->P2 reserve, 3->P3 reserve, 4+->P0/P1.
// Healers (non-shadowfiend first in 0..3 when watch & >=4): with watch, 0->P2, 1->P3, 2->P0, 3->P1, 4->P2 bridge reserve, 5+->alternating P0/P1.
template <typename MemberT>
void AssignInitialSlots(std::vector<MemberT>& team, std::size_t tankCount, std::size_t meleeCount,
                        std::size_t rangedCount, std::size_t healerCount, bool watch)
{
    auto assignGroup = [&](std::size_t offset, std::size_t count, bool healer, bool tank, bool sentry)
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            auto& m = team[offset + i];
            bool const reserve = watch && sentry && !healer && i >= 2 && i < 4;
            int const post = int(i % 2) + ((watch && sentry && i < 2) || reserve ? 2 : 0);
            bool const bridge = watch && healer && i == 4;
            bool const soak = watch && tank && i >= 2 && i < 4;
            int const duty = soak ? 3 - int(i % 2) : bridge ? 2 : post;
            m.Home = duty;
            m.Post = duty;
            m.Healer = healer;
            m.Tank = tank;
            m.Reserve = reserve || bridge;
        }
    };

    std::size_t offset = 0;
    assignGroup(offset, tankCount, false, true, false);
    offset += tankCount;
    assignGroup(offset, meleeCount, false, false, false);
    offset += meleeCount;
    assignGroup(offset, rangedCount, false, false, true);
    offset += rangedCount;
    assignGroup(offset, healerCount, true, false, true);
}

enum class ReleaseAction
{
    Wait,
    Release,
    HoldMissingReserve,
    HoldTimeout
};

struct RearHandoffDecision
{
    ReleaseAction Action = ReleaseAction::Wait;
    std::array<bool, 2> SideCovered{};
    std::array<bool, 2> SideMissing{};
    bool Reassigned = false;
};

// Ensure each living rear post that has >= 2 living non-healers has at least one
// designated Reserve vanguard before a rear exchange starts (preferring non-tank
// ranged, or a surplus tank if >= 2 tanks are on that post).
template <typename MemberT, typename IsAliveFn, typename IsRangedFn>
int EnsureRearVanguard(std::vector<MemberT>& team, std::array<bool, 4> const& dead, IsAliveFn&& isAlive,
                       IsRangedFn&& isRanged)
{
    int promoted = 0;
    if (dead[2] || dead[3])
        return 0;

    for (int side : {2, 3})
    {
        int nonHealers = 0;
        int tanks = 0;
        bool hasReserve = false;
        MemberT* rangedCandidate = nullptr;
        MemberT* dpsCandidate = nullptr;
        MemberT* surplusTank = nullptr;
        for (auto& m : team)
        {
            if (m.Healer || m.Post != side || !isAlive(m))
                continue;
            ++nonHealers;
            if (m.Tank)
            {
                ++tanks;
                if (tanks >= 2 && !surplusTank)
                    surplusTank = &m;
            }
            if (m.Reserve)
                hasReserve = true;
            else if (!m.Tank)
            {
                if (isRanged(m) && !rangedCandidate)
                    rangedCandidate = &m;
                if (!dpsCandidate)
                    dpsCandidate = &m;
            }
        }
        if (!hasReserve && nonHealers >= 2)
        {
            MemberT* pick = rangedCandidate ? rangedCandidate : (dpsCandidate ? dpsCandidate : surplusTank);
            if (pick)
            {
                pick->Reserve = true;
                ++promoted;
            }
        }
    }
    return promoted;
}

// Verify that both rear sides have positive replacement arrival before releasing
// the outgoing guards. Never auto-cover an empty side when a reserve dies; instead
// try to reassign a spare from the peer side, or explicitly Hold so the last guard
// does not abandon a living rear caster.
template <typename MemberT, typename IsAliveFn>
RearHandoffDecision EvaluateRearRelease(std::vector<MemberT>& team, std::array<bool, 4> const& covered,
                                        std::uint32_t elapsedMs, std::uint32_t timeoutMs, IsAliveFn&& isAlive)
{
    RearHandoffDecision out{};
    out.SideCovered = {covered[2], covered[3]};

    std::array<int, 2> livingReserves{};
    std::array<int, 2> livingNonHealers{};
    for (auto const& m : team)
    {
        if (m.Healer || m.Post < 2 || m.Post > 3 || !isAlive(m))
            continue;
        int const idx = m.Post - 2;
        ++livingNonHealers[idx];
        if (m.Reserve)
            ++livingReserves[idx];
    }

    if (out.SideCovered[0] && out.SideCovered[1])
    {
        out.Action = ReleaseAction::Release;
        return out;
    }

    // If a side lost its reserve en route (0 living reserves on that side), try to
    // reassign a spare non-reserve member from the peer side if the peer has >= 2
    // non-healers left; otherwise Hold rather than abandoning the post.
    for (int idx : {0, 1})
    {
        if (out.SideCovered[idx] || livingReserves[idx] > 0)
            continue;

        out.SideMissing[idx] = true;
        int const side = 2 + idx;
        int const peer = 2 + (1 - idx);
        if (livingNonHealers[1 - idx] >= 2)
        {
            MemberT* spare = nullptr;
            for (auto& m : team)
                if (!m.Healer && m.Post == peer && !m.Reserve && isAlive(m))
                {
                    if (!spare || (!m.Tank && spare->Tank))
                        spare = &m;
                }
            if (spare)
            {
                spare->Post = side;
                spare->Reserve = true;
                ++livingReserves[idx];
                --livingNonHealers[1 - idx];
                ++livingNonHealers[idx];
                out.Reassigned = true;
                out.SideMissing[idx] = false;
            }
        }
    }

    if (out.SideMissing[0] || out.SideMissing[1])
    {
        out.Action = ReleaseAction::HoldMissingReserve;
        return out;
    }

    if (timeoutMs > 0 && elapsedMs >= timeoutMs)
    {
        out.Action = ReleaseAction::HoldTimeout;
        return out;
    }

    out.Action = ReleaseAction::Wait;
    return out;
}

// Select the primary living guard and living reserve for a rear post (2 or 3).
// Rear tanks are included as primary guards because they stand closest and take bolts.
template <typename MemberT, typename IsAliveFn>
void SelectRearRoles(std::vector<MemberT>& team, std::array<MemberT*, 4>& guards, std::array<MemberT*, 4>& reserves,
                     IsAliveFn&& isAlive)
{
    guards.fill(nullptr);
    reserves.fill(nullptr);
    for (auto& member : team)
    {
        if (member.Healer || member.Post < 2 || member.Post > 3 || !isAlive(member))
            continue;

        if (member.Reserve)
        {
            if (!reserves[member.Post] || member.Tank)
                reserves[member.Post] = &member;
        }
        else
        {
            // Prefer a living tank as primary guard; otherwise keep the first living non-reserve guard.
            if (!guards[member.Post] || (member.Tank && !guards[member.Post]->Tank))
                guards[member.Post] = &member;
        }
    }
}

// Explicitly reconcile posts across 2, 1, and 0 living front bosses without losing
// stable Home identity. Retains existing rear guards and distributes surviving roles
// evenly across living rear posts when the last front boss dies.
template <typename MemberT, typename IsAliveFn>
std::vector<TransitionEvent> ReconcilePosts(std::vector<MemberT>& team, std::array<bool, 4> const& dead, bool hasWatch,
                                            IsAliveFn&& isAlive)
{
    std::vector<TransitionEvent> events;
    int const livingFronts = (!dead[0] ? 1 : 0) + (!dead[1] ? 1 : 0);
    bool const rear2Alive = hasWatch && !dead[2];
    bool const rear3Alive = hasWatch && !dead[3];
    int const livingRears = (rear2Alive ? 1 : 0) + (rear3Alive ? 1 : 0);

    auto countRole = [&](int post, bool healer, bool tank, bool excludeReserveHealer) -> int
    {
        int n = 0;
        for (auto const& m : team)
        {
            if (m.Post != post || !isAlive(m))
                continue;
            if (m.Healer != healer || m.Tank != tank)
                continue;
            if (excludeReserveHealer && m.Healer && m.Reserve)
                continue;
            ++n;
        }
        return n;
    };

    auto moveMember = [&](std::size_t idx, int dest, TransitionReason reason, bool clearReserve = false)
    {
        int const prev = team[idx].Post;
        if (prev == dest)
            return;
        team[idx].Post = dest;
        if (clearReserve)
            team[idx].Reserve = false;
        events.push_back({idx, prev, dest, reason});
    };

    // 1. Fold any rear members sitting on a dead rear boss to the surviving rear boss (or live front if both rears died).
    if (hasWatch && livingRears == 1)
    {
        int const liveRear = rear2Alive ? 2 : 3;
        for (std::size_t i = 0; i < team.size(); ++i)
            if (isAlive(team[i]) && team[i].Post >= 2 && dead[team[i].Post])
                moveMember(i, liveRear, TransitionReason::FoldToRear);
    }
    else if (hasWatch && livingRears == 0 && livingFronts > 0)
    {
        int const liveFront = !dead[0] ? 0 : 1;
        for (std::size_t i = 0; i < team.size(); ++i)
            if (isAlive(team[i]) && team[i].Post >= 2 && dead[team[i].Post])
                moveMember(i, liveFront, TransitionReason::FoldToFront, true);
    }

    // 2. Two living front bosses: nothing to fold on the front.
    if (livingFronts == 2)
        return events;

    // 3. Exactly ONE living front boss:
    //    - Non-tanks from the dead front fold onto liveFront (preserving Home).
    //    - Freed tanks keep liveFront covered first; any surplus freed tank redeploys
    //      to a living rear post that currently has 0 tanks.
    if (livingFronts == 1)
    {
        int const liveFront = !dead[0] ? 0 : 1;
        int const deadFront = 1 - liveFront;
        for (std::size_t i = 0; i < team.size(); ++i)
        {
            auto& m = team[i];
            if (!isAlive(m) || m.Post != deadFront)
                continue;

            if (!m.Tank)
            {
                moveMember(i, liveFront, TransitionReason::FoldToFront);
                continue;
            }

            int const frontTanks = countRole(liveFront, false, true, false);
            if (frontTanks == 0)
            {
                moveMember(i, liveFront, TransitionReason::FoldToFront, true);
                continue;
            }

            // Look for a living rear post with 0 living tanks.
            int targetRear = -1;
            int const pref = 2 + (m.Home & 1);
            for (int candidate : {pref, pref ^ 1})
                if (hasWatch && !dead[candidate] && countRole(candidate, false, true, false) == 0)
                {
                    targetRear = candidate;
                    break;
                }

            if (targetRear >= 2)
                moveMember(i, targetRear, TransitionReason::RedeployRearTank, true);
            else
                moveMember(i, liveFront, TransitionReason::FoldToFront, true);
        }
        return events;
    }

    // 4. ZERO living front bosses:
    //    - If 1 rear boss alive: all surviving members converge on that rear boss.
    //    - If 2 rear bosses alive: retain existing rear members and distribute all
    //      former-front members (Post < 2) evenly across posts 2 and 3 by role
    //      (tanks, healers, DPS), tie-breaking with stable (Home & 1) + 2.
    if (!hasWatch || livingRears == 0)
        return events;

    if (livingRears == 1)
    {
        int const liveRear = rear2Alive ? 2 : 3;
        for (std::size_t i = 0; i < team.size(); ++i)
            if (isAlive(team[i]) && team[i].Post != liveRear)
                moveMember(i, liveRear, TransitionReason::DistributeToRear, !team[i].Healer);
        return events;
    }

    // Both rear bosses alive: release any bridge reserve healer into balanced post healing,
    // and distribute former-front members by role (tanks -> healers -> DPS).
    auto pickBalancedRear = [&](int home, bool healer, bool tank) -> int
    {
        int const c2 = countRole(2, healer, tank, healer);
        int const c3 = countRole(3, healer, tank, healer);
        if (c2 < c3)
            return 2;
        if (c3 < c2)
            return 3;
        return 2 + (home & 1);
    };

    for (std::size_t i = 0; i < team.size(); ++i)
    {
        auto& m = team[i];
        if (!isAlive(m) || !m.Healer || !m.Reserve || m.Post < 2)
            continue;
        m.Reserve = false;
        int const dest = pickBalancedRear(m.Home, true, false);
        moveMember(i, dest, TransitionReason::DistributeToRear, true);
    }

    for (int pass = 0; pass < 3; ++pass)
    {
        for (std::size_t i = 0; i < team.size(); ++i)
        {
            auto& m = team[i];
            if (!isAlive(m) || m.Post >= 2)
                continue;

            bool const match = (pass == 0 && m.Tank) || (pass == 1 && m.Healer) || (pass == 2 && !m.Tank && !m.Healer);
            if (!match)
                continue;

            int const dest = pickBalancedRear(m.Home, m.Healer, m.Tank);
            moveMember(i, dest, TransitionReason::DistributeToRear, !m.Healer);
        }
    }

    // Also rebalance if both rear posts are alive and one side ended up with 0 tanks
    // while the other side has 2+ tanks (e.g., if a rear tank died mid-transition).
    int const t2 = countRole(2, false, true, false);
    int const t3 = countRole(3, false, true, false);
    if ((t2 == 0 && t3 >= 2) || (t3 == 0 && t2 >= 2))
    {
        int const from = t2 >= 2 ? 2 : 3;
        int const to = from ^ 1;
        for (std::size_t i = 0; i < team.size(); ++i)
            if (isAlive(team[i]) && team[i].Tank && team[i].Post == from)
            {
                moveMember(i, to, TransitionReason::RebalanceRear, true);
                break;
            }
    }

    return events;
}
}  // namespace RaidRelay

#endif  // PLAYERBOTS_RAID_RELAY_H
