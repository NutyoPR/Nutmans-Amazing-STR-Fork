#pragma once

#include "Message.h"

#include <Structs/GameId.h>
#include <Structs/Vector3_NetQuantize.h>

/**
 * The party leader's CutsceneStateRequest, relayed to the rest of the party.
 */
struct NotifyCutsceneState final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyCutsceneState;

    NotifyCutsceneState()
        : ServerMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const NotifyCutsceneState& acRhs) const noexcept
    {
        return GetOpcode() == acRhs.GetOpcode() && PlayerId == acRhs.PlayerId && SceneId == acRhs.SceneId && Phase == acRhs.Phase && CellId == acRhs.CellId &&
               WorldSpaceId == acRhs.WorldSpaceId && Position == acRhs.Position;
    }

    // The leader whose scene it is.
    uint32_t PlayerId{};
    GameId SceneId{};
    uint32_t Phase{};
    GameId CellId{};
    GameId WorldSpaceId{};
    Vector3_NetQuantize Position{};
};
