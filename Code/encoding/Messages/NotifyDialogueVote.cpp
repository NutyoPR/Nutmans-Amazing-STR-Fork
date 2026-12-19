#include <Messages/NotifyDialogueVote.h>

void NotifyDialogueVote::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, PlayerId);
    aWriter.WriteBits(VoteKind, 8);
    Serialization::WriteVarInt(aWriter, Seq);
    Serialization::WriteVarInt(aWriter, Value);
}

void NotifyDialogueVote::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ServerMessage::DeserializeRaw(aReader);

    PlayerId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    uint64_t kind = 0;
    aReader.ReadBits(kind, 8);
    VoteKind = static_cast<DialogueVoteRequest::Kind>(kind & 0xFF);
    Seq = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    Value = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
}
