/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_AURANAMEINDEX_H
#define PLAYERBOTS_AURANAMEINDEX_H

#include <string>
#include <vector>

#include "SpellAuraDefines.h"

struct AuraNameIndex
{
    static AuraNameIndex const& Find(std::wstring const& lowerName);

    std::vector<uint32> SpellIds;
    std::vector<AuraType> Types;
};

#endif
