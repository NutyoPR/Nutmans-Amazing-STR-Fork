#pragma once

#include "Message.h"

#include <Structs/DialogueSnapshot.h>

/**
 * The party leader's conversation, relayed from DialogueSnapshotRequest to the rest of the party.
 */
struct NotifyDialogueSnapshot final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyDialogueSnapshot;

    NotifyDialogueSnapshot()
        : ServerMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const NotifyDialogueSnapshot& acRhs) const noexcept { return GetOpcode() == acRhs.GetOpcode() && PlayerId == acRhs.PlayerId && Snapshot == acRhs.Snapshot; }

    // The leader who sent it.
    uint32_t PlayerId{};
    DialogueSnapshot Snapshot{};
};
