#include <Messages/NotifyDialogueSnapshot.h>

void NotifyDialogueSnapshot::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, PlayerId);
    Snapshot.Serialize(aWriter);
}

void NotifyDialogueSnapshot::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ServerMessage::DeserializeRaw(aReader);

    PlayerId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    Snapshot.Deserialize(aReader);
}
