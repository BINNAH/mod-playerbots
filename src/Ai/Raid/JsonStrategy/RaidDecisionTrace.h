/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RAID_DECISION_TRACE_H
#define PLAYERBOTS_RAID_DECISION_TRACE_H

#include <atomic>
#include <string_view>

class Player;
class Unit;

// Synchronous, non-owning observations. Never resolve an AI value or run a predicate here.
namespace RaidTrace
{
using Text = std::string_view;
using Sink = void (*)(Player*, Text, Text, Text, Unit*, int, int, int);
inline std::atomic<Sink> Observer{nullptr};

struct Frame
{
    explicit Frame(Player* player) : Bot(player), Previous(Current), Callback(Observer.load())
    {
        Current = this;
        Emit("tick");
    }

    ~Frame() { Current = Previous; }
    Frame(Frame const&) = delete;
    Frame& operator=(Frame const&) = delete;

    static void Emit(Text kind, Text key = {}, Text detail = {}, Unit* target = nullptr, int a = 0, int b = 0,
                     int c = 0)
    {
        if (Current && Current->Callback)
            Current->Callback(Current->Bot, kind, key, detail, target, a, b, c);
    }

    Player* Bot;
    Frame* Previous;
    Sink Callback;
    Text Source;
    inline static thread_local Frame* Current = nullptr;
};

inline bool Active() { return Frame::Current && Frame::Current->Callback; }

inline void Note(Text kind, Text key = {}, Text detail = {}, Unit* target = nullptr, int a = 0, int b = 0, int c = 0)
{
    Frame::Emit(kind, key, detail, target, a, b, c);
}

// A source is valid only while the corresponding push runs.
struct Source
{
    explicit Source(Text name) : Previous(Frame::Current ? Frame::Current->Source : Text{})
    {
        if (Frame::Current)
            Frame::Current->Source = name;
    }

    ~Source()
    {
        if (Frame::Current)
            Frame::Current->Source = Previous;
    }

    Text Previous;
};
}

#endif
