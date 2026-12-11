/*
 * RaidCoordinator — shared per-instance raid brain for JsonStrategy (and live play).
 *
 * World-thread only (bot AI updates, scripts, and commands all run on the world
 * thread, so no mutexes are needed). Keyed by (mapId, instanceId), with a group
 * or bot fallback when uninstanced.
 *
 * Responsibilities:
 *  1. Shared Encounter Clock & Live Boss State: single source of truth across
 *     all 25 bots for encounter start time, boss HP%, active casts, and
 *     synchronized pre_cast_window clocks (zero per-bot drift).
 *  2. Coordinated Cooldown Rotation: named channels ("tank_defensive",
 *     "tank_external", "raid_cd", ...) with spacing & active-duration tracking
 *     so tanks/healers stagger externals instead of burning all CDs together.
 *  3. Claim-Based Assignment Slots: TTL-bounded mutual-exclusion slots for
 *     Mind Control / Charm, interrupts, dispels, and add-parking so only the
 *     right number of bots claim a mechanic at once (auto-recovers on death).
 *  4. Live Raid Callouts & Telemetry: throttled in-game raid-chat callouts for
 *     human players, plus structured telemetry events for headless `.rsim`.
 */
#ifndef _PLAYERBOT_RAIDCOORDINATOR_H
#define _PLAYERBOT_RAIDCOORDINATOR_H

#include "Define.h"
#include "ObjectGuid.h"

#include <string>
#include <unordered_map>
#include <vector>

class Player;
class Unit;

struct RaidCoordinatorEvent
{
    float tSec = 0.0f;
    std::string type;    // "cd", "slot", "cast", "phase"
    std::string key;
    std::string botName;
    std::string detail;
};

class RaidCoordinator
{
public:
    void Reset(uint32 pullEpoch);

    // Called lazily whenever a bot evaluates a boss-scoped trigger/action.
    // Keeps encounter clock, boss HP%, and observed casts synchronized across
    // all 25 bots with near-zero cost.
    void ObserveBoss(Unit* boss, std::string const& bossNameLower, uint32 pullEpoch);

    // Explicitly record an observed spell/aura (lowercased name and/or spell ID
    // string) so instant-cast mechanics re-anchor the whole raid's clock.
    void RecordSpellObserved(std::string const& spellKeyLower, uint32 nowMs);

    // Encounter state queries
    bool HasActiveEncounter() const { return _encounterStartMs != 0; }
    uint32 EncounterStartMs() const { return _encounterStartMs; }
    uint32 ElapsedMs() const;
    float BossHpPct() const { return _bossHpPct; }
    ObjectGuid BossGuid() const { return _bossGuid; }
    std::string const& BossName() const { return _bossName; }

    // Synchronized pre_cast_window prediction shared by all bots in the raid.
    bool IsInPreCastWindow(std::string const& clockKey,
                           uint32 firstAtMs, uint32 intervalMs,
                           uint32 leadMs, uint32 tailMs,
                           bool anchorObservedNow);

    // True if `spellKeyLower` (lowercased name or numeric spellId string) was
    // observed on the boss within the last `windowMs` milliseconds.
    bool WasSpellCastRecently(std::string const& spellKeyLower, uint32 windowMs) const;

    // Coordinated cooldown channels (e.g. "tank_defensive", "tank_external", "raid_cd").
    bool IsCooldownChannelAvailable(std::string const& channel, ObjectGuid botGuid, uint32 minGapMs) const;
    bool TryClaimCooldown(std::string const& channel, ObjectGuid botGuid,
                          uint32 durationMs, uint32 minGapMs,
                          std::string const& botName, std::string const& spellName,
                          bool recordEvent = false);
    void RecordCooldownSuccess(std::string const& channel, std::string const& botName,
                               std::string const& spellName);
    void ReleaseCooldown(std::string const& channel, ObjectGuid botGuid);

    // Claim-based assignment slots (e.g. "charm:naxxramas worshipper", "interrupt:<guid>").
    bool TryClaimSlot(std::string const& slotKey, ObjectGuid botGuid,
                      uint32 ttlMs, uint32 maxHolders,
                      std::string const& botName, std::string const& detail = "");
    bool IsSlotAvailable(std::string const& slotKey, ObjectGuid botGuid, uint32 maxHolders = 1) const;
    bool IsSlotHeldBy(std::string const& slotKey, ObjectGuid botGuid) const;
    void ReleaseSlot(std::string const& slotKey, ObjectGuid botGuid);

    // Throttled live raid-chat callout (no-op in bot-only headless `.rsim` runs).
    void AnnounceCallout(Player* speaker, std::string const& calloutKey,
                         std::string const& message, uint32 cooldownMs = 8000);

    // Telemetry access (populated when RaidJsonMode telemetry is enabled).
    std::vector<RaidCoordinatorEvent> const& Events() const { return _events; }
    void ClearEvents() { _events.clear(); }

    void RecordActionOutcome(std::string const& actionKey, std::string const& outcome);
    std::unordered_map<std::string, std::unordered_map<std::string, uint32>> const& ActionOutcomes() const
    {
        return _actionOutcomes;
    }

private:
    struct PreCastClock
    {
        uint32 nextCastMs = 0;
        uint32 lastAnchorMs = 0;
        uint32 lastAnchorSeenMs = 0;
        bool initialized = false;
    };

    struct CooldownChannel
    {
        ObjectGuid activeHolder;
        uint32 activeUntilMs = 0;
        uint32 lastGrantedMs = 0;
        std::unordered_map<uint64, uint32> lastUsedByBot;
    };

    struct SlotClaim
    {
        ObjectGuid holder;
        uint32 expiresAtMs = 0;
    };

    void PruneExpiredClaims(std::vector<SlotClaim>& claims, uint32 nowMs) const;
    void PushEvent(std::string const& type, std::string const& key,
                   std::string const& botName, std::string const& detail);

    uint32 _pullEpoch = 0;
    ObjectGuid _bossGuid;
    std::string _bossName;
    float _bossHpPct = 100.0f;
    uint32 _encounterStartMs = 0;
    uint32 _lastBossSeenMs = 0;

    // Dedup active boss cast scanning across bots on the same tick
    uint32 _lastCastScanMs = 0;
    uint32 _activeCastSpellId = 0;
    uint32 _activeCastStartMs = 0;

    // lowercased spell name / numeric id string -> ms timestamp when last cast started
    std::unordered_map<std::string, uint32> _lastCastMs;
    std::unordered_map<std::string, PreCastClock> _preCastClocks;
    std::unordered_map<std::string, CooldownChannel> _cdChannels;
    std::unordered_map<std::string, std::vector<SlotClaim>> _slots;
    std::unordered_map<std::string, uint32> _calloutLastMs;

    std::vector<RaidCoordinatorEvent> _events;
    std::unordered_map<std::string, std::unordered_map<std::string, uint32>> _actionOutcomes;
};

class RaidCoordinatorMgr
{
public:
    static RaidCoordinatorMgr& instance();

    RaidCoordinator& GetFor(Player* bot);
    RaidCoordinator* FindForInstance(uint32 mapId, uint32 instanceId);
    void ResetInstance(uint32 mapId, uint32 instanceId);
    void ClearAll();

private:
    RaidCoordinatorMgr() = default;
    static uint64 MakeKey(Player* bot);
    static uint64 MakeInstanceKey(uint32 mapId, uint32 instanceId);

    std::unordered_map<uint64, RaidCoordinator> _coordinators;
};

#endif // _PLAYERBOT_RAIDCOORDINATOR_H
