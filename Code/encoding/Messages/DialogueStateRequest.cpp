#include <Messages/DialogueStateRequest.h>

void DialogueStateRequest::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteBool(aWriter, InConversation);
    Serialization::WriteVarInt(aWriter, SpeakerId);
}

void DialogueStateRequest::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ClientMessage::DeserializeRaw(aReader);

    InConversation = Serialization::ReadBool(aReader);
    SpeakerId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
}
