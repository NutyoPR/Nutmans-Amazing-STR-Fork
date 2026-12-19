#include <Services/DebugService.h>

#include <Services/PartyDialogueService.h>
#include <World.h>

#include <imgui.h>

namespace
{
String PlayerList(World& aWorld, const Vector<uint32_t>& acIds) noexcept
{
    String text;
    for (const uint32_t cId : acIds)
    {
        if (!text.empty())
            text += ", ";
        const String* pName = aWorld.GetPartyService().GetKnownName(cId);
        text += pName ? *pName : String(std::to_string(cId).c_str());
    }
    return text.empty() ? String("-") : text;
}

uint64_t Average(const uint64_t acTotal, const uint64_t acCount) noexcept
{
    return acCount ? acTotal / acCount : 0;
}
} // namespace

// Live view of the party's conversations, for playtests. The same numbers go to the log every minute
// ([PartyDialogue] Profile), and "Write state to log" dumps everything for a bug report.
void DebugService::DrawPartyDialogueView()
{
    auto& service = m_world.GetPartyDialogueService();
    const DialogueSnapshot cSnapshot = service.GetSnapshot();
    const PartyDialogueService::Stats cStats = service.GetStats();

    ImGui::Begin("Party dialogue");

    ImGui::Text("Role: %s   Party menu: %s", service.GetRoleName(), service.IsMirrorOpen() ? "open" : "closed");
    if (ImGui::Button("Write state to log"))
        service.LogState();

    if (ImGui::CollapsingHeader("Conversation", ImGuiTreeNodeFlags_DefaultOpen))
    {
        if (!cSnapshot.InConversation)
        {
            ImGui::TextUnformatted("Not talking");
        }
        else
        {
            ImGui::Text("Speaker: %s (server id %X)", cSnapshot.SpeakerName.c_str(), cSnapshot.SpeakerId);
            ImGui::Text("Turn %u, line %u%s%s", cSnapshot.TurnSeq, cSnapshot.LineSeq, cSnapshot.VoiceReady ? ", voice ready" : "", cSnapshot.ListShown ? ", list shown" : "");
            ImGui::TextWrapped("Line: %s", cSnapshot.Line.empty() ? "-" : cSnapshot.Line.c_str());
            ImGui::TextWrapped("Taking part: %s", PlayerList(m_world, cSnapshot.Participants).c_str());
            ImGui::TextWrapped("Picked: %s", PlayerList(m_world, cSnapshot.TopicVoters).c_str());
            ImGui::TextWrapped("Want to skip: %s", PlayerList(m_world, cSnapshot.SkipVoters).c_str());

            if (ImGui::BeginTable("Topics", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
            {
                ImGui::TableSetupColumn("Index");
                ImGui::TableSetupColumn("Topic");
                ImGui::TableSetupColumn("Votes");
                ImGui::TableSetupColumn("Kind");
                ImGui::TableHeadersRow();
                for (const auto& cTopic : cSnapshot.Topics)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", cTopic.Index);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(cTopic.Text.c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", cTopic.Votes);
                    ImGui::TableNextColumn();
                    ImGui::Text("%s%s", cTopic.IsService ? "service" : "vote", cTopic.IsNew ? ", new" : "");
                }
                ImGui::EndTable();
            }
        }
    }

    if (ImGui::CollapsingHeader("Counters", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Text(
            "Topics played %llu (split %llu), lines skipped %llu, leader went ahead %llu picks, %llu skips", cStats.TopicsPlayed, cStats.SplitPicks, cStats.SkipsPlayed,
            cStats.ForcedPicks, cStats.ForcedSkips);
        ImGui::Text("Votes sent %llu, received %llu, stale %llu", cStats.VotesSent, cStats.VotesReceived, cStats.StaleVotes);
        ImGui::Text("Snapshots sent %llu, received %llu", cStats.SnapshotsSent, cStats.SnapshotsReceived);
        ImGui::Text("Conversations moved to the leader %llu, service topic clicks refused %llu", cStats.ConversationsMovedToLeader, cStats.ServiceTopicsRefused);
        ImGui::Text("Speech checks averaged %llu, party menu opened %llu", cStats.SpeechChecksAveraged, cStats.MirrorOpens);
        ImGui::Text("Last vote %llu ms, longest %llu ms", cStats.LastVoteMs, cStats.LongestVoteMs);
    }

    if (ImGui::CollapsingHeader("Profiling", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Text("Update: avg %llu us, max %llu us (%llu updates)", Average(cStats.UpdateTotalUs, cStats.Updates), cStats.UpdateMaxUs, cStats.Updates);
        ImGui::Text("Hooks: avg %llu us, max %llu us (%llu calls)", Average(cStats.HookTotalUs, cStats.HookCalls), cStats.HookMaxUs, cStats.HookCalls);
        ImGui::Text("Snapshot size: avg %llu bytes, max %llu bytes", Average(cStats.SnapshotBytesTotal, cStats.SnapshotsSent), cStats.SnapshotBytesMax);
        ImGui::Text("Vote reached the leader: last %llu ms, max %llu ms (%llu)", cStats.VoteAckLastMs, cStats.VoteAckMaxMs, cStats.VoteAcks);
        ImGui::Text("Calls into the party menu: %llu", cStats.MirrorInvokes);
        ImGui::Text("Movie calls captured: %llu", cStats.MovieCallsCaptured);
    }

    ImGui::End();
}
