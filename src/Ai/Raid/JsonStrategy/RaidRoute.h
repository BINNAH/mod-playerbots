/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RAID_ROUTE_H
#define PLAYERBOTS_RAID_ROUTE_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace RaidRoute
{
struct Edge
{
    float X = 0, Y = 0, Z = 0;
};

struct Crossing
{
    Edge From;
    Edge To;
    bool Ready = false;
};

// Bounded fan of terrain samples. Require a level approach, a real gap below both floors,
// a short descending jump and a landing with some runout on the requested surface.
template <typename Height>
Crossing FindCrossing(Edge start, Edge goal, Height height)
{
    Crossing best;
    float score = 1000.0f;
    float const direction = std::atan2(goal.Y - start.Y, goal.X - start.X);
    float const drop = start.Z - goal.Z;
    if (drop < 4.0f || drop > 13.0f)
        return best;

    for (int ray = -9; ray <= 9; ++ray)
    {
        float const angle = direction + ray * 0.13f;
        float const dx = std::cos(angle);
        float const dy = std::sin(angle);
        Edge lip = start;
        bool gap = false;
        for (int step = 1; step <= 40; ++step)
        {
            float x = start.X + step * dx;
            float y = start.Y + step * dy;
            float z = height(x, y);
            if (!gap && std::abs(z - start.Z) < 1.75f)
            {
                lip = {x, y, z};
                continue;
            }

            float const length = std::hypot(x - lip.X, y - lip.Y);
            if (length > 12.0f || z > start.Z + 2.0f)
                break;

            if (z < goal.Z - 2.5f)
            {
                gap = true;
                continue;
            }

            if (!gap || std::abs(z - goal.Z) > 2.5f)
                break;

            float const landing = height(x + dx, y + dy);
            float const remaining = std::hypot(goal.X - x, goal.Y - y);
            float const cost = step + remaining + length;
            if (cost < score && std::abs(z - landing) < 1.0f &&
                remaining < std::hypot(goal.X - start.X, goal.Y - start.Y))
            {
                best = {lip, {x + dx, y + dy, landing}, true};
                score = cost;
            }
            break;
        }
    }

    return best;
}


// The caller validates that repeatFrom is strictly less than count.
inline std::size_t Step(std::size_t beat, std::size_t count, std::size_t repeatFrom)
{
    return beat < count ? beat : repeatFrom + (beat - repeatFrom) % (count - repeatFrom);
}

// Project beyond the shelter along the ray from the threat through its center.
inline bool Behind(float sourceX, float sourceY, float shelterX, float shelterY, float offset, float& x, float& y)
{
    float dx = shelterX - sourceX;
    float dy = shelterY - sourceY;
    float length = std::hypot(dx, dy);
    if (length < 0.1f)
        return false;
    x = shelterX + dx * offset / length;
    y = shelterY + dy * offset / length;
    return true;
}

// Freeze the formation at the cue. Sorting rows and columns by current position limits crossings.
struct Slot
{
    std::size_t Index;
    float X, Y;
};

inline void Spread(std::vector<Slot>& slots, float spacing)
{
    if (slots.empty())
        return;

    float x = 0.0f;
    float y = 0.0f;
    for (auto const& slot : slots)
    {
        x += slot.X;
        y += slot.Y;
    }
    x /= float(slots.size());
    y /= float(slots.size());
    auto const width = std::size_t(std::ceil(std::sqrt(slots.size())));
    auto const height = (slots.size() + width - 1) / width;
    std::stable_sort(slots.begin(), slots.end(), [](Slot a, Slot b) { return a.Y < b.Y; });
    for (std::size_t row = 0; row < height; ++row)
    {
        auto first = slots.begin() + row * width;
        auto const count = std::min(width, slots.size() - row * width);
        std::stable_sort(first, first + count, [](Slot a, Slot b) { return a.X < b.X; });
        for (std::size_t col = 0; col < count; ++col)
        {
            first[col].X = x + (float(col) - float(count - 1) * 0.5f) * spacing;
            first[col].Y = y + (float(row) - float(height - 1) * 0.5f) * spacing;
        }
    }
}

// Test the proposed eye ray, not the line from the moving player or the block's owner.
template <class Floor, class Blocked>
bool Shadow(Edge source, Edge block, float offset, float eye, Floor floor, Blocked blocked, Edge& goal)
{
    if (!Behind(source.X, source.Y, block.X, block.Y, offset, goal.X, goal.Y))
        return false;

    goal.Z = floor(goal.X, goal.Y, block.Z);
    if (!std::isfinite(goal.Z) || std::abs(goal.Z - block.Z) > 2.0f)
        return false;

    return blocked(Edge{goal.X, goal.Y, goal.Z + eye}, Edge{source.X, source.Y, source.Z + eye});
}
}  // namespace RaidRoute

#endif
