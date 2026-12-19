#pragma once

#include "Message.h"

/**
 * Relayed DialogueStateRequest: which NPC the party leader is in a conversation with, if any.
 */
struct NotifyDialogueState final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyDialogueState;

    NotifyDialogueState()
        : ServerMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const NotifyDialogueState& acRhs) const noexcept
    {
        return GetOpcode() == acRhs.GetOpcode() && PlayerId == acRhs.PlayerId && InConversation == acRhs.InConversation && SpeakerId == acRhs.SpeakerId;
    }

    // Player id of the leader who sent it.
    uint32_t PlayerId{};
    bool InConversation{};
    // Server id of the NPC, only meaningful when InConversation is set.
    uint32_t SpeakerId{};
};
