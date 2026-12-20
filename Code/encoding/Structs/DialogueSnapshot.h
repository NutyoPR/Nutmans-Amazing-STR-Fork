#pragma once

#include <cstdint>

using TiltedPhoques::String;
using TiltedPhoques::Vector;

/**
 * @brief One option of the leader's dialogue menu, as the dialogue menu movie gets it.
 */
struct DialogueTopic
{
    bool operator==(const DialogueTopic& acRhs) const noexcept
    {
        return Text == acRhs.Text && Index == acRhs.Index && IsNew == acRhs.IsNew && Voters == acRhs.Voters && Hovering == acRhs.Hovering && Quest == acRhs.Quest;
    }
    bool operator!=(const DialogueTopic& acRhs) const noexcept { return !operator==(acRhs); }

    void Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept;
    void Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept;

    String Text{};
    // The game's topic index, what TopicClicked sends back.
    uint32_t Index{};
    bool IsNew{};
    // Players who voted for it this turn (server player ids), shown next to it.
    Vector<uint32_t> Voters{};
    // Players whose selection is on it (the option they'd click), their names shown next to it.
    Vector<uint32_t> Hovering{};
    // It moves a quest along (its line sets a stage or an objective; lists in Data/SkyrimTogetherReborn/QuestLines).
    bool Quest{};
};

/**
 * @brief The party leader's conversation as its dialogue menu shows it, plus the party's votes.
 *
 * Members draw their mirror of the leader's dialogue menu from it, so any snapshot is enough to catch up, which is
 * what a player who arrives mid-conversation gets.
 */
struct DialogueSnapshot
{
    bool operator==(const DialogueSnapshot& acRhs) const noexcept
    {
        return InConversation == acRhs.InConversation && SpeakerId == acRhs.SpeakerId && SpeakerName == acRhs.SpeakerName && LineSeq == acRhs.LineSeq && Line == acRhs.Line &&
               VoiceReady == acRhs.VoiceReady && TurnSeq == acRhs.TurnSeq && Topics == acRhs.Topics && SelectedIndex == acRhs.SelectedIndex && ListShown == acRhs.ListShown &&
               HideExit == acRhs.HideExit && Participants == acRhs.Participants && TopicVoters == acRhs.TopicVoters && SkipVoters == acRhs.SkipVoters && PickSeq == acRhs.PickSeq &&
               PickedIndex == acRhs.PickedIndex && PickShown == acRhs.PickShown && IdlePlayers == acRhs.IdlePlayers;
    }
    bool operator!=(const DialogueSnapshot& acRhs) const noexcept { return !operator==(acRhs); }

    void Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept;
    void Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept;

    bool InConversation{};
    // Server id of the NPC, only meaningful when InConversation is set.
    uint32_t SpeakerId{};
    String SpeakerName{};
    // Bumped for every line the NPC starts.
    uint32_t LineSeq{};
    // Subtitle of the current line, empty while none is shown.
    String Line{};
    // The movie's NotifyVoiceReady came for this line (it then accepts a skip).
    bool VoiceReady{};
    // Bumped for every new list of options.
    uint32_t TurnSeq{};
    Vector<DialogueTopic> Topics{};
    // Option to select when the list shows, -1 for none.
    int32_t SelectedIndex{-1};
    // ShowDialogueList came for this turn.
    bool ListShown{};
    bool HideExit{};
    // Players taking part (server player ids), the leader included.
    Vector<uint32_t> Participants{};
    // Players who voted for an option this turn.
    Vector<uint32_t> TopicVoters{};
    // Players who asked to skip the current line.
    Vector<uint32_t> SkipVoters{};
    // Bumped for every option the party settles on (a vote's pick, or a single option someone clicked); every menu then
    // plays PickedIndex (a topic index) as if clicked.
    uint32_t PickSeq{};
    int32_t PickedIndex{-1};
    // A vote's pick: shown in gold for a moment before it plays.
    bool PickShown{};
    // Players who haven't moved or clicked for a while: their names fade to grey.
    Vector<uint32_t> IdlePlayers{};
    // Chat lines about the votes written since the last snapshot, the same for everyone taking part. Sent once, so
    // not part of the state the comparison looks at.
    Vector<String> Notices{};
};
