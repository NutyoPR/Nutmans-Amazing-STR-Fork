#include <Structs/DialogueSnapshot.h>

#include <TiltedCore/Serialization.hpp>

using TiltedPhoques::Serialization;

namespace
{
// A party is a handful of players, so ids are sent one by one.
void WriteIds(TiltedPhoques::Buffer::Writer& aWriter, const Vector<uint32_t>& acIds) noexcept
{
    Serialization::WriteVarInt(aWriter, acIds.size());
    for (const uint32_t cId : acIds)
        Serialization::WriteVarInt(aWriter, cId);
}

void ReadIds(TiltedPhoques::Buffer::Reader& aReader, Vector<uint32_t>& aIds) noexcept
{
    aIds.resize(Serialization::ReadVarInt(aReader));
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

    Topics.resize(Serialization::ReadVarInt(aReader));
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

    Notices.resize(Serialization::ReadVarInt(aReader));
    for (auto& notice : Notices)
        notice = Serialization::ReadString(aReader);
}
