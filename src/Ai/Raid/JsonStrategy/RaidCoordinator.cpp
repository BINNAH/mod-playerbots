#include "RaidCoordinator.h"

#include "Chat.h"
#include "Group.h"
#include "JsonStrategyLoader.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Playerbots.h"
#include "RaidDecisionTrace.h"
#include "RaidRoute.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "Unit.h"
#include "WorldPacket.h"

#include <algorithm>
#include <cctype>

namespace
{
    std::string ToLowerCopy(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    bool GroupHasHumanPlayer(Group* group)
    {
        if (!group)
            return false;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (member && !GET_PLAYERBOT_AI(member))
                return true;
        }
        return false;
    }
}

void RaidCoordinator::Reset(uint32 pullEpoch)
{
    _handoffTtl = 0;
    _pullEpoch = pullEpoch;
    _bossGuid.Clear();
    _bossName.clear();
    _bossHpPct = 100.0f;
    _encounterStartMs = 0;
    _lastBossSeenMs = 0;
    _lastCastScanMs = 0;
    _activeCastSpellId = 0;
    _activeCastStartMs = 0;
    _lastCastMs.clear();
    _spreadSlots.clear();
    _preCastClocks.clear();
    _cdChannels.clear();
    _slots.clear();
    _calloutLastMs.clear();
    _events.clear();
    _actionOutcomes.clear();
}

void RaidCoordinator::RecordHandoff(ObjectGuid enemy, ObjectGuid holder, ObjectGuid owner, std::string const& aura,
                                    uint32 ttl)
{
    _handoffEnemy = enemy;
    _handoffHolder = holder;
    _handoffOwner = owner;
    _handoffAura = aura;
    _handoffStart = getMSTime();
    _handoffTtl = std::min(ttl, 30000u);
}

bool RaidCoordinator::ProtectsVictim(PlayerbotAI* ai, Unit* enemy) const
{
    if (!_handoffTtl || !enemy || enemy->GetGUID() != _handoffEnemy || getMSTime() - _handoffStart >= _handoffTtl ||
        _pullEpoch != RaidJsonMode::instance().PullEpoch())
        return false;

    Unit* holder = enemy->GetVictim();
    return holder && holder->IsAlive() && holder->GetGUID() == _handoffHolder &&
           holder->GetCharmerGUID() == _handoffOwner && ai->HasAura(_handoffAura, holder);
}

void RaidCoordinator::RecordActionOutcome(std::string const& actionKey, std::string const& outcome)
{
    if (!RaidJsonMode::instance().IsTelemetryEnabled())
        return;
    RaidTrace::Note("outcome", actionKey, outcome);
    ++_actionOutcomes[actionKey][outcome];
}

uint32 RaidCoordinator::ElapsedMs() const
{
    if (_encounterStartMs == 0)
        return 0;
    uint32 now = getMSTime();
    return (now >= _encounterStartMs) ? (now - _encounterStartMs) : 0;
}

void RaidCoordinator::PushEvent(std::string const& type, std::string const& key,
                                std::string const& botName, std::string const& detail)
{
    if (!RaidJsonMode::instance().IsTelemetryEnabled())
        return;
    if (RaidTrace::Active())
        RaidTrace::Note(type, key, detail, nullptr, ElapsedMs(), _pullEpoch, _encounterStartMs != 0);

    if (_events.size() >= 256)
        return;

    RaidCoordinatorEvent ev;
    ev.tSec = float(ElapsedMs()) / 1000.0f;
    ev.type = type;
    ev.key = key;
    ev.botName = botName;
    ev.detail = detail;
    _events.push_back(std::move(ev));
}

void RaidCoordinator::ObserveBoss(Unit* boss, std::string const& bossNameLower, uint32 pullEpoch)
{
    if (!boss || !boss->IsAlive())
        return;

    uint32 now = getMSTime();

    // Detect fresh pull, boss switch, or long idle gap (>10s since last seen -> wipe/reset)
    bool epochChanged = (pullEpoch != _pullEpoch);
    bool bossChanged = (_bossGuid && _bossGuid != boss->GetGUID());
    bool staleGap = (_lastBossSeenMs != 0 && now > _lastBossSeenMs && (now - _lastBossSeenMs) > 10000);
    if (epochChanged || bossChanged || staleGap)
    {
        RaidTrace::Note("reset", bossNameLower,
                        epochChanged  ? "epoch"
                        : bossChanged ? "boss"
                                      : "gap",
                        boss, ElapsedMs(), pullEpoch, _pullEpoch);
        Reset(pullEpoch);
    }

    _pullEpoch = pullEpoch;
    _bossGuid = boss->GetGUID();
    if (!bossNameLower.empty())
        _bossName = bossNameLower;
    _bossHpPct = boss->GetHealthPct();
    _lastBossSeenMs = now;

    if (_encounterStartMs == 0 && boss->IsInCombat())
    {
        _encounterStartMs = now;
        RaidTrace::Note("clock", bossNameLower, {}, boss, 0, pullEpoch);
    }

    // Throttle spell-cast scan across all 25 bots to once per 100ms
    if (_lastCastScanMs != 0 && now >= _lastCastScanMs && (now - _lastCastScanMs) < 100)
        return;
    _lastCastScanMs = now;

    Spell* curSpell = boss->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!curSpell)
        curSpell = boss->GetCurrentSpell(CURRENT_CHANNELED_SPELL);

    if (curSpell && curSpell->GetSpellInfo())
    {
        SpellInfo const* info = curSpell->GetSpellInfo();
        uint32 sid = info->Id;
        // Record rising edge of a new cast (or repeated same spell after >1.5s)
        if (sid != _activeCastSpellId || (now - _activeCastStartMs) > 1500)
        {
            _activeCastSpellId = sid;
            _activeCastStartMs = now;
            std::string idKey = std::to_string(sid);
            _lastCastMs[idKey] = now;
            std::string nameKey = ToLowerCopy(std::string(info->SpellName[0]));
            if (!nameKey.empty())
                _lastCastMs[nameKey] = now;

            PushEvent("cast", nameKey.empty() ? idKey : nameKey, _bossName, idKey);
        }
    }
    else
    {
        _activeCastSpellId = 0;
    }
}

void RaidCoordinator::RecordSpellObserved(std::string const& spellKeyLower, uint32 nowMs)
{
    if (spellKeyLower.empty())
        return;
    _lastCastMs[spellKeyLower] = nowMs;
}

bool RaidCoordinator::IsInPreCastWindow(std::string const& clockKey,
                                        uint32 firstAtMs, uint32 intervalMs,
                                        uint32 leadMs, uint32 tailMs,
                                        bool anchorObservedNow)
{
    if (intervalMs == 0)
        return false;

    uint32 now = getMSTime();
    if (_encounterStartMs == 0)
        _encounterStartMs = now;

    PreCastClock& clk = _preCastClocks[clockKey];
    if (!clk.initialized)
    {
        clk.nextCastMs = _encounterStartMs + firstAtMs;
        clk.lastAnchorMs = 0;
        clk.initialized = true;
    }

    // Re-anchor ONLY on the rising edge of an observed cast/aura (i.e. not seen
    // by any bot for > debounceMs). Continuously updating `lastAnchorSeenMs`
    // while active ensures long-duration auras (e.g. 30s Widow's Embrace or 20s
    // Locust Swarm) anchor ONCE on onset instead of drifting forward every 5s.
    uint32 debounceMs = std::min<uint32>(intervalMs / 2, 5000u);
    if (anchorObservedNow)
    {
        bool risingEdge = (clk.lastAnchorSeenMs == 0) ||
                          (now >= clk.lastAnchorSeenMs && (now - clk.lastAnchorSeenMs) > debounceMs);
        if (risingEdge)
        {
            clk.nextCastMs = now + intervalMs;
            clk.lastAnchorMs = now;
            RecordSpellObserved(clockKey, now);
        }
        clk.lastAnchorSeenMs = now;
    }

    // Advance missed cycle if anchor was never observed (e.g. boss delayed or pure clock)
    while (now > clk.nextCastMs + tailMs)
        clk.nextCastMs += intervalMs;

    return (now + leadMs >= clk.nextCastMs) && (now <= clk.nextCastMs + tailMs);
}

bool RaidCoordinator::SpreadSlot(Player* bot, float spacing, uint32 window, float& x, float& y)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    uint32 const now = getMSTime();
    if (_spreadSlots.empty() || spacing != _spreadSpacing || now - _spreadSeen > window)
    {
        _spreadSlots.clear();
        _spreadSpacing = spacing;
        std::vector<RaidRoute::Slot> slots;
        std::vector<ObjectGuid> members;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsAlive() || !bot->IsInMap(member) || !bot->IsWithinDistInMap(member, 100.0f))
                continue;

            slots.push_back({members.size(), member->GetPositionX(), member->GetPositionY()});
            members.push_back(member->GetGUID());
        }
        RaidRoute::Spread(slots, spacing);
        for (auto const& slot : slots)
            _spreadSlots.emplace(members[slot.Index], std::make_pair(slot.X, slot.Y));
    }

    _spreadSeen = now;
    auto const it = _spreadSlots.find(bot->GetGUID());
    if (it == _spreadSlots.end())
        return false;

    x = it->second.first;
    y = it->second.second;
    return true;
}

bool RaidCoordinator::WasSpellCastRecently(std::string const& spellKeyLower, uint32 windowMs) const
{
    auto it = _lastCastMs.find(spellKeyLower);
    if (it == _lastCastMs.end())
        return false;
    uint32 now = getMSTime();
    return now >= it->second && (now - it->second) <= windowMs;
}

bool RaidCoordinator::IsCooldownChannelAvailable(std::string const& channel, ObjectGuid botGuid, uint32 minGapMs) const
{
    auto it = _cdChannels.find(channel);
    if (it == _cdChannels.end())
        return true;

    CooldownChannel const& ch = it->second;
    uint32 now = getMSTime();

    // If another bot's cooldown is still actively covering this channel, wait.
    if (ch.activeHolder && ch.activeHolder != botGuid && now < ch.activeUntilMs)
    {
        // Auto-release if the active holder died
        Player* holder = ObjectAccessor::FindConnectedPlayer(ch.activeHolder);
        if (holder && holder->IsAlive())
            return false;
    }

    // Enforce spacing gap between consecutive grants on this channel
    if (ch.lastGrantedMs != 0 && minGapMs > 0 && now >= ch.lastGrantedMs && (now - ch.lastGrantedMs) < minGapMs)
        return false;

    return true;
}

bool RaidCoordinator::TryClaimCooldown(std::string const& channel, ObjectGuid botGuid,
                                       uint32 durationMs, uint32 minGapMs,
                                       std::string const& botName, std::string const& spellName,
                                       bool recordEvent)
{
    if (!IsCooldownChannelAvailable(channel, botGuid, minGapMs))
    {
        RaidTrace::Note("busy", channel, spellName);
        return false;
    }

    RaidTrace::Note("grant", channel, spellName, nullptr, durationMs, minGapMs);

    uint32 now = getMSTime();
    CooldownChannel& ch = _cdChannels[channel];
    ch.activeHolder = botGuid;
    ch.activeUntilMs = now + durationMs;
    ch.lastGrantedMs = now;
    ch.lastUsedByBot[botGuid.GetRawValue()] = now;

    if (recordEvent)
        PushEvent("cd", channel, botName, spellName);
    return true;
}

void RaidCoordinator::RecordCooldownSuccess(std::string const& channel, std::string const& botName,
                                            std::string const& spellName)
{
    PushEvent("cd", channel, botName, spellName);
}

void RaidCoordinator::ReleaseCooldown(std::string const& channel, ObjectGuid botGuid)
{
    auto it = _cdChannels.find(channel);
    if (it == _cdChannels.end())
        return;

    CooldownChannel& ch = it->second;
    if (ch.activeHolder == botGuid)
    {
        RaidTrace::Note("release", channel);
        ch.activeHolder.Clear();
        ch.activeUntilMs = 0;
        ch.lastGrantedMs = 0;
    }
}

void RaidCoordinator::PruneExpiredClaims(std::vector<SlotClaim>& claims, uint32 nowMs) const
{
    claims.erase(
        std::remove_if(claims.begin(), claims.end(),
                       [nowMs](SlotClaim const& c)
                       {
                           if (nowMs >= c.expiresAtMs)
                               return true;
                           Player* p = ObjectAccessor::FindConnectedPlayer(c.holder);
                           return !p || !p->IsAlive();
                       }),
        claims.end());
}

bool RaidCoordinator::TryClaimSlot(std::string const& slotKey, ObjectGuid botGuid,
                                   uint32 ttlMs, uint32 maxHolders,
                                   std::string const& botName, std::string const& detail)
{
    if (maxHolders == 0)
        maxHolders = 1;

    uint32 now = getMSTime();
    std::vector<SlotClaim>& claims = _slots[slotKey];
    PruneExpiredClaims(claims, now);

    for (SlotClaim& c : claims)
    {
        if (c.holder == botGuid)
        {
            c.expiresAtMs = now + ttlMs;
            RaidTrace::Note("lease", slotKey, "refresh", nullptr, int(ttlMs));
            return true;
        }
    }

    if (claims.size() >= maxHolders)
    {
        RaidTrace::Note("busy", slotKey);
        return false;
    }

    claims.push_back(SlotClaim{ botGuid, now + ttlMs });
    RaidTrace::Note("lease", slotKey, "grant", nullptr, int(ttlMs));
    PushEvent("slot", slotKey, botName, detail);
    return true;
}

bool RaidCoordinator::IsSlotAvailable(std::string const& slotKey, ObjectGuid botGuid, uint32 maxHolders) const
{
    if (maxHolders == 0)
        maxHolders = 1;
    auto it = _slots.find(slotKey);
    if (it == _slots.end())
        return true;

    uint32 now = getMSTime();
    uint32 activeCount = 0;
    for (SlotClaim const& c : it->second)
    {
        if (now >= c.expiresAtMs)
            continue;
        Player* p = ObjectAccessor::FindConnectedPlayer(c.holder);
        if (!p || !p->IsAlive())
            continue;
        if (c.holder == botGuid)
            return true;
        ++activeCount;
    }
    return activeCount < maxHolders;
}

bool RaidCoordinator::IsSlotHeldBy(std::string const& slotKey, ObjectGuid botGuid) const
{
    auto it = _slots.find(slotKey);
    if (it == _slots.end())
        return false;
    uint32 now = getMSTime();
    for (SlotClaim const& c : it->second)
        if (c.holder == botGuid && now < c.expiresAtMs)
            return true;
    return false;
}

void RaidCoordinator::ReleaseSlot(std::string const& slotKey, ObjectGuid botGuid)
{
    RaidTrace::Note("release_request", slotKey);
    auto it = _slots.find(slotKey);
    if (it == _slots.end())
        return;
    auto& claims = it->second;
    auto const count = claims.size();
    claims.erase(
        std::remove_if(claims.begin(), claims.end(),
                       [botGuid](SlotClaim const& c) { return c.holder == botGuid; }),
        claims.end());
    if (claims.size() < count)
        RaidTrace::Note("lease", slotKey, "release");
}

void RaidCoordinator::AnnounceCallout(Player* speaker, std::string const& calloutKey,
                                      std::string const& message, uint32 cooldownMs)
{
    if (!speaker || message.empty())
        return;

    Group* group = speaker->GetGroup();
    if (!group || !GroupHasHumanPlayer(group))
        return;

    uint32 now = getMSTime();
    uint32& last = _calloutLastMs[calloutKey];
    if (last != 0 && now >= last && (now - last) < cooldownMs)
        return;
    last = now;

    WorldPacket data;
    ChatMsg type = group->isRaidGroup() ? CHAT_MSG_RAID : CHAT_MSG_PARTY;
    ChatHandler::BuildChatPacket(data, type, LANG_UNIVERSAL, speaker, nullptr, message);
    group->BroadcastPacket(&data, false);
}

// ---------------------------------------------------------------------------
// RaidCoordinatorMgr
// ---------------------------------------------------------------------------
RaidCoordinatorMgr& RaidCoordinatorMgr::instance()
{
    static RaidCoordinatorMgr inst;
    return inst;
}

uint64 RaidCoordinatorMgr::MakeInstanceKey(uint32 mapId, uint32 instanceId)
{
    return (uint64(mapId) << 32) | uint64(instanceId);
}

uint64 RaidCoordinatorMgr::MakeKey(Player* bot)
{
    if (!bot)
        return 0;
    if (uint32 instId = bot->GetInstanceId())
        return MakeInstanceKey(bot->GetMapId(), instId);
    if (Group* group = bot->GetGroup())
        return 0x8000000000000000ULL | uint64(group->GetGUID().GetCounter());
    return 0x4000000000000000ULL | uint64(bot->GetGUID().GetCounter());
}

RaidCoordinator& RaidCoordinatorMgr::GetFor(Player* bot)
{
    return _coordinators[MakeKey(bot)];
}

RaidCoordinator* RaidCoordinatorMgr::FindForInstance(uint32 mapId, uint32 instanceId)
{
    if (instanceId == 0)
        return nullptr;
    auto it = _coordinators.find(MakeInstanceKey(mapId, instanceId));
    return it != _coordinators.end() ? &it->second : nullptr;
}

void RaidCoordinatorMgr::ResetInstance(uint32 mapId, uint32 instanceId)
{
    if (instanceId == 0)
        return;
    _coordinators.erase(MakeInstanceKey(mapId, instanceId));
}

void RaidCoordinatorMgr::ClearAll()
{
    _coordinators.clear();
}
