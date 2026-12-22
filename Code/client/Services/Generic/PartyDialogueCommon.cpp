#include <Services/PartyDialogueCommon.h>

#include <Services/OverlayService.h>
#include <Services/PartyService.h>

#include <Actor.h>
#include <PlayerCharacter.h>
#include <Forms/TESObjectCELL.h>
#include <Games/Misc/MenuTopicManager.h>
#include <Interface/UI.h>
#include <World.h>

namespace
{
// Menus of the player's own that keep them out of the leader's conversation while open. All of them are in the game's
// string table under these names.
constexpr const char* kOwnMenus[] = {"BarterMenu", "GiftMenu",     "Training Menu", "ContainerMenu", "InventoryMenu", "MagicMenu",       "Lockpicking Menu",
                                     "Book Menu",  "Journal Menu", "MapMenu",       "Console",       "Loading Menu",  "Sleep/Wait Menu", "Crafting Menu",
                                     "TweenMenu",  "StatsMenu",    "FavoritesMenu", "LevelUp Menu",  "RaceSex Menu",  "MessageBoxMenu"};
} // namespace

namespace PartyDialogue
{
HookTimer::~HookTimer() noexcept
{
    const uint64_t cUs = ElapsedUs(m_start);
    ++m_stats.HookCalls;
    m_stats.HookTotalUs += cUs;
    m_stats.HookMaxUs = std::max(m_stats.HookMaxUs, cUs);
}

uint64_t ElapsedMs(const Clock::time_point aSince) noexcept
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - aSince).count());
}

uint64_t ElapsedUs(const Clock::time_point aSince) noexcept
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - aSince).count());
}

bool Contains(const Vector<uint32_t>& acIds, const uint32_t aId) noexcept
{
    return std::find(acIds.begin(), acIds.end(), aId) != acIds.end();
}

String JoinIds(const Vector<uint32_t>& acIds) noexcept
{
    String text;
    for (const uint32_t cId : acIds)
    {
        if (!text.empty())
            text += ",";
        text += std::to_string(cId).c_str();
    }
    return text;
}

bool IsSameTopicList(const Vector<DialogueTopic>& acLhs, const Vector<DialogueTopic>& acRhs) noexcept
{
    if (acLhs.size() != acRhs.size())
        return false;

    for (size_t i = 0; i < acLhs.size(); ++i)
    {
        const auto& cLhs = acLhs[i];
        const auto& cRhs = acRhs[i];
        if (cLhs.Text != cRhs.Text || cLhs.Index != cRhs.Index || cLhs.IsNew != cRhs.IsNew)
            return false;
    }

    return true;
}

const char* GetName(const Actor* apActor) noexcept
{
    const char* pName = apActor && apActor->baseForm ? apActor->baseForm->GetName() : nullptr;
    return pName && *pName ? pName : "them";
}

String GetPlayerName(World& aWorld, const uint32_t aPlayerId, const uint32_t aLocalId) noexcept
{
    if (const String* pName = aWorld.GetPartyService().GetKnownName(aPlayerId))
        return *pName;

    // The player list leaves out the local player; the server knows them by their character's name.
    if (aPlayerId == aLocalId)
    {
        if (const PlayerCharacter* pPlayer = PlayerCharacter::Get(); pPlayer && pPlayer->baseForm)
        {
            const char* pName = pPlayer->baseForm->GetName();
            if (pName && *pName)
                return pName;
        }
    }

    return fmt::format("Player {}", aPlayerId).c_str();
}

std::optional<uint32_t> FindServerId(World& aWorld, const uint32_t aFormId) noexcept
{
    const auto view = aWorld.view<FormIdComponent>();
    for (const auto entity : view)
    {
        if (view.get<FormIdComponent>(entity).Id == aFormId)
            return Utils::GetServerId(entity);
    }

    return std::nullopt;
}

const Actor* FindConversationSpeaker() noexcept
{
    const MenuTopicManager* pManager = MenuTopicManager::Get();
    if (!pManager || !pManager->menuOpen || !pManager->speaker)
        return nullptr;

    return Cast<Actor>(TESObjectREFR::GetByHandle(pManager->speaker.handle.iBits));
}

// Outdoors cells are 4096-unit squares, so a player next to the NPC can be in the next cell: the worldspace is what
// has to match. Indoors one cell can hold several floors, so the height is limited as well.
bool IsInRange(const Actor* apSpeaker, const Actor* apPlayer) noexcept
{
    if (!apSpeaker || !apPlayer)
        return false;

    TESObjectCELL* pSpeakerCell = apSpeaker->GetParentCellEx();
    TESObjectCELL* pPlayerCell = apPlayer->GetParentCellEx();
    if (!pSpeakerCell || !pPlayerCell)
        return false;

    const bool cSpeakerInterior = pSpeakerCell->cellFlags & 1;
    const bool cPlayerInterior = pPlayerCell->cellFlags & 1;
    if (cSpeakerInterior != cPlayerInterior)
        return false;

    const float cDeltaX = apSpeaker->position.x - apPlayer->position.x;
    const float cDeltaY = apSpeaker->position.y - apPlayer->position.y;
    const float cDeltaZ = apSpeaker->position.z - apPlayer->position.z;

    if (cSpeakerInterior)
    {
        if (pSpeakerCell != pPlayerCell || std::abs(cDeltaZ) > kInteriorHeightLimit)
            return false;
    }
    else if (apSpeaker->GetWorldSpace() != apPlayer->GetWorldSpace())
    {
        return false;
    }

    return cDeltaX * cDeltaX + cDeltaY * cDeltaY + cDeltaZ * cDeltaZ <= kRange * kRange;
}

bool IsOwnMenuOpen() noexcept
{
    // Leaked on purpose: static BSFixedStrings would be released after the game's string cache at exit.
    static const auto* s_pNames = []()
    {
        auto* pNames = new Vector<BSFixedString>();
        pNames->reserve(std::size(kOwnMenus));
        for (const char* pName : kOwnMenus)
            pNames->emplace_back(pName);
        return pNames;
    }();

    const UI* pUI = UI::Get();
    return pUI && std::any_of(s_pNames->begin(), s_pNames->end(), [pUI](const BSFixedString& acName) { return pUI->GetMenuOpen(acName); });
}

bool IsLocalPlayerBusy() noexcept
{
    static const auto* s_pDialogueMenu = new BSFixedString("Dialogue Menu");

    if (const MenuTopicManager* pManager = MenuTopicManager::Get(); pManager && pManager->menuOpen)
        return true;

    const UI* pUI = UI::Get();
    return (pUI && pUI->GetMenuOpen(*s_pDialogueMenu)) || IsOwnMenuOpen();
}

void PostToChat(World& aWorld, const Vector<String>& acLines) noexcept
{
    auto& overlay = aWorld.GetOverlayService();
    for (const auto& cLine : acLines)
        overlay.SendSystemMessage(std::string(cLine.c_str(), cLine.size()));
}
} // namespace PartyDialogue
