#pragma once

#include "Message.h"

#include <Structs/DialogueSnapshot.h>

/**
 * The party leader's client sends its conversation as the dialogue menu shows it, whenever it changes. The server
 * relays it to the rest of the party as NotifyDialogueSnapshot, see the client PartyDialogueService.
 */
struct DialogueSnapshotRequest final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kDialogueSnapshotRequest;

    DialogueSnapshotRequest()
        : ClientMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const DialogueSnapshotRequest& acRhs) const noexcept { return GetOpcode() == acRhs.GetOpcode() && Snapshot == acRhs.Snapshot; }

    DialogueSnapshot Snapshot{};
};
