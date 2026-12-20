#include <Structs/DialogueSnapshot.h>

#include <TiltedCore/Serialization.hpp>

#include <algorithm>

using TiltedPhoques::Serialization;

namespace
{
// A count read from the packet, capped at what the bytes left can hold (every element takes at least one), so a
// malformed length can't ask for a huge allocation.
size_t ReadCount(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    const uint64_t cCount = Serialization::ReadVarInt(aReader);
    const size_t cSize = aReader.GetBuffer()->GetSize();
    const size_t cPosition = aReader.GetBytePosition();
    const size_t cLeft = cPosition < cSize ? cSize - cPosition : 0;
    return static_cast<size_t>(std::min<uint64_t>(cCount, cLeft));
}

// A party is a handful of players, so ids are sent one by one.
void WriteIds(TiltedPhoques::Buffer::Writer& aWriter, const Vector<uint32_t>& acIds) noexcept
{
    Serialization::WriteVarInt(aWriter, acIds.size());
    for (const uint32_t cId : acIds)
        Serialization::WriteVarInt(aWriter, cId);
}

void ReadIds(TiltedPhoques::Buffer::Reader& aReader, Vector<uint32_t>& aIds) noexcept
{
    aIds.resize(ReadCount(aReader));
    for (auto& id : aIds)
        id = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
}
} // namespace

void DialogueTopic::Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteString(aWriter, Text);
    Serialization::WriteVarInt(aWriter, Index);
    Serialization::WriteBool(aWriter, IsNew);
    WriteIds(aWriter, Voters);
    WriteIds(aWriter, Hovering);
    Serialization::WriteBool(aWriter, Quest);
}

void DialogueTopic::Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    Text = Serialization::ReadString(aReader);
    Index = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    IsNew = Serialization::ReadBool(aReader);
    ReadIds(aReader, Voters);
    ReadIds(aReader, Hovering);
    Quest = Serialization::ReadBool(aReader);
}

void DialogueSnapshot::Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteBool(aWriter, InConversation);
    Serialization::WriteVarInt(aWriter, SpeakerId);
    Serialization::WriteString(aWriter, SpeakerName);
    Serialization::WriteVarInt(aWriter, LineSeq);
    Serialization::WriteString(aWriter, Line);
    Serialization::WriteBool(aWriter, VoiceReady);
    Serialization::WriteVarInt(aWriter, TurnSeq);

    Serialization::WriteVarInt(aWriter, Topics.size());
    for (const auto& topic : Topics)
        topic.Serialize(aWriter);

    // Shifted so -1 (none) fits a var int.
    Serialization::WriteVarInt(aWriter, static_cast<uint64_t>(static_cast<int64_t>(SelectedIndex) + 1));
    Serialization::WriteBool(aWriter, ListShown);
    Serialization::WriteBool(aWriter, HideExit);
    WriteIds(aWriter, Participants);
    WriteIds(aWriter, TopicVoters);
    WriteIds(aWriter, SkipVoters);
    Serialization::WriteVarInt(aWriter, PickSeq);
    Serialization::WriteVarInt(aWriter, static_cast<uint64_t>(static_cast<int64_t>(PickedIndex) + 1));
    Serialization::WriteBool(aWriter, PickShown);
    WriteIds(aWriter, IdlePlayers);

    Serialization::WriteVarInt(aWriter, Notices.size());
    for (const auto& cNotice : Notices)
        Serialization::WriteString(aWriter, cNotice);
}

void DialogueSnapshot::Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    InConversation = Serialization::ReadBool(aReader);
    SpeakerId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    SpeakerName = Serialization::ReadString(aReader);
    LineSeq = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    Line = Serialization::ReadString(aReader);
    VoiceReady = Serialization::ReadBool(aReader);
    TurnSeq = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;

    Topics.resize(ReadCount(aReader));
    for (auto& topic : Topics)
        topic.Deserialize(aReader);

    SelectedIndex = static_cast<int32_t>(static_cast<int64_t>(Serialization::ReadVarInt(aReader)) - 1);
    ListShown = Serialization::ReadBool(aReader);
    HideExit = Serialization::ReadBool(aReader);
    ReadIds(aReader, Participants);
    ReadIds(aReader, TopicVoters);
    ReadIds(aReader, SkipVoters);
    PickSeq = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    PickedIndex = static_cast<int32_t>(static_cast<int64_t>(Serialization::ReadVarInt(aReader)) - 1);
    PickShown = Serialization::ReadBool(aReader);
    ReadIds(aReader, IdlePlayers);

    Notices.resize(ReadCount(aReader));
    for (auto& notice : Notices)
        notice = Serialization::ReadString(aReader);
}
