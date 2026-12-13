/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaFocus.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>

#include "Battleground.h"
#include "GridDefines.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "json.hpp"

namespace ArenaFocus
{
namespace
{
struct Weights
{
    float Wounded = 0;
    float Distance = 0;
    float Stickiness = 0;
    float Assist = 0;
};

struct Plan
{
    uint32 Instance;
    std::array<Seat, 4> Seats;
    std::array<Weights, 4> Profiles;
    std::array<EscapeSettings, 4> Escape;
    std::shared_ptr<std::vector<Pillar> const> Pillars;
};

std::mutex lock;
std::shared_ptr<Plan const> active;

std::shared_ptr<Plan const> FindSeat(Player* bot, std::size_t& index)
{
    std::lock_guard guard(lock);
    if (!active || active->Instance != bot->GetInstanceId())
        return {};

    auto const& seats = active->Seats;
    auto const it =
        std::find_if(seats.begin(), seats.end(), [bot](Seat const& seat) { return seat.Guid == bot->GetGUID(); });
    if (it == seats.end())
        return {};

    index = it - seats.begin();
    return active;
}

void Apply(EscapeSettings& settings, nlohmann::json const& layer)
{
    if (!layer.is_object())
        throw std::invalid_argument("expected an arena pressure object");

    for (auto const& [key, value] : layer.items())
    {
        auto number = [&](float low, float high)
        {
            float const n = value.get<float>();
            if (!value.is_number() || !std::isfinite(n) || n < low || n > high)
                throw std::invalid_argument("invalid arena pressure setting " + key);

            return n;
        };
        if (key == "enabled")
            settings.Enabled = value.get<bool>();
        else if (key == "ranged_threat")
            settings.RangedThreat = value.get<bool>();
        else if (key == "use_pillars")
            settings.UsePillars = value.get<bool>();
        else if (key == "contact")
            settings.Contact = number(3.0f, 10.0f);
        else if (key == "step")
            settings.Step = number(4.0f, 12.0f);
        else if (key == "max_partner_distance")
            settings.MaxPartnerDistance = number(20.0f, 38.0f);
        else if (key == "peel_distance")
            settings.PeelDistance = number(3.0f, 10.0f);
        else if (key == "repeat_ms" && value.is_number_integer())
            settings.RepeatMs = static_cast<uint32>(number(1200, 8000));
        else
            throw std::invalid_argument("unknown or invalid arena pressure setting " + key);
    }
}

void Apply(Weights& profile, nlohmann::json const& layer)
{
    if (!layer.is_object())
        throw std::invalid_argument("expected an arena focus object");

    for (auto const& [key, value] : layer.items())
    {
        float const weight = value.get<float>();
        if (!std::isfinite(weight) || weight < 0 || weight > 100)
            throw std::invalid_argument("invalid weight for " + key);

        if (key == "wounded")
            profile.Wounded = weight;
        else if (key == "distance")
            profile.Distance = weight;
        else if (key == "stickiness")
            profile.Stickiness = weight;
        else if (key == "assist")
            profile.Assist = weight;
        else
            throw std::invalid_argument("unknown arena focus weight " + key);
    }
}
}  // namespace

void Install(uint32 instance, std::array<Seat, 4> const& seats, std::string const& path)
{
    std::ifstream file(path);
    auto data = nlohmann::json::parse(file);
    auto next = std::make_shared<Plan>();
    next->Instance = instance;
    next->Seats = seats;
    if (data.contains("pillars"))
    {
        auto pillars = std::make_shared<std::vector<Pillar>>();
        auto const& rows = data.at("pillars").at("559");
        if (!rows.is_array() || rows.size() > 16)
            throw std::invalid_argument("invalid Nagrand pillars");

        for (auto const& row : rows)
        {
            auto const [x, y, radius] = row.get<std::array<float, 3>>();
            if (row.size() != 3 || !Acore::IsValidMapCoord(x, y) || radius < 2.0f || radius > 15.0f)
                throw std::invalid_argument("invalid Nagrand pillar");

            pillars->push_back({x, y, radius});
        }
        next->Pillars = std::move(pillars);
    }
    for (std::size_t i = 0; i < seats.size(); ++i)
    {
        auto configure = [&](auto& profile, nlohmann::json const& section)
        {
            Apply(profile, section.at("_global"));
            auto layer = [&](char const* group, std::string const& name)
            {
                if (section.contains(group) && section.at(group).contains(name))
                    Apply(profile, section.at(group).at(name));
            };
            layer("classes", seats[i].Spec);
            layer("compositions", seats[i].Team);
            layer("matchups", seats[i].Team + "_vs_" + seats[i ^ 2].Team);
        };
        configure(next->Profiles[i], data);
        if (data.contains("pressure"))
            configure(next->Escape[i], data.at("pressure"));
    }

    std::lock_guard guard(lock);
    active = std::move(next);
}

void Clear()
{
    std::lock_guard guard(lock);
    active.reset();
}

EscapeSettings SettingsFor(Player* bot)
{
    std::size_t index;
    auto plan = FindSeat(bot, index);
    return plan ? plan->Escape[index] : EscapeSettings{};
}

Pressure Observe(Player* bot)
{
    std::size_t index;
    auto plan = FindSeat(bot, index);
    if (!plan || !bot->IsAlive())
        return {};

    Battleground* arena = bot->GetBattleground();
    if (!arena || arena->GetStatus() != STATUS_IN_PROGRESS)
        return {};

    Pressure view;
    view.Settings = plan->Escape[index];
    if (bot->GetMapId() == 559)
        view.Pillars = plan->Pillars;

    view.Partner = ObjectAccessor::GetPlayer(*bot, plan->Seats[index ^ 1].Guid);
    for (std::size_t slot : {index ^ 2, index ^ 3})
    {
        Player* enemy = ObjectAccessor::GetPlayer(*bot, plan->Seats[slot].Guid);
        if (!enemy || !enemy->IsAlive())
            continue;

        ++view.LivingEnemies;
        bool const caster = plan->Escape[slot].RangedThreat;
        view.HasCaster |= caster;
        bool const sight = bot->IsWithinLOSInMap(enemy);
        view.CasterInSight |= caster && sight;
        if (!sight || !bot->CanSeeOrDetect(enemy))
            continue;

        float const distance = bot->GetExactDist(enemy);
        if (caster && (!view.Caster || distance < bot->GetExactDist(view.Caster)))
            view.Caster = enemy;

        if (enemy->GetVictim() == bot && enemy->HasUnitState(UNIT_STATE_MELEE_ATTACKING) &&
            distance <= view.Settings.Contact && (!view.Attacker || distance < bot->GetExactDist(view.Attacker)))
        {
            if (view.Attacker)
                view.OtherEnemy = view.Attacker;

            view.Attacker = enemy;
        }
        else
            view.OtherEnemy = enemy;
    }
    return view;
}

std::optional<Unit*> Select(Player* bot)
{
    std::size_t index;
    auto plan = FindSeat(bot, index);
    if (!plan)
        return std::nullopt;

    Battleground* arena = bot->GetBattleground();
    if (!arena || arena->GetStatus() != STATUS_IN_PROGRESS)
        return nullptr;

    auto const& seats = plan->Seats;
    Weights const& w = plan->Profiles[index];
    Player* ally = ObjectAccessor::GetPlayer(*bot, seats[index ^ 1].Guid);
    Unit* best = nullptr;
    float bestScore = 0;
    for (Seat const& seat : seats)
    {
        Player* player = ObjectAccessor::GetPlayer(*bot, seat.Guid);
        if (!player || player->GetBgTeamId() == bot->GetBgTeamId() || !player->IsAlive() ||
            !bot->CanSeeOrDetect(player) || !bot->IsValidAttackTarget(player) ||
            !bot->IsWithinDistInMap(player, 40.0f) || !bot->IsWithinLOSInMap(player) ||
            player->HasBreakableByDamageCrowdControlAura())
            continue;

        float score = w.Wounded * (1.0f - player->GetHealthPct() / 100.0f) - w.Distance * bot->GetDistance(player);
        if (bot->GetTarget() == seat.Guid)
            score += w.Stickiness;
        if (ally && ally->IsAlive() && ally->GetTarget() == seat.Guid)
            score += w.Assist;
        if (!best || score > bestScore)
        {
            bestScore = score;
            best = player;
        }
    }
    return best;
}
}  // namespace ArenaFocus
