#pragma once

#include "Message.h"

#include <Structs/GameId.h>
#include <Structs/Vector3_NetQuantize.h>

/**
 * Sent by the party leader while a scene of the game steers their character: when it starts, each time it moves to another
 * phase, and when it's over. The members keep their own copy of the scene in step with it.
 */
struct CutsceneStateRequest final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kCutsceneStateRequest;

    // The phase of a scene that is over.
    static constexpr uint32_t kSceneOver = UINT32_MAX;

    CutsceneStateRequest()
        : ClientMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const CutsceneStateRequest& acRhs) const noexcept
    {
        return GetOpcode() == acRhs.GetOpcode() && SceneId == acRhs.SceneId && Phase == acRhs.Phase && CellId == acRhs.CellId && WorldSpaceId == acRhs.WorldSpaceId &&
               Position == acRhs.Position;
    }

    GameId SceneId{};
    uint32_t Phase{};
    // Where the leader is. WorldSpaceId is empty indoors.
    GameId CellId{};
    GameId WorldSpaceId{};
    Vector3_NetQuantize Position{};
};
