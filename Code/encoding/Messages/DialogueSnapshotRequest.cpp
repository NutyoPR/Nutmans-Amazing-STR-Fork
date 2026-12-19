#include <Messages/DialogueSnapshotRequest.h>

void DialogueSnapshotRequest::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Snapshot.Serialize(aWriter);
}

void DialogueSnapshotRequest::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ClientMessage::DeserializeRaw(aReader);

    Snapshot.Deserialize(aReader);
}
