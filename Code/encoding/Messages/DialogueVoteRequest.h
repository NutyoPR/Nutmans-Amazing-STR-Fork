#pragma once

#include "Message.h"

/**
 * A party member's say in the leader's conversation. The server relays it to the leader as NotifyDialogueVote.
 */
struct DialogueVoteRequest final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kDialogueVoteRequest;

    enum Kind : uint8_t
    {
        // Picks a topic of turn Seq.
        kTopic = 0,
        // Asks to skip line Seq.
        kSkip = 1,
        // Closed the menu: stop waiting for this player.
        kLeave = 2,
        // Wants back in after leaving.
        kJoin = 3,
        // Opens a conversation with NPC Value (server id) on the leader's game, see the client service.
        kStartConversation = 4,
        // The member's Speechcraft (Value, times 100), for the party's speech checks.
        kSpeechcraft = 5,
        // The option the member's selection is on in turn Seq (Value, a topic index; UINT32_MAX for none), shown to the
        // others. Sent when it changes, at most every few frames.
        kHover = 6,
        // Whether the member is idle (Value 1: no movement or click for a while) or back (0).
        kIdle = 7,

        kCount
    };

    DialogueVoteRequest()
        : ClientMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const DialogueVoteRequest& acRhs) const noexcept
    {
        return GetOpcode() == acRhs.GetOpcode() && VoteKind == acRhs.VoteKind && Seq == acRhs.Seq && Value == acRhs.Value;
    }

    Kind VoteKind{kTopic};
    // Turn (kTopic) or line (kSkip) the vote is for, so a late vote can't land on the next one.
    uint32_t Seq{};
    // kTopic: the topic index the menu sent. kStartConversation: the NPC's server id. kSpeechcraft: the skill times 100. kHover: a topic index or UINT32_MAX.
    uint32_t Value{};
};
