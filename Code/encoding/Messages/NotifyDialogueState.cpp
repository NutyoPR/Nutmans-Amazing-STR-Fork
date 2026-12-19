#include <Messages/NotifyDialogueState.h>

void NotifyDialogueState::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, PlayerId);
    Serialization::WriteBool(aWriter, InConversation);
    Serialization::WriteVarInt(aWriter, SpeakerId);
}

void NotifyDialogueState::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ServerMessage::DeserializeRaw(aReader);

    PlayerId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    InConversation = Serialization::ReadBool(aReader);
    SpeakerId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
}
