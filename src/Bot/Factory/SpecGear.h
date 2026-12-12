#ifndef PLAYERBOTS_SPEC_GEAR_H
#define PLAYERBOTS_SPEC_GEAR_H

#include <string>

#include "Define.h"

class Item;
class Player;

namespace SpecGear
{
// One saved set per talent tree, with separate feral cat and bear sets.
struct Snapshot
{
    std::string Profile;
    std::string Items;
};

Snapshot Capture(Player* bot);
bool Switch(Player* bot, Snapshot const& previous);
bool Restore(Player* bot, Snapshot const& previous);
bool Reserved(Player* bot, Item const* item);
uint32 UpgradeBags(Player* bot);
}  // namespace SpecGear

#endif
