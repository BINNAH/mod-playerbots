#ifndef PLAYERBOTS_SPEC_GEAR_VALUE_H
#define PLAYERBOTS_SPEC_GEAR_VALUE_H

#include "Value.h"

// Each qualified value is a separate playerbots_db_store row. Even 19 full
// length item counters and the key fit the 255-character value column.
class SpecGearValue : public ManualSetValue<std::string>
{
public:
    explicit SpecGearValue(PlayerbotAI* ai) : ManualSetValue<std::string>(ai, "", "spec gear") {}
    void Reset() override {}  // Keep saved sets across strategy resets.
    std::string const Save() override { return value.empty() ? "?" : value; }
    bool Load(std::string const text) override
    {
        value = text;
        return true;
    }
};

#endif
