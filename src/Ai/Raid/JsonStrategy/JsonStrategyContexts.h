/*
 * JSON-driven raid strategy — factory contexts.
 *
 * Registers the data-driven strategy ("json-raid") plus all generic Level-2
 * trigger and action shape factories. Added to the shared context lists in
 * BuildShared*Contexts.cpp.
 */
#ifndef _PLAYERBOT_JSONSTRATEGYCONTEXTS_H
#define _PLAYERBOT_JSONSTRATEGYCONTEXTS_H

#include "Action.h"
#include "NamedObjectContext.h"
#include "Strategy.h"
#include "Trigger.h"

#include "JsonRaidStrategy.h"
#include "JsonStrategyActions.h"
#include "JsonStrategyTriggers.h"

class JsonStrategyContext : public NamedObjectContext<Strategy>
{
public:
    JsonStrategyContext() : NamedObjectContext<Strategy>(false, true)
    {
        creators["json-raid"] = &JsonStrategyContext::json_raid;
    }

private:
    static Strategy* json_raid(PlayerbotAI* ai) { return new JsonRaidStrategy(ai); }
};

class JsonStrategyActionContext : public NamedObjectContext<Action>
{
public:
    JsonStrategyActionContext()
    {
        creators["json orbit"] = &JsonStrategyActionContext::json_orbit;
        creators["json stack"] = &JsonStrategyActionContext::json_stack;
        creators["json relay"] = &JsonStrategyActionContext::json_relay;
        creators["json spread"] = &JsonStrategyActionContext::json_spread;
        creators["json attackpick"] = &JsonStrategyActionContext::json_attackpick;
        creators["json movetotarget"] = &JsonStrategyActionContext::json_movetotarget;
        creators["json tankadds"] = &JsonStrategyActionContext::json_tankadds;
        creators["json safezone"] = &JsonStrategyActionContext::json_safezone;
        creators["json posboss"] = &JsonStrategyActionContext::json_posboss;
        creators["json snarearea"] = &JsonStrategyActionContext::json_snarearea;
        creators["json supportkite"] = &JsonStrategyActionContext::json_supportkite;
        creators["json tankswap"] = &JsonStrategyActionContext::json_tankswap;
        // Phase 3 actions
        creators["json avoidground"] = &JsonStrategyActionContext::json_avoidground;
        creators["json coordcd"] = &JsonStrategyActionContext::json_coordcd;
        creators["json castunit"] = &JsonStrategyActionContext::json_castunit;
        creators["json charmcast"] = &JsonStrategyActionContext::json_charmcast;
        creators["json parkadd"] = &JsonStrategyActionContext::json_parkadd;
        creators["json seekobj"] = &JsonStrategyActionContext::json_seekobj;
        creators["json avoidobj"] = &JsonStrategyActionContext::json_avoidobj;
    }

private:
    static Action* json_orbit(PlayerbotAI* ai) { return new JsonOrbitPointAction(ai); }
    static Action* json_stack(PlayerbotAI* ai) { return new JsonStackPointAction(ai); }
    static Action* json_relay(PlayerbotAI* ai) { return new JsonRelayAction(ai); }
    static Action* json_spread(PlayerbotAI* ai) { return new JsonSpreadAction(ai); }
    static Action* json_attackpick(PlayerbotAI* ai) { return new JsonAttackAction(ai); }
    static Action* json_movetotarget(PlayerbotAI* ai) { return new JsonMoveToTargetAction(ai); }
    static Action* json_tankadds(PlayerbotAI* ai) { return new JsonTankAddsAction(ai); }
    static Action* json_safezone(PlayerbotAI* ai) { return new JsonTimedSafeZoneAction(ai); }
    static Action* json_posboss(PlayerbotAI* ai) { return new JsonPositionVsBossAction(ai); }
    static Action* json_snarearea(PlayerbotAI* ai) { return new JsonSnareAreaAction(ai); }
    static Action* json_supportkite(PlayerbotAI* ai) { return new JsonSupportKiteAction(ai); }
    static Action* json_tankswap(PlayerbotAI* ai) { return new JsonTankSwapAction(ai); }
    static Action* json_avoidground(PlayerbotAI* ai) { return new JsonAvoidAoeGroundAction(ai); }
    static Action* json_coordcd(PlayerbotAI* ai) { return new JsonCoordinatedCdAction(ai); }
    static Action* json_castunit(PlayerbotAI* ai) { return new JsonCastOnUnitAction(ai); }
    static Action* json_charmcast(PlayerbotAI* ai) { return new JsonCharmAndCastAction(ai); }
    static Action* json_parkadd(PlayerbotAI* ai) { return new JsonParkAddAction(ai); }
    static Action* json_seekobj(PlayerbotAI* ai) { return new JsonSeekObjectAction(ai); }
    static Action* json_avoidobj(PlayerbotAI* ai) { return new JsonAvoidObjectAction(ai); }
};

class JsonStrategyTriggerContext : public NamedObjectContext<Trigger>
{
public:
    JsonStrategyTriggerContext()
    {
        creators["json encounter"] = &JsonStrategyTriggerContext::json_encounter;
        creators["json precast"] = &JsonStrategyTriggerContext::json_precast;
        creators["json addsnear"] = &JsonStrategyTriggerContext::json_addsnear;
        creators["json aggroby"] = &JsonStrategyTriggerContext::json_aggroby;
        creators["json isalive"] = &JsonStrategyTriggerContext::json_isalive;
        creators["json hpahead"] = &JsonStrategyTriggerContext::json_hpahead;
        creators["json engage"] = &JsonStrategyTriggerContext::json_engage;
        creators["json targetvictim"] = &JsonStrategyTriggerContext::json_targetvictim;
        creators["json scoped"] = &JsonStrategyTriggerContext::json_scoped;
        // Phase 3 triggers
        creators["json bosshp"] = &JsonStrategyTriggerContext::json_bosshp;
        creators["json unitaura"] = &JsonStrategyTriggerContext::json_unitaura;
        creators["json bosscast"] = &JsonStrategyTriggerContext::json_bosscast;
        creators["json tanklowhp"] = &JsonStrategyTriggerContext::json_tanklowhp;
        creators["json raidlowhp"] = &JsonStrategyTriggerContext::json_raidlowhp;
        creators["json addalive"] = &JsonStrategyTriggerContext::json_addalive;
        creators["json memberdead"] = &JsonStrategyTriggerContext::json_memberdead;
    }

private:
    static Trigger* json_encounter(PlayerbotAI* ai) { return new JsonEncounterActiveTrigger(ai); }
    static Trigger* json_precast(PlayerbotAI* ai) { return new JsonPreCastWindowTrigger(ai); }
    static Trigger* json_addsnear(PlayerbotAI* ai) { return new JsonAddsNearTrigger(ai); }
    static Trigger* json_aggroby(PlayerbotAI* ai) { return new JsonAggroByTrigger(ai); }
    static Trigger* json_isalive(PlayerbotAI* ai) { return new JsonIsAliveTrigger(ai); }
    static Trigger* json_hpahead(PlayerbotAI* ai) { return new JsonTargetHpAheadTrigger(ai); }
    static Trigger* json_engage(PlayerbotAI* ai) { return new JsonManualEngageTrigger(ai); }
    static Trigger* json_targetvictim(PlayerbotAI* ai) { return new JsonTargetVictimTrigger(ai); }
    static Trigger* json_scoped(PlayerbotAI* ai) { return new JsonScopedTrigger(ai); }
    static Trigger* json_bosshp(PlayerbotAI* ai) { return new JsonBossHpTrigger(ai); }
    static Trigger* json_unitaura(PlayerbotAI* ai) { return new JsonUnitAuraTrigger(ai); }
    static Trigger* json_bosscast(PlayerbotAI* ai) { return new JsonBossCastTrigger(ai); }
    static Trigger* json_tanklowhp(PlayerbotAI* ai) { return new JsonTankLowHpTrigger(ai); }
    static Trigger* json_raidlowhp(PlayerbotAI* ai) { return new JsonRaidLowHpTrigger(ai); }
    static Trigger* json_addalive(PlayerbotAI* ai) { return new JsonAddAliveTrigger(ai); }
    static Trigger* json_memberdead(PlayerbotAI* ai) { return new JsonMemberDeadTrigger(ai); }
};

#endif
