#include "JsonRaidStrategy.h"

#include "Action.h"
#include "AiObjectContext.h"
#include "GenericSpellActions.h"  // CastSpellAction / CastHealingSpellAction (@damage token)
#include "JsonStrategyActions.h"
#include "JsonStrategyLoader.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "RaidDecisionTrace.h"
#include "RaidExecution.h"
#include "Timer.h"                // getMSTime (grace-window timer for suppress)
#include "Trigger.h"

void JsonRaidStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    RaidJsonRuleSet& ruleSet = RaidJsonRuleSet::ForBot(botAI->GetBot()->GetGUID());

    // Lazy first load so the very first `.rjson on` has rules even before an
    // explicit `.rjson reload`.
    if (!ruleSet.Loaded())
        ruleSet.Load();

    for (JsonResolvedRule const& rule : ruleSet.Rules())
    {
        std::vector<NextAction> handlers;
        handlers.reserve(rule.actions.size());
        for (JsonResolvedAction const& act : rule.actions)
            handlers.push_back(NextAction(act.name, ACTION_RAID + act.priority));

        triggers.push_back(new TriggerNode(rule.trigger, std::move(handlers)));
    }
}

namespace
{
class AssignmentMultiplier final : public Multiplier
{
public:
    explicit AssignmentMultiplier(PlayerbotAI* ai) : Multiplier(ai, "raid assignment") {}

    float GetValue(Action* action) override
    {
        auto* turn = RaidExecution::Turn::For(bot);
        if (!turn || !action)
            return 1.0f;

        turn->Coordinating = true;
        auto const name = action->getName();
        auto deny = [&name](char const* reason)
        {
            RaidTrace::Note("guard", name, reason);
            return 0.0f;
        };

        if (name.ends_with("|lease=1") && !turn->Offered(action))
            return deny("expired");

        if (turn->Channel && !dynamic_cast<JsonCharmAndCastAction*>(action))
            return deny("channel");

        if (turn->Focus && (name == "dps assist" || name == "tank assist" || name == "attack least hp target" ||
                            dynamic_cast<JsonAttackAction*>(action)))
            return deny("focus");

        if (turn->Recovery && (name == "innervate" || name == "innervate on healer" || name == "mana tide totem" ||
                               name == "hymn of hope"))
        {
            if (!turn->AllowHealerRecovery || action->GetTargetName() != "healer low mana")
                return deny("coordinated recovery");
        }

        if (turn->LocalTank &&
            (name == "righteous defense" || name == "tank assist" || dynamic_cast<JsonTankAddsAction*>(action)))
            return deny("local tank");

        return 1.0f;
    }
};
}

void JsonRaidStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    RaidJsonRuleSet& ruleSet = RaidJsonRuleSet::ForBot(botAI->GetBot()->GetGUID());
    if (!ruleSet.Loaded())
        ruleSet.Load();

    bool assigned = false;
    for (auto const& rule : ruleSet.Rules())
        for (auto const& action : rule.actions)
            assigned |= action.name.ends_with("|lease=1");

    if (assigned)
        multipliers.push_back(new AssignmentMultiplier(botAI));

    for (JsonResolvedSuppress const& s : ruleSet.SuppressRules())
        multipliers.push_back(new JsonSuppressMultiplier(botAI, s.trigger, s.names, s.minAgeMs));
}

float JsonSuppressMultiplier::GetValue(Action* action)
{
    if (!action || _names.empty())
        return 1.0f;

    // Resolve the gating trigger once from the shared context (handles the
    // "base::qualifier" form, e.g. "json encounter::boss=heigan the unclean").
    if (!_resolved)
    {
        _trigger = context->GetTrigger(_triggerName);
        _resolved = true;
    }

    if (!_trigger || !_trigger->IsActive())
    {
        // Trigger inactive -> reset the grace timer so the next activation gets
        // a fresh window (e.g. a multi-wave phase that re-enters).
        _activeSince = 0;
        return 1.0f;
    }

    // Grace window: don't suppress until the trigger has been continuously active
    // for `_minAgeMs`. Lets a phase's INITIAL pickup happen normally (e.g. tanks
    // taunting their first add at pull) before in-phase suppression kicks in.
    if (_minAgeMs > 0)
    {
        uint32 now = getMSTime();
        if (_activeSince == 0)
            _activeSince = now;
        if (now - _activeSince < _minAgeMs)
            return 1.0f;
    }

    // Exact action-name match (the original behavior, e.g. "avoid aoe").
    if (_names.count(action->getName()))
        return 0.0f;

    // Reserve one channel for an encounter without matching its full serialized spell list.
    if (auto const* cooldown = dynamic_cast<JsonCoordinatedCdAction const*>(action))
        if (_names.count("@cd:" + cooldown->GetChannel()))
            return 0.0f;

    // Category token "@damage": zero every non-healing damage cast.
    if (_names.count("@damage") && dynamic_cast<CastSpellAction*>(action) &&
        !dynamic_cast<CastHealingSpellAction*>(action))
        return 0.0f;

    // Category token "@heal": zero every healing cast.
    if (_names.count("@heal") && dynamic_cast<CastHealingSpellAction*>(action))
        return 0.0f;

    // Category token "@aoe" (or "@cleave"): zero every AoE threat/damage cast so
    // DPS don't accidentally cleave protected adds (e.g. Faerlina Worshippers,
    // CC'd targets, Gluth chow).
    if ((_names.count("@aoe") || _names.count("@cleave")) &&
        action->getThreatType() == Action::ActionThreatType::Aoe)
        return 0.0f;

    return 1.0f;
}
