#include <Messages/DialogueVoteRequest.h>

void DialogueVoteRequest::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    aWriter.WriteBits(VoteKind, 8);
    Serialization::WriteVarInt(aWriter, Seq);
    Serialization::WriteVarInt(aWriter, Value);
}

void DialogueVoteRequest::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ClientMessage::DeserializeRaw(aReader);

    uint64_t kind = 0;
    aReader.ReadBits(kind, 8);
    VoteKind = static_cast<Kind>(kind & 0xFF);
    Seq = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    Value = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
}
