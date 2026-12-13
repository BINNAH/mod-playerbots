/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AoeValues.h"

#include <map>
#include <utility>
#include <vector>

#include "Playerbots.h"
#include "ServerFacade.h"
#include "SpellAuraEffects.h"

namespace
{
struct DensityTarget
{
    ObjectGuid Guid;
    float X;
    float Y;
    float Size;

    bool operator==(DensityTarget const&) const = default;
};

struct DensityResult
{
    std::vector<DensityTarget> Targets;
    float Diameter = 0.0f;
    GuidVector Group;
};

GuidVector FindMaxDensity(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    GuidVector const units = *botAI->GetAiObjectContext()->GetValue<GuidVector>("possible targets");
    if (units.empty())
        return {};

    // Count and position are requested repeatedly during crowd control selection.
    // Always resolve live targets. Only reuse the 2D calculation for identical
    // inputs to WorldObject::GetDistance2d, including order for ties and duplicates.
    std::vector<DensityTarget> targets;
    std::vector<Unit*> resolved;
    targets.reserve(units.size());
    resolved.reserve(units.size());
    for (ObjectGuid guid : units)
    {
        if (Unit* unit = botAI->GetUnit(guid))
        {
            targets.push_back({guid, unit->GetPositionX(), unit->GetPositionY(), unit->GetObjectSize()});
            resolved.push_back(unit);
        }
    }

    static thread_local DensityResult last;
    float const diameter = sPlayerbotAIConfig.AoeRadius * 2;
    if (last.Diameter == diameter && last.Targets == targets)
        return last.Group;

    // Keep both directions. Rounding near the boundary can depend on the
    // order in which the two object sizes are subtracted.
    ServerFacade& facade = ServerFacade::instance();
    std::map<ObjectGuid, GuidVector> groups;
    GuidVector* best = nullptr;
    for (size_t i = 0; i < resolved.size(); ++i)
    {
        GuidVector& group = groups[targets[i].Guid];
        for (size_t j = 0; j < resolved.size(); ++j)
        {
            float const distance = facade.GetDistance2d(resolved[i], resolved[j]);
            if (facade.IsDistanceLessOrEqualThan(distance, diameter))
                group.push_back(targets[j].Guid);
        }

        if (!best || group.size() > best->size())
            best = &group;
    }

    last.Targets = std::move(targets);
    last.Diameter = diameter;
    last.Group = best ? std::move(*best) : GuidVector{};
    return last.Group;
}
}  // namespace

WorldLocation AoePositionValue::Calculate()
{
    GuidVector group = FindMaxDensity(bot);
    if (group.empty())
        return WorldLocation();

    // Note: don't know where these values come from or even used.
    float x1 = 0.f;
    float y1 = 0.f;
    float x2 = 0.f;
    float y2 = 0.f;
    for (GuidVector::iterator i = group.begin(); i != group.end(); ++i)
    {
        Unit* unit = GET_PLAYERBOT_AI(bot)->GetUnit(*i);
        if (!unit)
            continue;

        if (i == group.begin() || x1 > unit->GetPositionX())
            x1 = unit->GetPositionX();

        if (i == group.begin() || x2 < unit->GetPositionX())
            x2 = unit->GetPositionX();

        if (i == group.begin() || y1 > unit->GetPositionY())
            y1 = unit->GetPositionY();

        if (i == group.begin() || y2 < unit->GetPositionY())
            y2 = unit->GetPositionY();
    }

    float x = (x1 + x2) / 2;
    float y = (y1 + y2) / 2;
    float z = bot->GetPositionZ() + CONTACT_DISTANCE;
    ;
    bot->UpdateAllowedPositionZ(x, y, z);
    return WorldLocation(bot->GetMapId(), x, y, z, 0);
}

uint8 AoeCountValue::Calculate() { return FindMaxDensity(bot).size(); }

bool HasAreaDebuffValue::Calculate()
{
    for (uint32 auraType = SPELL_AURA_BIND_SIGHT; auraType < TOTAL_AURAS; auraType++)
    {
        Unit::AuraEffectList const& auras = botAI->GetBot()->GetAuraEffectsByType((AuraType)auraType);

        if (auras.empty())
            continue;

        for (AuraEffect const* aurEff : auras)
        {
            SpellInfo const* proto = aurEff->GetSpellInfo();

            if (!proto)
                continue;

            uint32 trigger_spell_id = proto->Effects[aurEff->GetEffIndex()].TriggerSpell;
            if (trigger_spell_id == 29767)  // Overload
            {
                return true;
            }
            else
            {
                return (!proto->IsPositive() && aurEff->IsPeriodic() && proto->HasAreaAuraEffect());
            }
        }
    }

    return false;
}

Aura* AreaDebuffValue::Calculate()
{
    // Unit::AuraApplicationMap& map = bot->GetAppliedAuras();
    Unit::AuraEffectList const& aurasPeriodicDamage = bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE);
    Unit::AuraEffectList const& aurasPeriodicDamagePercent =
        bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE_PERCENT);
    Unit::AuraEffectList const& aurasPeriodicTriggerSpell =
        bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_TRIGGER_SPELL);
    Unit::AuraEffectList const& aurasPeriodicTriggerWithValueSpell =
        bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE);
    Unit::AuraEffectList const& aurasDummy = bot->GetAuraEffectsByType(SPELL_AURA_DUMMY);
    for (Unit::AuraEffectList const& list : {aurasPeriodicDamage, aurasPeriodicDamagePercent, aurasPeriodicTriggerSpell,
                                             aurasPeriodicTriggerWithValueSpell, aurasDummy})
    {
        for (auto i = list.begin(); i != list.end(); ++i)
        {
            AuraEffect* aurEff = *i;
            if (!aurEff)
                continue;
            Aura* aura = aurEff->GetBase();
            if (!aura)
                continue;
            AuraObjectType type = aura->GetType();
            bool isPositive = aura->GetSpellInfo()->IsPositive();
            if (type == DYNOBJ_AURA_TYPE && !isPositive)
            {
                DynamicObject* dynOwner = aura->GetDynobjOwner();
                if (!dynOwner)
                {
                    continue;
                }
                // float radius = dynOwner->GetRadius();
                // if (radius > 12.0f)
                //     continue;
                return aura;
            }
        }
    }
    return nullptr;
}
