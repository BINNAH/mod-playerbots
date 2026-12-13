/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RAID_TACTICS_H
#define PLAYERBOTS_RAID_TACTICS_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

#include "json.hpp"

// Compile once, before the regular loader resolves names and applies boss scope.
// No encounter identifiers, filesystem reads or additional work on the AI tick.
namespace RaidTactics
{
using Json = nlohmann::json;

inline void Check(bool valid, std::string const& message)
{
    if (!valid)
        throw std::invalid_argument(message);
}

inline void Fields(Json const& node, std::initializer_list<std::string_view> allowed)
{
    Check(node.is_object(), "expected an object");
    for (auto it = node.begin(); it != node.end(); ++it)
        Check(it.key() == "_comment" || std::find(allowed.begin(), allowed.end(), it.key()) != allowed.end(),
              "unexpected field " + it.key());
}

inline std::string Text(Json const& node)
{
    std::string text = node.get<std::string>();
    Check(text.find_first_not_of(" \t") != std::string::npos && text.find_first_of("|\x1f\r\n") == std::string::npos,
          "empty name or reserved delimiter");
    return text;
}

inline Json const& List(Json const& node, std::size_t minimum = 1)
{
    Check(node.is_array() && node.size() >= minimum && node.size() <= 128, "invalid or empty list");
    return node;
}

inline void Names(Json const& node, std::size_t minimum = 1)
{
    std::set<std::string> seen;
    for (auto const& item : List(node, minimum))
    {
        std::string name = Text(item);
        Check(name.find(',') == std::string::npos && seen.insert(name).second, "duplicate or invalid name");
    }
}

inline float Number(Json const& value, float low, float high)
{
    float n = value.get<float>();
    Check(value.is_number() && n >= low && n <= high, "number out of bounds");
    return n;
}

inline int Integer(Json const& value, int low = 1, int high = 3600000)
{
    Check(value.is_number_integer() && value >= low && value <= high, "integer out of bounds");
    return value.get<int>();
}

inline void Point(Json const& p)
{
    Check(p.is_array() && p.size() == 2, "expected an [x, y] point");
    for (auto const& coordinate : p)
        Number(coordinate, -50000, 50000);
}

inline Json Action(std::string const& name, Json const& params, float priority)
{
    return {{"shape", name}, {"params", params}, {"priority", priority}};
}

inline Json Rule(Json const& trigger, Json const& actions)
{
    return {{"trigger", trigger}, {"actions", actions.is_array() ? actions : Json::array({actions})}};
}

inline void SelectGroup(Json& trigger, Json const& group)
{
    for (auto field : {"role", "class", "split"})
        if (group.contains(field))
            trigger[field] = Text(group.at(field));
    Check(trigger.contains("role"), "group needs role");
    if (trigger.contains("split"))
    {
        Check(trigger["shape"] == "manual_engage" || trigger["shape"] == "encounter_active", "unsupported split");
        auto split = Text(trigger["split"]);
        auto slash = split.find('/');
        Check(slash != std::string::npos && slash && slash + 1 < split.size() && split.size() <= 5 &&
                  split.find_first_not_of("0123456789/") == std::string::npos &&
                  split.find('/', slash + 1) == std::string::npos,
              "expected split i/n");
        int i = std::stoi(split.substr(0, slash));
        int n = std::stoi(split.substr(slash + 1));
        Check(i >= 1 && i <= n && n <= 40, "invalid split");
    }
    Check(!(trigger["shape"] == "manual_engage" && trigger.contains("class")), "manual_engage ignores class");
}

inline void Synchronize(Json const& t, Json& rules, Json& vetoes)
{
    Fields(t, {"tactic", "targets", "below", "margin", "range", "pull_range", "separate", "stations", "z"});
    auto const& targets = t.at("targets");
    Names(targets, 2);
    Json alive = {{"shape", "is_alive"}, {"targets", targets}};
    Json assigned = alive;
    Check(t.contains("stations") == t.contains("z"), "paired stations and z go together");
    if (t.contains("stations"))
    {
        auto const& points = t.at("stations");
        Check(targets.size() == 2 && points.is_array() && points.size() == 2 && points[0] != points[1],
              "need two distinct stations in target order");
        for (auto const& point : points)
            Point(point);

        float const z = Number(t.at("z"), -50000, 50000);
        float const reach = Number(t.value("pull_range", 90.0f), 1, 100);
        for (int side = 0; side < 2; ++side)
        {
            auto const& at = points[side];
            auto const& peer = points[1 - side];
            for (std::string role : {side ? "offtank" : "maintank", "healer", "dps"})
            {
                Json gate = {{"shape", "manual_engage"}, {"role", role}, {"add", targets[side]}, {"range", reach}};
                Json post = {{"x", at[0]}, {"y", at[1]}, {"z", z}, {"radius", 5}, {"defend", true}};
                bool const tank = role == "maintank" || role == "offtank";
                if (tank)
                {
                    post["handoff"] = {peer[0], peer[1], z};
                    post["local_tank"] = true;
                }
                else
                    gate["split"] = side ? "2/2" : "1/2";

                // Opening pickup must get a chance before the station consumes the movement decision.
                rules.push_back(Rule(gate, Action("stack_point", post, tank ? 6.0f : 10.0f)));
            }
        }
    }

    if (t.contains("pull_range"))
    {
        float reach = Number(t.at("pull_range"), 1, 100);
        Json actions = Json::array();
        for (auto const& target : targets)
            actions.push_back(Action(
                "snare_area",
                {{"add", target},
                 {"target", "nearest"},
                 {"range", reach},
                 {"spells", {"icy touch", "dark command", "hand of reckoning", "taunt", "growl", "avenger's shield"}},
                 {"min_hp_pct", 98}},
                7));
        assigned["role"] = "tank";
        rules.push_back(Rule(assigned, actions));
    }
    assigned["role"] = "!healer";
    rules.push_back(Rule(assigned, {Action("attack",
                                           {{"targets", targets},
                                            {"detect", "nearest"},
                                            {"select", "nearest"},
                                            {"sticky", false},
                                            {"boss", ""},
                                            {"max_range", Number(t.at("range"), 1, 150)}},
                                           4)}));
    Json veto = {"dps assist", "tank assist"};
    if (t.value("separate", false))
    {
        veto.push_back("reach party member to heal");
        veto.push_back("reach party member to battle rez");
    }
    vetoes.push_back(Rule(alive, veto));
    vetoes.push_back(Rule({{"shape", "target_hp_ahead"},
                           {"others", targets},
                           {"members_only", true},
                           {"below", Number(t.at("below"), 1, 100)},
                           {"margin", Number(t.at("margin"), 0.01f, 100)}},
                          {"@damage"}));
}

inline void KitePack(Json const& t, Json& rules)
{
    Fields(t, {"tactic", "add", "center", "radius", "clearance", "max_deviation", "range", "min_hp_pct", "posts",
               "clockwise"});
    auto add = Text(t.at("add"));
    auto const& center = t.at("center");
    Point(center);
    float radius = Number(t.at("radius"), 1, 100);
    float deviation = Number(t.at("max_deviation"), 0.01f, radius);
    Check(deviation < radius, "max_deviation must be smaller than radius");
    float range = Number(t.at("range"), 1, 150);
    float hp = Number(t.at("min_hp_pct"), 0, 100);
    Json packGate = {{"shape", "adds_near"}, {"add", add},   {"range", range},
                     {"count", 1},           {"of", "self"}, {"role", "offtank"}};
    std::string classes;
    std::set<std::string> unique;
    for (auto const& post : List(t.at("posts")))
    {
        Fields(post, {"class", "at"});
        auto klass = Text(post.at("class"));
        Check(klass == "paladin" || klass == "druid", "kite_pack supports paladin or druid posts");
        Check(unique.insert(klass).second, "duplicate kite class");
        if (!classes.empty())
            classes += ",";
        classes += klass;
    }
    packGate["class"] = classes;
    rules.push_back(Rule(packGate, {Action("orbit_point",
                                           {{"x", center[0]},
                                            {"y", center[1]},
                                            {"radius", radius},
                                            {"clockwise", t.value("clockwise", true)},
                                            {"kite", add},
                                            {"clearance", Number(t.at("clearance"), 0.01f, 100)},
                                            {"max_deviation", deviation}},
                                           6.4f)}));
    for (auto const& post : t.at("posts"))
    {
        auto const& at = post.at("at");
        Point(at);
        auto klass = Text(post.at("class"));
        bool paladin = klass == "paladin";
        Json tag = paladin ? Json{"Avenger's Shield", "Hand of Reckoning"} : Json{"Growl", "Faerie Fire (Feral)"};
        Json pickup = Json::array({Action(
            "snare_area",
            {{"spells", tag}, {"add", add}, {"min_hp_pct", hp}, {"target", paladin ? "leak" : "loose"}, {"range", 75}},
            6.7f)});
        if (paladin)
        {
            pickup.push_back(Action("snare_area",
                                    {{"spells", {"Consecration", "Holy Wrath", "Avenger's Shield"}},
                                     {"add", add},
                                     {"target", "self"},
                                     {"range", 14}},
                                    6.6f));
            tag.push_back("Consecration");
            tag.push_back("Holy Wrath");
        }
        packGate["class"] = klass;
        rules.push_back(Rule(packGate, pickup));
        rules.push_back(
            Rule({{"shape", "encounter_active"}, {"role", "offtank"}, {"class", klass}, {"detect", "nearest"}},
                 {Action("snare_area", {{"spells", tag}, {"add", add}, {"target", "nearest"}, {"range", 32}}, 5.5f),
                  Action("attack",
                         {{"targets", add},
                          {"boss", ""},
                          {"detect", "nearest"},
                          {"select", "nearest"},
                          {"sticky", false},
                          {"max_range", 30}},
                         4.5f),
                  Action("stack_point", {{"x", at[0]}, {"y", at[1]}, {"radius", 3.5f}, {"hold", true}}, 4)}));
    }
}

inline void Intercept(Json const& t, Json& rules)
{
    Fields(t, {"tactic", "add", "min_hp_pct", "posts", "priority", "post_priority", "radius"});
    auto add = Text(t.at("add"));
    float hp = Number(t.at("min_hp_pct"), 0, 100);
    float radius = Number(t.at("radius"), 0.1f, 50);
    std::set<std::pair<std::string, std::string>> assignments;
    for (auto const& post : List(t.at("posts")))
    {
        Fields(post, {"class", "split", "at", "spells", "range"});
        auto const& pos = post.at("at");
        Point(pos);
        Json gate = {{"shape", "encounter_active"}, {"role", "dps"}, {"detect", "nearest"}};
        SelectGroup(gate, post);
        auto klass = Text(post.at("class"));
        Check(assignments.emplace(klass, post.value("split", "")).second, "duplicate intercept assignment");
        Json spells;
        float reach = 0;
        if (klass == "hunter")
        {
            spells = {"Distracting Shot", "Arcane Shot", "Concussive Shot"};
            reach = 42;
        }
        else if (klass == "mage")
        {
            spells = {"Ice Lance", "Fire Blast"};
            reach = 31;
        }
        if (post.contains("spells"))
            spells = post.at("spells");
        Names(spells);
        if (post.contains("range"))
            reach = Number(post.at("range"), 1, 100);
        Check(reach > 0, "intercept class requires range and spells");
        rules.push_back(Rule(
            gate,
            {Action("snare_area",
                    {{"add", add}, {"target", "incoming"}, {"range", reach}, {"min_hp_pct", hp}, {"spells", spells}},
                    Number(t.at("priority"), 0, 100)),
             Action("stack_point", {{"x", pos[0]}, {"y", pos[1]}, {"radius", radius}, {"hold", false}},
                    Number(t.at("post_priority"), 0, 100))}));
    }
}

inline void Isolate(Json const& t, Json& rules, Json& vetoes)
{
    Fields(t, {"tactic", "aura", "groups", "priority"});
    auto aura = Text(t.at("aura"));
    float priority = Number(t.at("priority"), 0, 100);
    for (auto const& group : List(t.at("groups")))
    {
        Fields(group, {"role", "class", "at", "radius", "distance", "angle", "guard_melee"});
        Json gate = {{"shape", "encounter_active"}, {"self_aura", aura}, {"self_aura_present", true}};
        SelectGroup(gate, group);
        if (group.contains("at"))
        {
            Check(!group.contains("distance") && !group.contains("angle"), "choose one isolation destination");
            auto const& p = group.at("at");
            Point(p);
            rules.push_back(Rule(
                gate,
                {Action("stack_point",
                        {{"x", p[0]}, {"y", p[1]}, {"radius", Number(group.at("radius"), 0.1f, 50)}, {"hold", true}},
                        priority)}));
        }
        else
        {
            Check(!group.contains("radius"), "radius needs a fixed point");
            rules.push_back(Rule(gate, {Action("position_vs_boss",
                                               {{"anchor", "behind"},
                                                {"distance", Number(group.at("distance"), 1, 100)},
                                                {"angle_offset", Number(group.at("angle"), -6.29f, 6.29f)},
                                                {"only_if_closer", false}},
                                               priority)}));
        }
        if (group.value("guard_melee", false))
            vetoes.push_back(Rule(gate, {"reach melee", "melee", "charge", "intercept", "feral charge - cat",
                                         "dps assist", "tank assist"}));
    }
}

inline Json Route(Json const& t, Json const& stations)
{
    for (auto const& station : List(stations, 2))
        Point(station);
    return {{"zones", stations},
            {"z", Number(t.at("z"), -50000, 50000)},
            {"tolerance", Number(t.at("tolerance"), 0.1f, 50)}};
}

inline void Rotate(Json const& t, Json& rules)
{
    Fields(t, {"tactic", "stations", "z", "tolerance", "first_at", "interval", "priority", "groups", "after", "targets",
               "range"});
    Json route = Route(t, t.at("stations"));
    route["hold"] = false;
    route["interval"] = Integer(t.at("interval"));
    Json when = {{"shape", "manual_engage"}};
    if (t.contains("after"))
    {
        Names(t.at("after"));
        when = {{"shape", "add_alive"}, {"add", t.at("after")}, {"present", false}};
    }
    Check(t.contains("targets") == t.contains("range"), "supply both targets and range");
    for (auto const& group : List(t.at("groups")))
    {
        Fields(group, {"role", "class", "split", "intro", "loop", "start", "delay"});
        Json gate = when;
        SelectGroup(gate, group);
        Json params = route;
        params["first_at"] = Integer(t.at("first_at"), 0) + Integer(group.value("delay", Json(0)), 0);
        int count = static_cast<int>(t.at("stations").size());
        Json pattern = Json::array();
        if (group.contains("intro"))
        {
            for (auto const& idx : List(group.at("intro")))
                pattern.push_back(Integer(idx, 0, count - 1));
            params["repeat_from"] = pattern.size();
        }
        if (group.contains("loop"))
        {
            Check(!group.contains("start"), "choose loop or start");
            for (auto const& idx : List(group.at("loop")))
                pattern.push_back(Integer(idx, 0, count - 1));
        }
        else
        {
            int offset = Integer(group.value("start", Json(0)), 0, count - 1);
            for (int i = 0; i < count; ++i)
                pattern.push_back((offset + i) % count);
        }
        params["pattern"] = pattern;
        Json actions = Json::array({Action("timed_safe_zone", params, Number(t.at("priority"), 0, 100))});
        if (t.contains("targets"))
        {
            Names(t.at("targets"));
            actions.push_back(Action("attack",
                                     {{"targets", t.at("targets")},
                                      {"detect", "nearest"},
                                      {"select", "nearest"},
                                      {"sticky", false},
                                      {"boss", ""},
                                      {"max_range", Number(t.at("range"), 1, 150)}},
                                     4));
        }
        rules.push_back(Rule(gate, actions));
    }
}

inline void HazardRoute(Json const& t, Json& rules, Json& vetoes)
{
    Fields(t, {"tactic", "signal", "stations", "z", "tolerance", "reverse", "phases"});
    Json route = Route(t, t.at("stations"));
    int count = static_cast<int>(t.at("stations").size());
    Json path = Json::array();
    bool reverse = t.value("reverse", false);
    for (int i = 0; i < 2 * count - 2; ++i)
    {
        int index = i < count ? i : 2 * count - 2 - i;
        path.push_back(reverse ? count - 1 - index : index);
    }
    route["pattern"] = path;
    route["cast_while_moving"] = true;
    for (auto const& phase : List(t.at("phases")))
    {
        Fields(phase, {"present", "role", "first_at", "interval", "hold", "priority"});
        Json gate = {{"shape", "encounter_active"},
                     {"boss_aura", Text(t.at("signal"))},
                     {"aura_present", phase.at("present").get<bool>()},
                     {"include_cast", true}};
        SelectGroup(gate, phase);
        route["first_at"] = Integer(phase.at("first_at"), 0);
        route["interval"] = Integer(phase.at("interval"));
        bool hold = phase.at("hold").get<bool>();
        route["hold"] = hold;
        rules.push_back(Rule(gate, {Action("timed_safe_zone", route, Number(phase.at("priority"), 0, 100))}));
        Json conflicts = {"avoid aoe", "reach spell", "combat formation move", "flee"};
        if (hold)
            for (auto name : {"reach melee", "tank face", "charge", "intercept", "feral charge - cat",
                              "feral charge - bear", "shadowstep", "death grip"})
                conflicts.push_back(name);
        vetoes.push_back(Rule(gate, conflicts));
    }
}

inline void TakeCover(Json const& t, Json& rules)
{
    if (t.contains("spread"))
    {
        Fields(t, {"tactic", "signal", "window_ms", "cover_aura", "offset", "spread", "count", "priority"});
        int const window = Integer(t.at("window_ms"));
        Json gate = {{"shape", "boss_cast"}, {"spell", Text(t.at("signal"))}, {"window_ms", window}};
        Json params = {{"cover_aura", Text(t.at("cover_aura"))},
                       {"cover_offset", Number(t.at("offset"), 0.5f, 15)},
                       {"spread", Number(t.at("spread"), 1, 20)},
                       {"count", Integer(t.at("count"), 1, 40)},
                       {"interval", window}};
        rules.push_back(Rule(gate, {Action("timed_safe_zone", params, Number(t.at("priority"), 0, 100))}));
        return;
    }

    Fields(t, {"tactic", "signal", "window_ms", "move_at", "cover_aura", "offset", "fallback", "z", "priority",
               "tolerance", "groups"});
    int window = Integer(t.at("window_ms"));
    int delay = Integer(t.at("move_at"), 0, window - 1);
    for (auto const& group : List(t.at("groups")))
    {
        Fields(group, {"role", "class", "stage", "allow_casts"});
        Json gate = {{"shape", "boss_cast"}, {"spell", Text(t.at("signal"))}, {"window_ms", window}};
        SelectGroup(gate, group);
        Json params = Route(t, {group.at("stage"), t.at("fallback")});
        params["pattern"] = {0, 1};
        params["repeat_from"] = std::size_t{1};
        params["first_at"] = delay;
        params["interval"] = window;
        bool casts = group.value("allow_casts", false);
        params["hold"] = !casts;
        params["cast_while_moving"] = casts;
        // After staging, prefer the shadow of an observed ally. Keep a leader's
        // explicit fallback if the aura is absent, out of view or expires.
        if (t.contains("cover_aura"))
        {
            params["cover_aura"] = Text(t.at("cover_aura"));
            params["cover_offset"] = Number(t.at("offset"), 0.5f, 15);
        }
        else
            Check(!t.contains("offset"), "offset needs cover_aura");
        rules.push_back(Rule(gate, {Action("timed_safe_zone", params, Number(t.at("priority"), 0, 100))}));
    }
}

inline void FocusAdds(Json const& t, Json& rules, Json& vetoes)
{
    Fields(t, {"tactic", "after_aura", "role", "targets", "range", "priority", "replace", "single_target"});
    Names(t.at("targets"));
    Json gate = {{"shape", "encounter_active"},
                 {"detect", "nearest"},
                 {"role", Text(t.at("role"))},
                 {"boss_aura", Text(t.at("after_aura"))},
                 {"aura_present", false}};
    rules.push_back(Rule(
        gate,
        {Action("attack",
                {{"targets", t.at("targets")}, {"select", "nearest"}, {"max_range", Number(t.at("range"), 1, 150)}},
                Number(t.at("priority"), 0, 100))}));
    Json conflicts = {"dps assist", "tank assist"};
    if (t.contains("replace"))
    {
        Names(t.at("replace"));
        conflicts = t.at("replace");
    }
    if (t.value("single_target", false))
        for (auto name : {"blizzard", "volley", "seed of corruption", "seed of corruption on attacker", "rain of fire",
                          "flamestrike"})
            conflicts.push_back(name);
    vetoes.push_back(Rule(gate, conflicts));
}

inline void Triage(Json const& t, Json& rules)
{
    Fields(t, {"tactic", "hp_pct", "count", "priority"});
    Json gate = {{"shape", "raid_low_hp"},
                 {"hp_pct", Number(t.at("hp_pct"), 1, 100)},
                 {"count", Integer(t.at("count"), 1, 40)},
                 {"role", "healer"}};
    rules.push_back(Rule(
        gate, {Action("cast_on_unit",
                      {{"target", "lowest_raid"},
                       {"claim_slot", "raid_triage"},
                       {"claim_ttl_ms", 1200},
                       {"spells", {"wild growth", "circle of healing", "riptide", "prayer of mending", "holy shock"}}},
                      Number(t.at("priority"), 0, 100))}));
}

inline void ValidateRelay(Json const& params)
{
    Fields(params, {"targets", "stations", "stacks", "z"});
    auto const& names = params.at("targets");
    Names(names, 2);
    Check(names.size() == 2 || names.size() == 4, "expected one or two pairs");
    std::set<std::string> seen;
    for (auto const& token : names)
    {
        auto name = token.get<std::string>();
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        Check(seen.insert(name).second, "relay names must be distinct");
    }
    Integer(params.at("stacks"), 1, 99);
    bool const watch = names.size() == 4;
    Check(params.contains("stations") == watch && params.contains("z") == watch,
          "supply measured stations and z with watch");
    if (watch)
    {
        auto const& points = List(params.at("stations"), 2);
        Check(points.size() == 2 && points[0] != points[1], "need two distinct watch positions");
        for (auto const& point : points)
            Point(point);
        Number(params.at("z"), -50000, 50000);
    }
}

inline void Relay(Json const& t, Json& rules)
{
    Fields(t, {"tactic", "targets", "watch", "stations", "z", "stacks", "priority"});
    auto names = t.at("targets");
    Names(names, 2);
    Check(names.size() == 2, "expected two primary targets");
    if (t.contains("watch"))
    {
        auto const& watch = List(t.at("watch"), 2);
        Check(watch.size() == 2, "expected two watch targets");
        for (auto const& name : watch)
            names.push_back(name);
    }
    Json params = {{"targets", names}, {"stacks", t.at("stacks")}};
    for (auto key : {"stations", "z"})
        if (t.contains(key))
            params[key] = t.at(key);
    ValidateRelay(params);
    rules.push_back(Rule({{"shape", "manual_engage"}}, Action("relay", params, Number(t.at("priority"), 0, 100))));
}

inline void Expand(Json& document)
{
    if (!document.contains("rules") || !document.at("rules").is_array())
        return;
    auto const& source = document.at("rules");
    if (std::none_of(source.begin(), source.end(), [](Json const& r) { return r.contains("tactic"); }))
        return;
    Json rules = Json::array();
    Json vetoes = document.value("suppress", Json::array());
    Check(vetoes.is_array(), "suppress must be an array");
    bool hasRelay = false;
    for (std::size_t i = 0; i < source.size(); ++i)
    {
        Json const& t = source.at(i);
        if (!t.contains("tactic"))
        {
            rules.push_back(t);
            continue;
        }
        try
        {
            auto type = Text(t.at("tactic"));
            if (type == "synchronize")
                Synchronize(t, rules, vetoes);
            else if (type == "kite_pack")
                KitePack(t, rules);
            else if (type == "intercept")
                Intercept(t, rules);
            else if (type == "isolate")
                Isolate(t, rules, vetoes);
            else if (type == "relay")
            {
                Check(!hasRelay, "use a single relay per encounter");
                hasRelay = true;
                Relay(t, rules);
            }
            else if (type == "rotate")
                Rotate(t, rules);
            else if (type == "hazard_route")
                HazardRoute(t, rules, vetoes);
            else if (type == "take_cover")
                TakeCover(t, rules);
            else if (type == "focus_adds")
                FocusAdds(t, rules, vetoes);
            else if (type == "raid_triage")
                Triage(t, rules);
            else
                throw std::invalid_argument("unknown tactic " + type);
        }
        catch (std::exception const& e)
        {
            throw std::invalid_argument("rules[" + std::to_string(i) + "] " + e.what());
        }
    }
    document["rules"] = std::move(rules);
    document["suppress"] = std::move(vetoes);
}
}  // namespace RaidTactics

#endif
