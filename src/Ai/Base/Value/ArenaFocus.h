/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ARENA_FOCUS_H
#define PLAYERBOTS_ARENA_FOCUS_H

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ObjectGuid.h"

class Player;
class Unit;

// One Lab match per worker. Players outside the registered instance use the normal PvP values.
namespace ArenaFocus
{
struct Seat
{
    ObjectGuid Guid;
    std::string Spec;
    std::string Team;
};

struct EscapeSettings
{
    bool Enabled = false;
    bool RangedThreat = false;
    bool UsePillars = false;
    float Contact = 6.0f;
    float Step = 8.0f;
    float MaxPartnerDistance = 36.0f;
    float PeelDistance = 6.0f;
    uint32 RepeatMs = 2400;
};

struct Pillar
{
    float X, Y, Radius;
};

// Local view of this tick only. Never retain the resolved players across updates.
struct Pressure
{
    EscapeSettings Settings;
    std::shared_ptr<std::vector<Pillar> const> Pillars;
    Player* Partner = nullptr;
    Player* Attacker = nullptr;
    Player* OtherEnemy = nullptr;
    Player* Caster = nullptr;
    uint8 LivingEnemies = 0;
    bool HasCaster = false;
    bool CasterInSight = false;
};

void Install(uint32 instance, std::array<Seat, 4> const& seats, std::string const& path);
void Clear();
std::optional<Unit*> Select(Player* bot);
EscapeSettings SettingsFor(Player* bot);
Pressure Observe(Player* bot);
}  // namespace ArenaFocus

#endif
