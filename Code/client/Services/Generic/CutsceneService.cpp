#include <Services/CutsceneService.h>

#include <Services/PartyDialogueCommon.h>
#include <Services/PartyService.h>
#include <Services/TransportService.h>

#include <Events/UpdateEvent.h>

#include <AI/AIProcess.h>
#include <AI/Movement/FreeMovement.h>
#include <AI/Movement/PlayerControls.h>
#include <Havok/bhkCharacterController.h>
#include <Interface/Menus/DialogueMenu.h>
#include <Interface/Menus/PartyDialogueMenu.h>
#include <NetImmerse/NiNode.h>
#include <PlayerCharacter.h>
#include <World.h>

#include <cmath>

namespace
{
// How far the player may walk from where they were locked, in game units (about 1.8 m).
constexpr float kWalkRadius = 128.f;
// Further out than walking gets them: the game moved the player, who starts over from there.
constexpr float kMovedDistance = kWalkRadius + 64.f;

constexpr uint32_t kNotDrawn = 1;
} // namespace

CutsceneService::CutsceneService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&CutsceneService::OnUpdate>(this);
}

void CutsceneService::OnUpdate(const UpdateEvent&) noexcept
{
    const bool cInParty = m_world.GetTransport().IsOnline() && m_world.GetPartyService().IsInParty() && PlayerCharacter::Get();
    const bool cSteered = cInParty && FreeMovement::IsPlayerAIDriven();

    if (cSteered)
        HideParty();
    else if (m_hidingParty)
        ShowParty();

    if (cInParty)
        UpdateWalking(cSteered);
    else
        StopWalking("no party");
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

    // The origin stays while something holds the player for a moment, like an idle.
    const bool cCanWalk = !PartyDialogue::IsOwnMenuOpen() && FreeMovement::CanPlayerWalk();
    if (cCanWalk)
        FreeMovement::Allow(m_originX, m_originY, kWalkRadius);
    else
        FreeMovement::Disallow();

    if (std::exchange(m_walking, cCanWalk) != cCanWalk)
        spdlog::info("[Cutscene] Walking while locked: {}", cCanWalk ? "on" : "off (own menu, seated, down, other camera or an animation)");
}

void CutsceneService::StopWalking(const char* acpReason) noexcept
{
    FreeMovement::Disallow();
    m_walking = false;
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
    // Gone if that player left meanwhile.
    Actor* pActor = Cast<Actor>(TESForm::GetById(aFormId));
    if (!pActor)
        return;

    if (NiNode* pNode = pActor->GetNiNode(); pNode && acCopy.Drawn)
        pNode->flags &= ~kNotDrawn;

    auto* pController = pActor->currentProcess ? pActor->currentProcess->GetCharController() : nullptr;
    if (pController && acCopy.Collides)
        pController->SetCollides(true);
}
