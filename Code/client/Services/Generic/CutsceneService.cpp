#include <Services/CutsceneService.h>

#include <Services/PartyDialogueCommon.h>
#include <Services/PartyService.h>
#include <Services/TransportService.h>

#include <Events/UpdateEvent.h>

#include <Messages/CutsceneStateRequest.h>
#include <Messages/NotifyCutsceneState.h>
#include <Messages/TeleportRequest.h>

#include <Games/ActorExtension.h>
#include <Games/Misc/MenuTopicManager.h>

#include <AI/AIProcess.h>
#include <AI/Movement/FreeMovement.h>
#include <AI/Movement/PlayerControls.h>
#include <Forms/TESObjectCELL.h>
#include <Forms/TESQuest.h>
#include <Forms/TESWorldSpace.h>
#include <Havok/bhkCharacterController.h>
#include <Interface/Menus/DialogueMenu.h>
#include <Interface/Menus/PartyDialogueMenu.h>
#include <NetImmerse/NiNode.h>
#include <PlayerCharacter.h>
#include <World.h>

#include <glm/geometric.hpp>

#include <cmath>
#include <algorithm>
#include <optional>

namespace
{
// How far the player may walk from where they were locked, in game units (about 1.8 m).
constexpr float kWalkRadius = 128.f;
// Further out than walking gets them: the game moved the player, who starts over from there.
constexpr float kMovedDistance = kWalkRadius + 64.f;

constexpr uint32_t kNotDrawn = 1;

// A member further than this from the leader (about 7.3 m) is brought to them when the scene starts.
constexpr float kFarFromLeader = 512.f;
// A leader who got less than kProgress far in this time won't reach their mark on their own.
constexpr auto kStuckTime = std::chrono::seconds(8);
constexpr float kProgress = 64.f;
// How long a player put on their mark gets to finish there before the scene goes on without that: just standing there, or
// sitting down and the like.
constexpr auto kMarkTime = std::chrono::milliseconds(250);
constexpr auto kMarkPoseTime = std::chrono::seconds(3);

// Which phase a playing scene is in, or none while it's starting or ending.
std::optional<uint32_t> GetRunningPhase(const BGSScene* apScene) noexcept
{
    if (!apScene || !apScene->isPlaying || apScene->currentPhaseIndex >= apScene->phases.length)
        return std::nullopt;
    return apScene->currentPhaseIndex;
}

Actor* GetActionActor(const BGSScene* apScene, const BGSSceneAction* apAction) noexcept
{
    return Cast<Actor>(apScene->owningQuest ? apScene->owningQuest->GetAliasedRef(apAction->actorId) : nullptr);
}

// Calls aFunc(action, actor) for each package the phase waits for.
template <class T> void ForEachBlockingPackage(BGSScene* apScene, const uint32_t aPhase, T&& aFunc) noexcept
{
    for (BGSSceneAction* pAction : apScene->actions)
    {
        if (pAction && pAction->GetType() == BGSSceneAction::Type::kPackage && pAction->BlocksPhase(aPhase))
            aFunc(pAction, GetActionActor(apScene, pAction));
    }
}
} // namespace

CutsceneService::CutsceneService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&CutsceneService::OnUpdate>(this);
    m_cutsceneStateConnection = aDispatcher.sink<NotifyCutsceneState>().connect<&CutsceneService::OnNotifyCutsceneState>(this);
}

void CutsceneService::OnUpdate(const UpdateEvent&) noexcept
{
    const bool cInParty = m_transport.IsOnline() && m_world.GetPartyService().IsInParty() && PlayerCharacter::Get();
    const bool cSteered = cInParty && FreeMovement::IsPlayerAIDriven();

    if (cSteered)
        HideParty();
    else if (m_hidingParty)
        ShowParty();

    if (cInParty)
        UpdateWalking(cSteered);
    else
        StopWalking("no party");

    if (!cInParty)
        ResetScenes();
    else if (m_world.GetPartyService().IsLeader())
        UpdateLeader(cSteered);
    else
        UpdateMember();
}

void CutsceneService::ResetScenes() noexcept
{
    m_reportedScene = 0;
    m_leaderScene = {};
    m_markScene = 0;
}

void CutsceneService::UpdateLeader(const bool aSteered) noexcept
{
    m_leaderScene = {};

    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    BGSScene* pScene = pPlayer->GetCurrentScene();
    const auto cPhase = GetRunningPhase(pScene);

    // Reported until it's over, also once it stops steering the player: a member's copy may still be behind.
    if (m_reportedScene && (!pScene || pScene->formID != m_reportedScene || !pScene->isPlaying))
        ReportScene(m_reportedScene, CutsceneStateRequest::kSceneOver);

    if (!cPhase || (!aSteered && !m_reportedScene))
        return;

    const auto cNow = std::chrono::steady_clock::now();
    if (m_reportedScene != pScene->formID || m_reportedPhase != *cPhase)
    {
        ReportScene(pScene->formID, *cPhase);
        m_progressPosition = pPlayer->position;
        m_progressTime = cNow;
        return;
    }

    if (!aSteered || FreeMovement::IsPlayerPosed() || glm::distance(glm::vec3(pPlayer->position), glm::vec3(m_progressPosition)) > kProgress)
    {
        m_progressPosition = pPlayer->position;
        m_progressTime = cNow;
    }

    if (cNow - m_progressTime < kStuckTime)
        return;

    ForEachBlockingPackage(
        pScene, *cPhase,
        [&](BGSSceneAction*, Actor* apActor)
        {
            if (apActor == pPlayer)
                PutOnMark(pScene, "the leader got nowhere for a while");
        });
}

void CutsceneService::ReportScene(const uint32_t aFormId, const uint32_t aPhase) noexcept
{
    const bool cIsOver = aPhase == CutsceneStateRequest::kSceneOver;
    // Set first, so that a scene that can't be reported isn't tried every frame.
    m_reportedScene = cIsOver ? 0 : aFormId;
    if (cIsOver)
        m_markScene = 0;
    m_reportedPhase = aPhase;

    auto& modSystem = m_world.GetModSystem();
    PlayerCharacter* pPlayer = PlayerCharacter::Get();

    CutsceneStateRequest request{};
    request.Phase = aPhase;
    request.Position = pPlayer->position;
    if (!modSystem.GetServerModId(aFormId, request.SceneId))
        return;
    if (const TESObjectCELL* pCell = pPlayer->GetParentCellEx())
        modSystem.GetServerModId(pCell->formID, request.CellId);
    if (const TESWorldSpace* pWorldSpace = pPlayer->GetWorldSpace())
        modSystem.GetServerModId(pWorldSpace->formID, request.WorldSpaceId);

    m_transport.Send(request);

    if (cIsOver)
        spdlog::info("[Cutscene] Told the party that scene {:X} is over", aFormId);
    else
        spdlog::info("[Cutscene] Told the party that scene {:X} is in phase {}", aFormId, aPhase);
}

void CutsceneService::OnNotifyCutsceneState(const NotifyCutsceneState& acMessage) noexcept
{
    auto& modSystem = m_world.GetModSystem();
    const uint32_t cSceneId = modSystem.GetGameId(acMessage.SceneId);
    if (!cSceneId || m_world.GetPartyService().IsLeader())
        return;

    if (m_leaderScene.FormId != cSceneId)
    {
        m_leaderScene = {};
        m_leaderScene.FormId = cSceneId;
        m_markScene = 0;
        spdlog::info("[Cutscene] Following the leader's scene {:X}, in phase {}", cSceneId, acMessage.Phase);
    }

    m_leaderScene.PlayerId = acMessage.PlayerId;
    m_leaderScene.Phase = acMessage.Phase;
    m_leaderScene.CellId = acMessage.CellId ? modSystem.GetGameId(acMessage.CellId) : 0;
    m_leaderScene.WorldSpaceId = acMessage.WorldSpaceId ? modSystem.GetGameId(acMessage.WorldSpaceId) : 0;
    m_leaderScene.Position = acMessage.Position;
}

void CutsceneService::UpdateMember() noexcept
{
    m_reportedScene = 0;
    if (!m_leaderScene.FormId)
        return;

    // Someone else leads now and reports their own scene, nobody will say that this one is over.
    if (m_leaderScene.PlayerId != m_world.GetPartyService().GetLeaderPlayerId())
    {
        spdlog::info("[Cutscene] The party has a new leader, no longer following scene {:X}", m_leaderScene.FormId);
        m_leaderScene = {};
        return;
    }

    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    BGSScene* pScene = pPlayer->GetCurrentScene();
    const bool cIsOver = m_leaderScene.Phase == CutsceneStateRequest::kSceneOver;
    if (!pScene || pScene->formID != m_leaderScene.FormId || !pScene->isPlaying)
    {
        // Not playing here yet, or already done. Only a scene still running for the leader can start here in a moment.
        if (cIsOver)
        {
            spdlog::info("[Cutscene] The leader's scene {:X} is over here too", m_leaderScene.FormId);
            m_leaderScene = {};
        }
        return;
    }

    // Loading.
    if (!pPlayer->GetNiNode())
        return;

    if (!cIsOver && !m_leaderScene.Gathered)
        GatherAtLeader();

    if (const auto cPhase = GetRunningPhase(pScene); cPhase && *cPhase < m_leaderScene.Phase)
        CatchUp(pScene);
}

void CutsceneService::GatherAtLeader() noexcept
{
    m_leaderScene.Gathered = true;

    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    const TESWorldSpace* pWorldSpace = pPlayer->GetWorldSpace();
    const TESObjectCELL* pCell = pPlayer->GetParentCellEx();
    const uint32_t cWorldSpaceId = pWorldSpace ? pWorldSpace->formID : 0;

    // Outdoors the cells of one worldspace join up, indoors each is a place of its own.
    const bool cSamePlace = cWorldSpaceId == m_leaderScene.WorldSpaceId && (cWorldSpaceId || (pCell && pCell->formID == m_leaderScene.CellId));
    const float cDistance = glm::distance(glm::vec3(pPlayer->position), glm::vec3(m_leaderScene.Position));
    if (cSamePlace && cDistance <= kFarFromLeader)
    {
        spdlog::info("[Cutscene] Scene {:X} starts here too, {:.0f} units from the leader", m_leaderScene.FormId, cDistance);
        return;
    }

    if (cSamePlace)
        spdlog::info("[Cutscene] Going to the leader for scene {:X}, {:.0f} units away", m_leaderScene.FormId, cDistance);
    else
        spdlog::info("[Cutscene] Going to the leader for scene {:X}, who is somewhere else", m_leaderScene.FormId);

    // The same as the teleport button in the party menu.
    TeleportRequest request{};
    request.PlayerId = static_cast<uint16_t>(m_leaderScene.PlayerId);
    m_transport.Send(request);
}

// The leader's scene is past this phase. Lines and timers still run to their end here, only the walking is cut short.
void CutsceneService::CatchUp(BGSScene* apScene) noexcept
{
    const uint32_t cPhase = apScene->currentPhaseIndex;
    ForEachBlockingPackage(
        apScene, cPhase,
        [&](BGSSceneAction* apAction, Actor* apActor)
        {
            if (apActor == PlayerCharacter::Get())
            {
                if (!PutOnMark(apScene, "the leader's scene went on"))
                    return;

                apAction->SetComplete();
                spdlog::info(
                    "[Cutscene] Scene {:X} phase {}: package {} of the player still isn't done on the mark, counted as done", apScene->formID, cPhase, apAction->GetIndex());
                return;
            }

            // Packages only complete on the game running the NPC's AI. The leader's scene going on means that it's done.
            const ActorExtension* pExtension = apActor ? apActor->GetExtension() : nullptr;
            if (!pExtension || !pExtension->IsRemote())
                return;

            apAction->SetComplete();
            spdlog::info(
                "[Cutscene] Scene {:X} phase {}: package {} of {:X} counts as done, the leader's scene went on", apScene->formID, cPhase, apAction->GetIndex(), apActor->formID);
        });
}

bool CutsceneService::PutOnMark(BGSScene* apScene, const char* acpReason) noexcept
{
    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    const uint32_t cPhase = apScene->currentPhaseIndex;
    const auto cNow = std::chrono::steady_clock::now();

    if (m_markScene == apScene->formID && m_markPhase == cPhase)
        return cNow - m_markTime >= (FreeMovement::IsPlayerPosed() ? kMarkPoseTime : kMarkTime);

    m_markScene = apScene->formID;
    m_markPhase = cPhase;
    m_markTime = cNow;

    const NiPoint3 cBefore = pPlayer->position;
    pPlayer->MoveToPackageLocation();
    const NiPoint3 cAfter = pPlayer->position;
    spdlog::info(
        "[Cutscene] Scene {:X} phase {}: put the player on their mark, {} (from ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}))", apScene->formID, cPhase, acpReason,
        cBefore.x, cBefore.y, cBefore.z, cAfter.x, cAfter.y, cAfter.z);
    return false;
}

void CutsceneService::UpdateWalking(const bool aSteered) noexcept
{
    if (aSteered)
        return StopWalking("the game steers the player");

    const bool cTalking = GameDialogueMenu::IsOpen() || PartyDialogueMenu::Get();
    if (!cTalking && BSInputEnableManager::IsMovementControlsEnabled())
        return StopWalking("controls are back");

    const NiPoint3& cPosition = PlayerCharacter::Get()->position;
    const float cX = cPosition.x - m_originX;
    const float cY = cPosition.y - m_originY;
    const bool cMoved = m_locked && std::sqrt(cX * cX + cY * cY) > kMovedDistance;
    if (!m_locked || cMoved)
    {
        m_locked = true;
        m_originX = cPosition.x;
        m_originY = cPosition.y;
        spdlog::info(
            "[Cutscene] Player {} at ({:.0f}, {:.0f}, {:.0f}), may walk {:.0f} units around it",
            cMoved     ? "moved by the game"
            : cTalking ? "in a conversation"
                       : "locked in place",
            cPosition.x, cPosition.y, cPosition.z, kWalkRadius);
    }

    // Enderal's NPCs who walk up to the player to talk run the ForceGreet package (3C1C4). It only stays in its talking part
    // while they're within a set distance of the player, for most 300 units, for some 64. Walking out of that made Aixon (3B8E7
    // in MQ05, 68 units) end the talk and start it again from the top. So the player gets no further from them than they were
    // when it began.
    std::optional<FreeMovement::Area> nearGreeter;
    const uint32_t cGreeterId = GameDialogueMenu::IsOpen() ? m_greeterFormId.load() : 0;
    const Actor* pGreeter = cGreeterId ? Cast<Actor>(TESForm::GetById(cGreeterId)) : nullptr;
    if (pGreeter && MenuTopicManager::IsPlayerDialogueSpeaker(pGreeter))
    {
        if (m_greeterDistance == 0.f)
        {
            m_greeterDistance = std::max(glm::distance(glm::vec2(cPosition.x, cPosition.y), glm::vec2(pGreeter->position.x, pGreeter->position.y)), 1.f);
            spdlog::info("[Cutscene] {:X} walked up to the player, who stays within {:.0f} units of them", cGreeterId, m_greeterDistance);
        }
        nearGreeter = FreeMovement::Area{pGreeter->position.x, pGreeter->position.y, m_greeterDistance};
    }
    else
    {
        m_greeterDistance = 0.f;
    }

    // The origin stays while something holds the player for a moment, like an idle.
    const bool cCanWalk = !PartyDialogue::IsOwnMenuOpen() && FreeMovement::CanPlayerWalk();
    if (cCanWalk)
        FreeMovement::Allow({m_originX, m_originY, kWalkRadius}, nearGreeter);
    else
        FreeMovement::Disallow();

    if (std::exchange(m_walking, cCanWalk) != cCanWalk)
        spdlog::info("[Cutscene] Walking while locked: {}", cCanWalk ? "on" : "off (own menu, seated, down, other camera or an animation)");
}

void CutsceneService::StopWalking(const char* acpReason) noexcept
{
    FreeMovement::Disallow();
    m_walking = false;
    m_greeterDistance = 0.f;
    if (std::exchange(m_locked, false))
        spdlog::info("[Cutscene] No longer walking while locked: {}", acpReason);
}

void CutsceneService::HideParty() noexcept
{
    if (!m_hidingParty.exchange(true))
        spdlog::info("[Cutscene] The game steers the player, hiding the party");

    const auto& cMembers = m_world.GetPartyService().GetPartyMembers();

    auto view = m_world.view<PlayerComponent, RemoteComponent, FormIdComponent>();
    for (const auto entity : view)
    {
        if (std::find(cMembers.begin(), cMembers.end(), view.get<PlayerComponent>(entity).Id) == cMembers.end())
            continue;

        const uint32_t cFormId = view.get<FormIdComponent>(entity).Id;
        Actor* pActor = Cast<Actor>(TESForm::GetById(cFormId));
        NiNode* pNode = pActor ? pActor->GetNiNode() : nullptr;
        if (!pNode)
            continue;

        // Every frame: the game loads the copy's 3D again now and then, and may show it itself.
        const bool cIsNew = m_hidden.find(cFormId) == m_hidden.end();
        HiddenCopy& copy = m_hidden[cFormId];
        if ((pNode->flags & kNotDrawn) == 0)
        {
            pNode->flags |= kNotDrawn;
            copy.Drawn = true;
        }

        auto* pController = pActor->currentProcess ? pActor->currentProcess->GetCharController() : nullptr;
        if (pController && pController->SetCollides(false))
            copy.Collides = true;

        if (cIsNew)
            spdlog::info("[Cutscene] Hid player copy {:X}, collision {}", cFormId, copy.Collides ? "off" : "unchanged");
    }
}

void CutsceneService::ShowParty() noexcept
{
    for (const auto& [cFormId, cCopy] : m_hidden)
        ShowCopy(cFormId, cCopy);

    spdlog::info("[Cutscene] The game let go of the player, {} player copies shown again", m_hidden.size());
    m_hidden.clear();
    m_hidingParty = false;
}

void CutsceneService::ShowCopy(const uint32_t aFormId, const HiddenCopy& acCopy) noexcept
{
    // Gone if that player left meanwhile, and the game may have given the id to someone else.
    Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId));
    if (!pActor || !pActor->GetExtension()->IsRemotePlayer())
        return;

    if (NiNode* pNode = pActor->GetNiNode(); pNode && acCopy.Drawn)
        pNode->flags &= ~kNotDrawn;

    auto* pController = pActor->currentProcess ? pActor->currentProcess->GetCharController() : nullptr;
    if (pController && acCopy.Collides)
        pController->SetCollides(true);
}
