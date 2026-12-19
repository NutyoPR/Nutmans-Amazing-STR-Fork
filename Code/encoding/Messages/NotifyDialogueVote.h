#pragma once

#include "Message.h"

#include <Messages/DialogueVoteRequest.h>

/**
 * A party member's DialogueVoteRequest, relayed to the party leader only.
 */
struct NotifyDialogueVote final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyDialogueVote;

    NotifyDialogueVote()
        : ServerMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const NotifyDialogueVote& acRhs) const noexcept
    {
        return GetOpcode() == acRhs.GetOpcode() && PlayerId == acRhs.PlayerId && VoteKind == acRhs.VoteKind && Seq == acRhs.Seq && Value == acRhs.Value;
    }

    // The member who voted.
    uint32_t PlayerId{};
    DialogueVoteRequest::Kind VoteKind{DialogueVoteRequest::kTopic};
    uint32_t Seq{};
    uint32_t Value{};
};
