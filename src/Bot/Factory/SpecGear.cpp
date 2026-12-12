#include "SpecGear.h"

#include <array>
#include <sstream>

#include "AiFactory.h"
#include "AiObjectContext.h"
#include "Bag.h"
#include "Item.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"

namespace SpecGear
{
namespace
{
using Slots = std::array<uint32, EQUIPMENT_SLOT_END>;
constexpr uint32 largeBag = 23162;  // Foror's Crate of Endless Resist Gear Storage (36 slots)
constexpr uint32 starterCap = 175;

bool IsGear(uint8 slot) { return slot != EQUIPMENT_SLOT_TABARD && slot != EQUIPMENT_SLOT_BODY; }

std::string Profile(Player* bot)
{
    if (bot->getClass() == CLASS_DRUID && PlayerbotAI::IsTank(bot))
        return "bear";

    return std::to_string(AiFactory::GetPlayerSpecTab(bot));
}

Value<std::string>* Saved(Player* bot, std::string const& profile)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    return ai ? ai->GetAiObjectContext()->GetValue<std::string>("spec gear", profile) : nullptr;
}

std::string Equipped(Player* bot)
{
    std::ostringstream out;
    for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* item = IsGear(slot) ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot) : nullptr;
        if (slot)
            out << ' ';
        out << (item ? item->GetGUID().GetCounter() : 0);
    }
    return out.str();
}

bool Stow(Player* bot, uint8 slot)
{
    Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    if (!item)
        return true;

    ItemPosCountVec dest;
    if (bot->CanUnequipItem(item->GetPos(), false) != EQUIP_ERR_OK ||
        bot->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item) != EQUIP_ERR_OK || dest.empty())
        return false;

    bot->SwapItem(item->GetPos(), dest.front().pos);
    return !bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
}

bool Equip(Player* bot, std::string const& encoded)
{
    // Validate ownership and availability before moving anything. Never substitute
    // an item with the same entry but a different suffix, gem or enchant.
    Slots items{};
    std::istringstream in(encoded);
    for (uint32& counter : items)
    {
        if (!(in >> counter))
            return false;
        if (!counter)
            continue;
        Item* item = bot->GetItemByGuid(ObjectGuid(HighGuid::Item, counter));
        if (!item || item->IsInTrade() || (!item->IsEquipped() && !Player::IsInventoryPos(item->GetPos())))
            return false;
    }

    // Clear an unused off-hand before equipping a two-hander. Otherwise swap
    // directly from bags, even if the bag only has a few spare slots.
    if (!items[EQUIPMENT_SLOT_OFFHAND] && !Stow(bot, EQUIPMENT_SLOT_OFFHAND))
        return false;

    for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (!IsGear(slot))
            continue;
        if (!items[slot])
        {
            if (!Stow(bot, slot))
                return false;
            continue;
        }

        Item* item = bot->GetItemByGuid(ObjectGuid(HighGuid::Item, items[slot]));
        if (!item)
            return false;
        uint16 const dest = (INVENTORY_SLOT_BAG_0 << 8) | slot;
        if (item->GetPos() != dest)
            bot->SwapItem(item->GetPos(), dest);
        if (bot->GetItemByPos(dest) != item)
            return false;
    }
    return Equipped(bot) == encoded;
}

bool PrepareSet(Player* bot, std::string const& saved, Snapshot const& previous)
{
    bool const fresh = saved.empty();
    bool const tank = PlayerbotAI::IsTank(bot);
    if (!fresh && !Equip(bot, saved))
        return false;

    uint32 create = 0;
    if (fresh)
    {
        if (bot->GetFreeInventorySpace() < EQUIPMENT_SLOT_END - 2)
            return false;
        for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; ++slot)
            if (IsGear(slot))
                create |= 1u << slot;
    }

    // Repair under-armored starter tanks without rerolling the whole set.
    // Stow the old greens, and never replace progression upgrades.
    constexpr uint8 armorSlots[] = {EQUIPMENT_SLOT_HEAD,   EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_CHEST,
                                    EQUIPMENT_SLOT_WAIST,  EQUIPMENT_SLOT_LEGS,      EQUIPMENT_SLOT_FEET,
                                    EQUIPMENT_SLOT_WRISTS, EQUIPMENT_SLOT_HANDS};
    if (!fresh && tank)
        for (uint8 slot : armorSlots)
        {
            Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!item || (item->GetTemplate()->Quality == ITEM_QUALITY_UNCOMMON &&
                          item->GetTemplate()->ItemLevel <= starterCap &&
                          item->GetTemplate()->SubClass != PlayerbotFactory::GetPreferredArmorType(bot->getClass())))
                create |= 1u << slot;
        }

    if (create)
    {
        for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; ++slot)
            if ((create & (1u << slot)) && !Stow(bot, slot))
                return false;

        uint32 const cap = PlayerbotFactory::CalcMixedGearScore(starterCap, ITEM_QUALITY_UNCOMMON);
        PlayerbotFactory factory(bot, bot->GetLevel(), ITEM_QUALITY_UNCOMMON, cap);
        factory.InitEquipment(false, false, create);
        if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND))
            return false;
        for (uint8 slot : armorSlots)
            if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                return false;
        if (tank && (bot->getClass() == CLASS_PALADIN || bot->getClass() == CLASS_WARRIOR))
        {
            Item const* shield = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
            if (!shield || shield->GetTemplate()->InventoryType != INVTYPE_SHIELD)
                return false;
        }
        factory.ApplyEnchantAndGemsNew(false, create);
    }

    // Some classes have no equippable green relic in the factory cache.
    // A shared relic keeps its exact item identity in both profiles.
    if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED))
    {
        std::istringstream in(previous.Items);
        uint32 counter = 0;
        for (uint8 slot = 0; slot <= EQUIPMENT_SLOT_RANGED; ++slot)
            in >> counter;
        if (Item* item = bot->GetItemByGuid(ObjectGuid(HighGuid::Item, counter)))
            if (item->GetTemplate()->InventoryType == INVTYPE_RELIC && Player::IsInventoryPos(item->GetPos()))
                bot->SwapItem(item->GetPos(), (INVENTORY_SLOT_BAG_0 << 8) | EQUIPMENT_SLOT_RANGED);
    }
    return true;
}
}  // namespace

Snapshot Capture(Player* bot)
{
    if (!bot || bot->GetLevel() != 80 || IsRealPlayer(bot) || IsSelfBot(bot) || bot->IsInCombat() || !bot->IsAlive())
        return {};

    return {Profile(bot), Equipped(bot)};
}

bool Restore(Player* bot, Snapshot const& previous)
{
    if (previous.Items.empty())
        return true;

    if (!Equip(bot, previous.Items))
    {
        LOG_ERROR("playerbots", "Spec gear: failed to restore original items for {}", bot->GetName());
        return false;
    }
    return true;
}

bool Switch(Player* bot, Snapshot const& previous)
{
    if (previous.Items.empty())
        return true;

    std::string const next = Profile(bot);
    if (next == previous.Profile)
        return true;

    auto* original = Saved(bot, previous.Profile);
    auto* target = Saved(bot, next);
    if (!original || !target)
        return false;

    original->Set(previous.Items);
    bool const first = target->Get().empty();
    if (!PrepareSet(bot, target->Get(), previous))
    {
        LOG_ERROR("playerbots", "Spec gear: {} could not {} set {}. Check bag space and saved items.", bot->GetName(),
                  first ? "create" : "equip", next);
        Restore(bot, previous);
        return false;
    }

    target->Set(Equipped(bot));
    LOG_INFO("server.loading", "[SpecGear] {} {} -> {} ({}, HP {}, armor {})", bot->GetName(), previous.Profile, next,
             first ? "new greens" : "reused", bot->GetMaxHealth(), bot->GetArmor());
    return true;
}

bool Reserved(Player* bot, Item const* item)
{
    if (!item || !item->GetTemplate() || item->GetTemplate()->InventoryType == INVTYPE_NON_EQUIP)
        return false;
    for (char const* key : {"0", "1", "2", "bear"})
    {
        auto* saved = Saved(bot, key);
        if (!saved || saved->RefGet().empty())
            continue;
        std::istringstream in(saved->RefGet());
        uint32 counter;
        while (in >> counter)
            if (counter == item->GetGUID().GetCounter())
                return true;
    }
    return false;
}

uint32 UpgradeBags(Player* bot)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(largeBag);
    if (!bot || !proto || bot->IsInCombat() || !bot->IsAlive() || bot->GetTradeData())
        return 0;

    uint32 changed = 0;
    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
    {
        Bag* old = bot->GetBagByPos(slot);
        if (old && (old->GetBagSize() >= proto->ContainerSlots || old->GetTemplate()->Class != ITEM_CLASS_CONTAINER ||
                    old->GetTemplate()->SubClass != ITEM_SUBCLASS_CONTAINER))
            continue;

        // Stage the empty bag outside the one being replaced. SwapItem transfers
        // the contents and puts the old bag back in the staging slot.
        ItemPosCountVec dest;
        for (uint8 bag :
             {uint8(INVENTORY_SLOT_BAG_0), uint8(INVENTORY_SLOT_BAG_START), uint8(INVENTORY_SLOT_BAG_START + 1),
              uint8(INVENTORY_SLOT_BAG_START + 2), uint8(INVENTORY_SLOT_BAG_START + 3)})
        {
            if (bag == slot)
                continue;
            dest.clear();
            if (bot->CanStoreNewItem(bag, NULL_SLOT, dest, largeBag, 1) == EQUIP_ERR_OK && !dest.empty() &&
                (dest.front().pos >> 8) != slot)
                break;
            dest.clear();
        }
        if (dest.empty())
            continue;

        Item* replacement = bot->StoreNewItem(dest, largeBag, true);
        if (!replacement)
            continue;
        bot->SwapItem(replacement->GetPos(), (INVENTORY_SLOT_BAG_0 << 8) | slot);
        if (bot->GetBagByPos(slot) == replacement)
            ++changed;
        else
            LOG_ERROR("playerbots", "Spec gear: {} could not equip new bag in slot {}", bot->GetName(), slot);
    }
    return changed;
}
}  // namespace SpecGear
