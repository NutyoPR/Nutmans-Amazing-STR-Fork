#pragma once

#include <Structs/DialogueSnapshot.h>

#include <chrono>
#include <mutex>

struct World;
struct TransportService;
struct Actor;

/**
 * @brief What the leader's and the members' side of the party's conversations share, see PartyDialogueService.
 */
namespace PartyDialogue
{
using Clock = std::chrono::steady_clock;

// Players within this distance (game units, about 7.3 m) of the NPC take part; the leader too, for a member's story
// conversation to move to the leader's game.
inline constexpr float kRange = 512.f;
// Indoors, how far above or below the NPC they may be (a cell can span several floors).
inline constexpr float kInteriorHeightLimit = 384.f;

// Counters for the debug view and the playtest log.
struct Stats
{
    uint64_t SnapshotsSent{};
    uint64_t SnapshotsReceived{};
    uint64_t VotesSent{};
    uint64_t VotesReceived{};
    uint64_t StaleVotes{};
    uint64_t TopicsPlayed{};
    uint64_t SplitPicks{};
    uint64_t SkipsPlayed{};
    // The game filled the topic list again with the same options; the turn and its votes were kept.
    uint64_t RepeatedTopicLists{};
    uint64_t MirrorOpens{};
    uint64_t MovieCallsCaptured{};
    uint64_t SpeechChecksAveraged{};
    uint64_t ConversationsMovedToLeader{};
    // How long the last and the longest vote took, from the leader's list showing to the pick.
    uint64_t LastVoteMs{};
    uint64_t LongestVoteMs{};

    // Profiling. Time spent in OnUpdate, and in the engine hooks' handlers (movie calls, clicks, speech checks).
    uint64_t Updates{};
    uint64_t UpdateTotalUs{};
    uint64_t UpdateMaxUs{};
    uint64_t HookCalls{};
    uint64_t HookTotalUs{};
    uint64_t HookMaxUs{};
    // Size of the snapshots sent, serialized.
    uint64_t SnapshotBytesTotal{};
    uint64_t SnapshotBytesMax{};
    // Member: from sending a vote to seeing it in the leader's snapshot.
    uint64_t VoteAcks{};
    uint64_t VoteAckLastMs{};
    uint64_t VoteAckMaxMs{};
    // Member: calls made into the party dialogue menu's movie to show the leader's conversation.
    uint64_t MirrorInvokes{};
};

// Shared by both sides. The dialogue menu's hooks can run off the main thread, so what they touch is behind Mutex, which
// is never held while calling into the game (the game can call the hooks back).
struct Context
{
    World& GameWorld;
    TransportService& Transport;
    mutable std::mutex Mutex{};
    Stats Counters{};
};

// Adds the time between its construction and destruction to the hook counters. Construct it with the mutex held.
struct HookTimer
{
    explicit HookTimer(Stats& aStats) noexcept
        : m_stats(aStats)
        , m_start(Clock::now())
    {
    }
    ~HookTimer() noexcept;

    TP_NOCOPYMOVE(HookTimer);

private:
    Stats& m_stats;
    Clock::time_point m_start;
};

[[nodiscard]] uint64_t ElapsedMs(Clock::time_point aSince) noexcept;
[[nodiscard]] uint64_t ElapsedUs(Clock::time_point aSince) noexcept;

[[nodiscard]] bool Contains(const Vector<uint32_t>& acIds, uint32_t aId) noexcept;
[[nodiscard]] String JoinIds(const Vector<uint32_t>& acIds) noexcept;
// Same options in the same order, whatever the votes on them.
[[nodiscard]] bool IsSameTopicList(const Vector<DialogueTopic>& acLhs, const Vector<DialogueTopic>& acRhs) noexcept;

[[nodiscard]] const char* GetName(const Actor* apActor) noexcept;
[[nodiscard]] String GetPlayerName(World& aWorld, uint32_t aPlayerId, uint32_t aLocalId) noexcept;
[[nodiscard]] std::optional<uint32_t> FindServerId(World& aWorld, uint32_t aFormId) noexcept;
// The NPC the local player is talking to, or null.
[[nodiscard]] const Actor* FindConversationSpeaker() noexcept;
// Whether a player takes part in a conversation with apSpeaker, by where they stand.
[[nodiscard]] bool IsInRange(const Actor* apSpeaker, const Actor* apPlayer) noexcept;

// A menu of the player's own is open (a shop, a container...), other than the dialogue menu.
[[nodiscard]] bool IsOwnMenuOpen() noexcept;
// That, or a conversation of their own.
[[nodiscard]] bool IsLocalPlayerBusy() noexcept;

// Writes lines to STR's chat.
void PostToChat(World& aWorld, const Vector<String>& acLines) noexcept;
} // namespace PartyDialogue
