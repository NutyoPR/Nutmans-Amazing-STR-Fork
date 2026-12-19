#pragma once

#include "Message.h"

/**
 * The party leader's client reports which NPC the leader is in a conversation with, or that the conversation
 * ended. The server relays it to the rest of the party as NotifyDialogueState, see the client DialogueService.
 */
struct DialogueStateRequest final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kDialogueStateRequest;

    DialogueStateRequest()
        : ClientMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const DialogueStateRequest& acRhs) const noexcept
    {
        return GetOpcode() == acRhs.GetOpcode() && InConversation == acRhs.InConversation && SpeakerId == acRhs.SpeakerId;
    }

    bool InConversation{};
    // Server id of the NPC, only meaningful when InConversation is set.
    uint32_t SpeakerId{};
};
