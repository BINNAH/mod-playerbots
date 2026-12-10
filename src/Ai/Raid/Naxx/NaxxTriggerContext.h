/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NAXXTRIGGERCONTEXT_H
#define PLAYERBOTS_NAXXTRIGGERCONTEXT_H

#include "BossAuraTriggers.h"
#include "NamedObjectContext.h"
#include "NaxxTriggers.h"

class RaidNaxxTriggerContext : public NamedObjectContext<Trigger>
{
public:
    RaidNaxxTriggerContext()
    {
        creators["mutating injection melee"] = &RaidNaxxTriggerContext::mutating_injection_melee;
        creators["mutating injection ranged"] = &RaidNaxxTriggerContext::mutating_injection_ranged;
        creators["mutating injection removed"] = &RaidNaxxTriggerContext::mutating_injection_removed;
        creators["grobbulus cloud"] = &RaidNaxxTriggerContext::grobbulus_cloud;
        creators["heigan fast dance"] = &RaidNaxxTriggerContext::heigan_fast_dance;
        creators["heigan slow dance platform"] = &RaidNaxxTriggerContext::heigan_slow_dance_platform;
        creators["heigan slow dance ranged"] = &RaidNaxxTriggerContext::heigan_slow_dance_ranged;

        creators["thaddius phase pet"] = &RaidNaxxTriggerContext::thaddius_phase_pet;
        creators["thaddius phase pet lose aggro"] = &RaidNaxxTriggerContext::thaddius_phase_pet_lose_aggro;
        creators["thaddius phase transition"] = &RaidNaxxTriggerContext::thaddius_phase_transition;
        creators["thaddius phase thaddius"] = &RaidNaxxTriggerContext::thaddius_phase_thaddius;

        creators["razuvious tank"] = &RaidNaxxTriggerContext::razuvious_tank;
        creators["razuvious nontank"] = &RaidNaxxTriggerContext::razuvious_nontank;

        creators["four horsemen attractors"] = &RaidNaxxTriggerContext::four_horsemen_attractors;
        creators["four horsemen except attractors"] = &RaidNaxxTriggerContext::four_horsemen_except_attractors;
        creators["four horsemen void zone"] = &RaidNaxxTriggerContext::four_horsemen_void_zone;
        creators["four horsemen healer high mark"] = &RaidNaxxTriggerContext::four_horsemen_healer_high_mark;
        creators["four horsemen opening defensive"] = &RaidNaxxTriggerContext::four_horsemen_opening_defensive;
        creators["four horsemen back phase"] = &RaidNaxxTriggerContext::four_horsemen_back_phase;

        creators["sapphiron ground"] = &RaidNaxxTriggerContext::sapphiron_ground;
        creators["sapphiron flight"] = &RaidNaxxTriggerContext::sapphiron_flight;
        creators["sapphiron frost resistance trigger"] = &RaidNaxxTriggerContext::sapphiron_frost_resistance_trigger;

        creators["kel'thuzad"] = &RaidNaxxTriggerContext::kelthuzad;

        creators["anub'rekhan"] = &RaidNaxxTriggerContext::anubrekhan;
        creators["faerlina"] = &RaidNaxxTriggerContext::faerlina;
        creators["maexxna"] = &RaidNaxxTriggerContext::maexxna;
        creators["maexxna web wrap"] = &RaidNaxxTriggerContext::maexxna_web_wrap;
        creators["maexxna pre web spray hand of sacrifice"] = &RaidNaxxTriggerContext::maexxna_pre_web_spray_hand_of_sacrifice;
        creators["maexxna pre web spray guardian spirit"] = &RaidNaxxTriggerContext::maexxna_pre_web_spray_guardian_spirit;
        creators["maexxna pre web spray tank defensive"] = &RaidNaxxTriggerContext::maexxna_pre_web_spray_tank_defensive;

        creators["gluth"] = &RaidNaxxTriggerContext::gluth;
        creators["gluth main tank mortal wound"] = &RaidNaxxTriggerContext::gluth_main_tank_mortal_wound;

        creators["loatheb"] = &RaidNaxxTriggerContext::loatheb;

        creators["noth add tank"] = &RaidNaxxTriggerContext::noth_add_tank;
    }

private:
    static Trigger* mutating_injection_melee(PlayerbotAI* botAI) { return new MutatingInjectionMeleeTrigger(botAI); }
    static Trigger* mutating_injection_ranged(PlayerbotAI* botAI) { return new MutatingInjectionRangedTrigger(botAI); }
    static Trigger* mutating_injection_removed(PlayerbotAI* botAI) { return new MutatingInjectionRemovedTrigger(botAI); }
    static Trigger* grobbulus_cloud(PlayerbotAI* botAI) { return new GrobbulusCloudTrigger(botAI); }
    static Trigger* heigan_fast_dance(PlayerbotAI* botAI) { return new HeiganFastDanceTrigger(botAI); }
    static Trigger* heigan_slow_dance_platform(PlayerbotAI* botAI) { return new HeiganSlowDancePlatformTrigger(botAI); }
    static Trigger* heigan_slow_dance_ranged(PlayerbotAI* botAI) { return new HeiganSlowDanceRangedTrigger(botAI); }
    static Trigger* thaddius_phase_pet(PlayerbotAI* botAI) { return new ThaddiusPhasePetTrigger(botAI); }
    static Trigger* thaddius_phase_pet_lose_aggro(PlayerbotAI* botAI) { return new ThaddiusPhasePetLoseAggroTrigger(botAI); }
    static Trigger* thaddius_phase_transition(PlayerbotAI* botAI) { return new ThaddiusPhaseTransitionTrigger(botAI); }
    static Trigger* thaddius_phase_thaddius(PlayerbotAI* botAI) { return new ThaddiusPhaseThaddiusTrigger(botAI); }
    static Trigger* razuvious_tank(PlayerbotAI* botAI) { return new RazuviousTankTrigger(botAI); }
    static Trigger* razuvious_nontank(PlayerbotAI* botAI) { return new RazuviousNontankTrigger(botAI); }
    static Trigger* four_horsemen_attractors(PlayerbotAI* botAI) { return new FourHorsemenAttractorsTrigger(botAI); }
    static Trigger* four_horsemen_except_attractors(PlayerbotAI* botAI) { return new FourHorsemenExceptAttractorsTrigger(botAI); }
    static Trigger* four_horsemen_void_zone(PlayerbotAI* botAI) { return new FourHorsemenVoidZoneTrigger(botAI); }
    static Trigger* four_horsemen_healer_high_mark(PlayerbotAI* botAI) { return new FourHorsemenHealerHighMarkTrigger(botAI); }
    static Trigger* four_horsemen_opening_defensive(PlayerbotAI* botAI) { return new FourHorsemenOpeningDefensiveTrigger(botAI); }
    static Trigger* four_horsemen_back_phase(PlayerbotAI* botAI) { return new FourHorsemenBackPhaseTrigger(botAI); }
    static Trigger* sapphiron_ground(PlayerbotAI* botAI) { return new SapphironGroundTrigger(botAI); }
    static Trigger* sapphiron_flight(PlayerbotAI* botAI) { return new SapphironFlightTrigger(botAI); }
    static Trigger* sapphiron_frost_resistance_trigger(PlayerbotAI* botAI) { return new BossFrostResistanceTrigger(botAI, "sapphiron"); }
    static Trigger* kelthuzad(PlayerbotAI* botAI) { return new KelthuzadTrigger(botAI); }
    static Trigger* anubrekhan(PlayerbotAI* botAI) { return new AnubrekhanTrigger(botAI); }
    static Trigger* faerlina(PlayerbotAI* botAI) { return new FaerlinaTrigger(botAI); }
    static Trigger* maexxna(PlayerbotAI* botAI) { return new MaexxnaTrigger(botAI); }
    static Trigger* maexxna_web_wrap(PlayerbotAI* botAI) { return new MaexxnaWebWrapTrigger(botAI); }
    static Trigger* maexxna_pre_web_spray_hand_of_sacrifice(PlayerbotAI* botAI) { return new MaexxnaPreWebSprayHandOfSacrificeTrigger(botAI); }
    static Trigger* maexxna_pre_web_spray_guardian_spirit(PlayerbotAI* botAI) { return new MaexxnaPreWebSprayGuardianSpiritTrigger(botAI); }
    static Trigger* maexxna_pre_web_spray_tank_defensive(PlayerbotAI* botAI) { return new MaexxnaPreWebSprayTankDefensiveTrigger(botAI); }
    static Trigger* gluth(PlayerbotAI* botAI) { return new GluthTrigger(botAI); }
    static Trigger* gluth_main_tank_mortal_wound(PlayerbotAI* botAI) { return new GluthMainTankMortalWoundTrigger(botAI); }
    static Trigger* loatheb(PlayerbotAI* botAI) { return new LoathebTrigger(botAI); }
    static Trigger* noth_add_tank(PlayerbotAI* botAI) { return new NothAddTankTrigger(botAI); }
};

#endif
