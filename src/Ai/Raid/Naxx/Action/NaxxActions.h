/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NAXXACTIONS_H
#define PLAYERBOTS_NAXXACTIONS_H

#include "Action.h"
#include "AttackAction.h"
#include "GenericSpellActions.h"
#include "MovementActions.h"
#include "NaxxBossHelper.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"

class GrobbulusGoBehindAction : public MovementAction
{
public:
    GrobbulusGoBehindAction(PlayerbotAI* botAI, float distance = 24.0f, float delta_angle = M_PI / 8)
        : MovementAction(botAI, "grobbulus go behind")
    {
        this->distance = distance;
        this->delta_angle = delta_angle;
    }
    virtual bool Execute(Event event);

protected:
    float distance, delta_angle;
};

class GrobbulusRotateAction : public RotateAroundTheCenterPointAction
{
public:
    GrobbulusRotateAction(PlayerbotAI* botAI)
        : RotateAroundTheCenterPointAction(botAI, "rotate grobbulus", 3281.23f, -3310.38f, 35.0f, 8, true, M_PI) {}
    virtual bool isUseful() override
    {
        return RotateAroundTheCenterPointAction::isUseful() && PlayerbotAI::IsMainTank(bot) &&
               AI_VALUE2(bool, "has aggro", "boss target");
    }
    uint32 GetCurrWaypoint() override;
};

class GrobbulusMoveCenterAction : public MoveInsideAction
{
public:
    GrobbulusMoveCenterAction(PlayerbotAI* botAI) : MoveInsideAction(botAI, 3281.23f, -3310.38f, 5.0f) {}
};

class GrobbulusMoveAwayAction : public MovementAction
{
public:
    GrobbulusMoveAwayAction(PlayerbotAI* botAI, float distance = 18.0f)
        : MovementAction(botAI, "grobbulus move away"), distance(distance)
    {
    }
    bool Execute(Event event) override;

private:
    float distance;
};

class HeiganFollowMasterAction : public MovementAction
{
public:
    HeiganFollowMasterAction(PlayerbotAI* botAI) : MovementAction(botAI, "heigan follow master") {}
    bool Execute(Event event) override;
};

class HeiganPlatformAction : public MovementAction
{
public:
    HeiganPlatformAction(PlayerbotAI* botAI)
        : MovementAction(botAI, "heigan platform"), slow_phase_start_ms(0), last_seen_ms(0) {}
    bool Execute(Event event) override;

private:
    uint32 slow_phase_start_ms;
    uint32 last_seen_ms;
};

class HeiganDanceAction : public MovementAction
{
public:
    HeiganDanceAction(PlayerbotAI* botAI)
        : MovementAction(botAI, "heigan dance"), phase_start_ms(0), last_seen_ms(0),
          fast_phase(false) {}
    bool Execute(Event event) override;

private:
    uint8 ComputeSafeSection(uint32 now) const;

    uint32 phase_start_ms;
    uint32 last_seen_ms;
    bool fast_phase;
};

class ThaddiusAttackNearestPetAction : public AttackAction
{
public:
    ThaddiusAttackNearestPetAction(PlayerbotAI* botAI) : AttackAction(botAI, "thaddius attack nearest pet"), helper(botAI) {}
    virtual bool Execute(Event event);
    virtual bool isUseful();

private:
    ThaddiusBossHelper helper;
};

class ThaddiusMoveToPlatformAction : public MovementAction
{
public:
    ThaddiusMoveToPlatformAction(PlayerbotAI* botAI) : MovementAction(botAI, "thaddius move to platform") {}
    virtual bool Execute(Event event);
    virtual bool isUseful();
};

class ThaddiusMovePolarityAction : public MovementAction
{
public:
    ThaddiusMovePolarityAction(PlayerbotAI* botAI) : MovementAction(botAI, "thaddius move polarity") {}
    virtual bool Execute(Event event);
    virtual bool isUseful();
};

class RazuviousUseObedienceCrystalAction : public MovementAction
{
public:
    RazuviousUseObedienceCrystalAction(PlayerbotAI* botAI)
        : MovementAction(botAI, "razuvious use obedience crystal"), helper(botAI)
    {
    }
    bool Execute(Event event) override;

private:
    RazuviousBossHelper helper;
};

class RazuviousTargetAction : public AttackAction
{
public:
    RazuviousTargetAction(PlayerbotAI* botAI) : AttackAction(botAI, "razuvious target"), helper(botAI) {}
    bool Execute(Event event) override;

private:
    RazuviousBossHelper helper;
};

class FourHorsemenAttractAlternativelyAction : public AttackAction
{
public:
    FourHorsemenAttractAlternativelyAction(PlayerbotAI* botAI) : AttackAction(botAI, "four horsemen attract alternatively"), helper(botAI)
    {
    }
    bool Execute(Event event) override;

protected:
    FourHorsemenBossHelper helper;
};

class FourHorsemenAttackInOrderAction : public AttackAction
{
public:
    FourHorsemenAttackInOrderAction(PlayerbotAI* botAI) : AttackAction(botAI, "four horsemen attack in order"), helper(botAI) {}
    bool Execute(Event event) override;

protected:
    FourHorsemenBossHelper helper;
};

class FourHorsemenAvoidVoidZoneAction : public MovementAction
{
public:
    FourHorsemenAvoidVoidZoneAction(PlayerbotAI* botAI)
        : MovementAction(botAI, "four horsemen avoid void zone"), helper(botAI) {}
    bool Execute(Event event) override;

protected:
    FourHorsemenBossHelper helper;
};

class FourHorsemenBackPhaseAction : public AttackAction
{
public:
    FourHorsemenBackPhaseAction(PlayerbotAI* botAI) : AttackAction(botAI, "four horsemen back phase"), helper(botAI) {}
    bool Execute(Event event) override;

protected:
    FourHorsemenBossHelper helper;
};

class FourHorsemenHealerBleedOffMarkAction : public MovementAction
{
public:
    FourHorsemenHealerBleedOffMarkAction(PlayerbotAI* botAI)
        : MovementAction(botAI, "four horsemen healer bleed off mark"), helper(botAI) {}
    bool Execute(Event event) override;

protected:
    FourHorsemenBossHelper helper;
};

class SapphironGroundPositionAction : public MovementAction
{
public:
    SapphironGroundPositionAction(PlayerbotAI* botAI) : MovementAction(botAI, "sapphiron ground position"), helper(botAI) {}
    bool Execute(Event event) override;

protected:
    SapphironBossHelper helper;
};

class SapphironFlightPositionAction : public MovementAction
{
public:
    SapphironFlightPositionAction(PlayerbotAI* botAI) : MovementAction(botAI, "sapphiron flight position"), helper(botAI) {}
    bool Execute(Event event) override;

protected:
    SapphironBossHelper helper;
};

class KelthuzadChooseTargetAction : public AttackAction
{
public:
    KelthuzadChooseTargetAction(PlayerbotAI* botAI) : AttackAction(botAI, "kel'thuzad choose target"), helper(botAI) {}
    virtual bool Execute(Event event);

private:
    KelthuzadBossHelper helper;
};

class KelthuzadPositionAction : public MovementAction
{
public:
    KelthuzadPositionAction(PlayerbotAI* botAI) : MovementAction(botAI, "kel'thuzad position"), helper(botAI) {}
    virtual bool Execute(Event event);

private:
    KelthuzadBossHelper helper;
};

class KelthuzadControlPetAction : public Action
{
public:
    KelthuzadControlPetAction(PlayerbotAI* botAI) : Action(botAI, "kel'thuzad control pet"), helper(botAI) {}
    virtual bool Execute(Event event);

private:
    KelthuzadBossHelper helper;
};

class MaexxnaAttackWebWrapAction : public AttackAction
{
public:
    MaexxnaAttackWebWrapAction(PlayerbotAI* botAI)
        : AttackAction(botAI, "maexxna attack web wrap"), helper(botAI) {}
    bool Execute(Event event) override;

private:
    MaexxnaBossHelper helper;
};

class MaexxnaHandOfSacrificeOnMainTankAction : public BuffOnMainTankAction
{
public:
    MaexxnaHandOfSacrificeOnMainTankAction(PlayerbotAI* botAI)
        : BuffOnMainTankAction(botAI, "hand of sacrifice") {}
};

class MaexxnaGuardianSpiritOnMainTankAction : public HealPartyMemberAction
{
public:
    MaexxnaGuardianSpiritOnMainTankAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "guardian spirit", 40.0f, HealingManaEfficiency::MEDIUM) {}

    Value<Unit*>* GetTargetValue() override
    {
        return context->GetValue<Unit*>("main tank", "guardian spirit");
    }
    std::string const getName() override { return "guardian spirit on main tank"; }
};

class AnubrekhanChooseTargetAction : public AttackAction
{
public:
    AnubrekhanChooseTargetAction(PlayerbotAI* botAI) : AttackAction(botAI, "anub'rekhan choose target") {}
    bool Execute(Event event) override;
};

class AnubrekhanPositionAction : public RotateAroundTheCenterPointAction
{
public:
    AnubrekhanPositionAction(PlayerbotAI* botAI)
        : RotateAroundTheCenterPointAction(botAI, "anub'rekhan position", 3272.49f, -3476.27f, 45.0f, 16) {}
    bool Execute(Event event) override;
};

class GluthChooseTargetAction : public AttackAction
{
public:
    GluthChooseTargetAction(PlayerbotAI* botAI) : AttackAction(botAI, "gluth choose target"), helper(botAI) {}
    bool Execute(Event event) override;

private:
    GluthBossHelper helper;
};

class GluthPositionAction : public RotateAroundTheCenterPointAction
{
public:
    GluthPositionAction(PlayerbotAI* botAI)
        : RotateAroundTheCenterPointAction(botAI, "gluth position", 3293.61f, -3149.01f, 12.0f, 12), helper(botAI) {}
    bool Execute(Event event) override;

private:
    GluthBossHelper helper;
};

class GluthSlowdownAction : public MovementAction
{
public:
    GluthSlowdownAction(PlayerbotAI* botAI) : MovementAction(botAI, "gluth slowdown"), helper(botAI) {}
    bool Execute(Event event) override;

private:
    GluthBossHelper helper;
};

class GluthBurnAddsAction : public AttackAction
{
public:
    GluthBurnAddsAction(PlayerbotAI* botAI) : AttackAction(botAI, "gluth burn adds"), helper(botAI) {}
    bool Execute(Event event) override;

private:
    GluthBossHelper helper;
};

class LoathebPositionAction : public MovementAction
{
public:
    LoathebPositionAction(PlayerbotAI* botAI) : MovementAction(botAI, "loatheb position"), helper(botAI) {}
    virtual bool Execute(Event event);

private:
    LoathebBossHelper helper;
};

class LoathebChooseTargetAction : public AttackAction
{
public:
    LoathebChooseTargetAction(PlayerbotAI* botAI) : AttackAction(botAI, "loatheb choose target"), helper(botAI) {}
    virtual bool Execute(Event event);

private:
    LoathebBossHelper helper;
};

class NothAddTankAction : public AttackAction
{
public:
    NothAddTankAction(PlayerbotAI* botAI) : AttackAction(botAI, "noth tank adds") {}
    bool Execute(Event event) override;
};

#endif
