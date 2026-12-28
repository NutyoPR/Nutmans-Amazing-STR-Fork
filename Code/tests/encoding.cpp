#include <TiltedCore/Stl.hpp>
#include <TiltedCore/Allocator.hpp>
#include <TiltedCore/Buffer.hpp>
#include <TiltedCore/Serialization.hpp>

#include <optional>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "StringCache.h"
#include "Messages/StringCacheUpdate.h"

#include <catch2/catch.hpp>

#include <Messages/ClientMessageFactory.h>
#include <Messages/ServerMessageFactory.h>
#include <Messages/ModMessage.h>
#include <Messages/NotifyActorValueChanges.h>
#include <Messages/NotifyHealthChangeBroadcast.h>
#include <Messages/RequestActorMaxValueChanges.h>
#include <Messages/RequestDeathStateChange.h>
#include <Structs/Vector2_NetQuantize.h>

#include <TiltedCore/Math.hpp>
#include <TiltedCore/Platform.hpp>

#include <cmath>
#include <limits>

using namespace TiltedPhoques;

TEST_CASE("Encoding factory", "[encoding.factory]")
{
    Buffer buff(1000);

    {
        AuthenticationRequest request;
        request.Token = "TesSt";

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<AuthenticationRequest>(std::move(pMessage));
        REQUIRE(pRequest->Token == request.Token);
    }

    {
        PartyAcceptInviteRequest request;
        request.InviterId = 123456;

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<PartyAcceptInviteRequest>(std::move(pMessage));
        REQUIRE(pRequest->InviterId == request.InviterId);
    }

    {
        PlayerPerksRequest request;
        request.Perks.push_back(PlayerPerk{GameId(1, 0x581f8), 1});
        request.Perks.push_back(PlayerPerk{GameId(0xFE012, 0x805), 3});

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<PlayerPerksRequest>(std::move(pMessage));
        REQUIRE(pRequest->Perks == request.Perks);
    }

    {
        NotifyPlayerPerks notify;
        notify.PlayerId = 1234;
        notify.Perks.push_back(PlayerPerk{GameId(1, 0x581f9), 2});

        Buffer::Writer writer(&buff);
        notify.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyPlayerPerks>(std::move(pMessage));
        REQUIRE(pNotify->PlayerId == notify.PlayerId);
        REQUIRE(pNotify->Perks == notify.Perks);
    }

    {
        RequestPlayerHit request;
        request.HitteeId = 0x1234;
        request.AttackerId = 0x5678;
        request.WeaponId = GameId(1, 0x12eb7);
        request.Damage = 42.5f;
        request.Flags = 1 << 16;

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<RequestPlayerHit>(std::move(pMessage));
        REQUIRE(*pRequest == request);
    }

    {
        NotifyPlayerHit notify;
        notify.HitteeId = 0x1234;
        notify.AttackerId = 0;
        notify.Damage = 7.25f;
        notify.Flags = (1 << 14) | (1 << 17);

        Buffer::Writer writer(&buff);
        notify.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyPlayerHit>(std::move(pMessage));
        REQUIRE(*pNotify == notify);
    }

    {
        RequestPvpAggression request;
        request.HitteeId = 0x4321;

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<RequestPvpAggression>(std::move(pMessage));
        REQUIRE(*pRequest == request);
    }

    {
        NotifyPvpAggression notify;
        notify.AttackerPlayerId = 3;

        Buffer::Writer writer(&buff);
        notify.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyPvpAggression>(std::move(pMessage));
        REQUIRE(*pNotify == notify);
    }

    {
        // Every field set, including a selected index of -1, which is sent shifted by one.
        DialogueSnapshot snapshot;
        snapshot.InConversation = true;
        snapshot.SpeakerId = 0x1234;
        snapshot.SpeakerName = "Jespar";
        snapshot.LineSeq = 7;
        snapshot.Line = "Watch your step.";
        snapshot.VoiceReady = true;
        snapshot.TurnSeq = 3;
        snapshot.Topics.push_back({"Who are you?", 0, true, {1, 3}, {2}});
        snapshot.Topics.push_back({"What do you sell?", 4, false, {}, {}});
        snapshot.SelectedIndex = -1;
        snapshot.ListShown = true;
        snapshot.Participants = {1, 2, 3};
        snapshot.TopicVoters = {1, 3};
        snapshot.SkipVoters = {2};
        snapshot.PickSeq = 5;
        snapshot.PickedIndex = 4;
        snapshot.PickShown = true;
        snapshot.IdlePlayers = {3};
        snapshot.Notices = {"Nutyos picked \"Who are you?\" (1/3).", "Buttman wants to skip (1/3)."};

        DialogueSnapshotRequest request;
        request.Snapshot = snapshot;

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<DialogueSnapshotRequest>(std::move(pMessage));
        REQUIRE(*pRequest == request);
        // Not compared by ==, so checked on their own.
        REQUIRE(pRequest->Snapshot.Notices == snapshot.Notices);

        NotifyDialogueSnapshot notify;
        notify.PlayerId = 2;
        notify.Snapshot = snapshot;
        notify.Snapshot.SelectedIndex = 1;

        Buffer::Writer notifyWriter(&buff);
        notify.Serialize(notifyWriter);

        Buffer::Reader notifyReader(&buff);

        const ServerMessageFactory serverFactory;
        auto pServerMessage = serverFactory.Extract(notifyReader);

        REQUIRE(pServerMessage);
        REQUIRE(pServerMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyDialogueSnapshot>(std::move(pServerMessage));
        REQUIRE(*pNotify == notify);
    }

    {
        DialogueVoteRequest request;
        request.VoteKind = DialogueVoteRequest::kSkip;
        request.Seq = 12;
        request.Value = 0x1234;

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<DialogueVoteRequest>(std::move(pMessage));
        REQUIRE(*pRequest == request);
    }

    {
        NotifyDialogueVote notify;
        notify.PlayerId = 3;
        notify.VoteKind = DialogueVoteRequest::kTopic;
        notify.Seq = 4;
        notify.Value = 9;

        Buffer::Writer writer(&buff);
        notify.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyDialogueVote>(std::move(pMessage));
        REQUIRE(*pNotify == notify);
    }

    {
        CutsceneStateRequest request;
        request.SceneId = GameId(2, 0x98543);
        request.Phase = CutsceneStateRequest::kSceneOver;
        request.CellId = GameId(1, 0x1234);
        request.WorldSpaceId = GameId(1, 0x3C);
        request.Position.x = -76149.f;
        request.Position.y = 5185.f;
        request.Position.z = 3874.f;

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<CutsceneStateRequest>(std::move(pMessage));
        REQUIRE(*pRequest == request);
    }

    {
        NotifyCutsceneState notify;
        notify.PlayerId = 2;
        notify.SceneId = GameId(2, 0x98543);
        notify.Phase = 7;
        notify.CellId = GameId(1, 0x1234);
        notify.Position.x = -700.f;
        notify.Position.y = 1637.f;
        notify.Position.z = 3088.f;

        Buffer::Writer writer(&buff);
        notify.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyCutsceneState>(std::move(pMessage));
        REQUIRE(*pNotify == notify);
    }

    {
        DropItemRequest request;
        request.LocalId = 0xFF001234;
        request.Item.BaseId = GameId(0, 0x12EB7);
        request.Item.Count = 3;
        request.Item.ExtraHealth = 1.5f;
        request.CellId = GameId(0, 0x3C);
        request.WorldSpaceId = GameId(0, 0x3C);
        request.Transform.Position = glm::vec3(1234.f, -5678.f, 90.f);
        request.Transform.Rotation = glm::vec3(0.1f, -0.2f, 3.1f);

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<DropItemRequest>(std::move(pMessage));
        REQUIRE(*pRequest == request);
    }

    {
        NotifyDroppedItemsSpawn notify;

        DroppedItemData item{};
        item.ServerId = 42;
        item.Item.BaseId = GameId(0, 0xF);
        item.Item.Count = 100;
        item.CellId = GameId(0, 0x165A7);
        item.Transform.Position = glm::vec3(-12.f, 34.f, -56.f);
        item.Transform.Rotation = glm::vec3(0.f, 0.f, 1.5f);
        item.IsAtRest = true;
        notify.Items.push_back(item);

        item.ServerId = 43;
        item.IsAtRest = false;
        notify.Items.push_back(item);

        Buffer::Writer writer(&buff);
        notify.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyDroppedItemsSpawn>(std::move(pMessage));
        REQUIRE(*pNotify == notify);
    }

    {
        DroppedItemMoveRequest request;
        request.Move.ServerId = 0x1234;
        request.Move.Transform.Position = glm::vec3(-100.f, 200.f, -300.f);
        request.Move.Transform.Rotation = glm::vec3(1.f, 2.f, 3.f);
        request.Move.IsAtRest = true;

        Buffer::Writer writer(&buff);
        request.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == request.GetOpcode());

        auto pRequest = CastUnique<DroppedItemMoveRequest>(std::move(pMessage));
        REQUIRE(*pRequest == request);
    }

    {
        NotifyDroppedItemsRemove notify;
        notify.ServerIds = {1, 0x12345, 0xFFFFFFFF};

        Buffer::Writer writer(&buff);
        notify.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == notify.GetOpcode());

        auto pNotify = CastUnique<NotifyDroppedItemsRemove>(std::move(pMessage));
        REQUIRE(*pNotify == notify);
    }
}

TEST_CASE("Static structures", "[encoding.static]")
{
    GIVEN("GameId")
    {
        GameId sendObjects, recvObjects;
        sendObjects.ModId = 1456987;
        sendObjects.BaseId = 0x789654;

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendObjects.Serialize(writer);

            Buffer::Reader reader(&buff);
            recvObjects.Deserialize(reader);

            REQUIRE(sendObjects == recvObjects);
        }
    }

    GIVEN("Vector3_NetQuantize")
    {
        Vector3_NetQuantize sendObjects, recvObjects;
        sendObjects.x = 142.56f;
        sendObjects.y = 45687.7f;
        sendObjects.z = -142.56f;

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendObjects.Serialize(writer);

            Buffer::Reader reader(&buff);
            recvObjects.Deserialize(reader);

            REQUIRE(sendObjects == recvObjects);
        }
    }

    GIVEN("Vector3_NetQuantize keeps a walking actor's speed even")
    {
        const auto roundTrip = [](const glm::vec3& acPosition)
        {
            Vector3_NetQuantize sent, received;
            sent = acPosition;

            Buffer buff(1000);
            Buffer::Writer writer(&buff);
            sent.Serialize(writer);
            REQUIRE(writer.Size() == 9);

            Buffer::Reader reader(&buff);
            received.Deserialize(reader);
            return glm::vec3(received);
        };

        // 80 units a second, 60 snapshots a second
        constexpr float cStep = 80.f / 60.f;
        for (int i = 0; i < 1000; ++i)
        {
            // Through zero, where cutting off the fraction would round the other way
            const float cPosition = -600.f + cStep * static_cast<float>(i);
            const float cShownStep = roundTrip({cPosition + cStep, 0.f, 0.f}).x - roundTrip({cPosition, 0.f, 0.f}).x;
            REQUIRE(std::abs(cShownStep - cStep) <= 0.126f);
        }

        const glm::vec3 cFar = roundTrip({233472.1f, -233472.1f, 5e9f});
        REQUIRE(std::abs(cFar.x - 233472.1f) <= 0.07f);
        REQUIRE(std::abs(cFar.y + 233472.1f) <= 0.07f);
        // Held at the edge, not wrapped around to the other side of the world
        REQUIRE(cFar.z > 1000000.f);
        REQUIRE(roundTrip({std::numeric_limits<float>::quiet_NaN(), 0.f, 0.f}).x == 0.f);
    }

    GIVEN("Vector2_NetQuantize")
    {
        Vector2_NetQuantize sendObjects, recvObjects;
        sendObjects.x = 1000.89f;
        sendObjects.y = -485632.75f;

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendObjects.Serialize(writer);

            Buffer::Reader reader(&buff);
            recvObjects.Deserialize(reader);

            REQUIRE(sendObjects == recvObjects);
        }
    }

    GIVEN("Rotator2_NetQuantize")
    {
        Rotator2_NetQuantize sendObjects, recvObjects;
        sendObjects.x = 1.89f;
        sendObjects.y = TiltedPhoques::Pi * 2.0f;

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendObjects.Serialize(writer);

            Buffer::Reader reader(&buff);
            recvObjects.Deserialize(reader);

            REQUIRE(sendObjects == recvObjects);
        }
    }

    GIVEN("Rotator2_NetQuantize needing wrap")
    {
        // This test is a bit dangerous as floating errors can lead to sendObjects != recvObjects but the difference is minuscule so we don't care abut such cases
        Rotator2_NetQuantize sendObjects, recvObjects;
        sendObjects.x = -1.87f;
        sendObjects.y = static_cast<float>(TiltedPhoques::Pi) * 18.0f + 3.6f;

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendObjects.Serialize(writer);

            Buffer::Reader reader(&buff);
            recvObjects.Deserialize(reader);

            REQUIRE(sendObjects == recvObjects);
        }
    }
}

TEST_CASE("Differential structures", "[encoding.differential]")
{
    GIVEN("Full ActionEvent")
    {
        ActionEvent sendAction, recvAction;

        sendAction.ActionId = 42;
        sendAction.State1 = 6547;
        sendAction.Tick = 48;
        sendAction.ActorId = 12345678;
        sendAction.EventName = "test";
        sendAction.IdleId = 87964;
        sendAction.State2 = 8963;
        sendAction.TargetEventName = "toast";
        sendAction.TargetId = 963741;
        sendAction.Type = 4;

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendAction.GenerateDifferential(recvAction, writer);

            Buffer::Reader reader(&buff);
            recvAction.ApplyDifferential(reader);

            REQUIRE(sendAction == recvAction);
        }

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendAction.EventName = "Plot twist !";

            sendAction.GenerateDifferential(recvAction, writer);

            Buffer::Reader reader(&buff);
            recvAction.ApplyDifferential(reader);

            REQUIRE(sendAction == recvAction);
        }
    }

    GIVEN("A single cached event name")
    {
        ActionEvent sendAction, recvAction;

        TP_UNUSED(StringCache::Get().Add("test"))

        sendAction.ActionId = 42;
        sendAction.State1 = 6547;
        sendAction.Tick = 48;
        sendAction.ActorId = 12345678;
        sendAction.EventName = "test";
        sendAction.IdleId = 87964;
        sendAction.State2 = 8963;
        sendAction.TargetEventName = "toast";
        sendAction.TargetId = 963741;
        sendAction.Type = 4;

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendAction.GenerateDifferential(recvAction, writer);

            Buffer::Reader reader(&buff);
            recvAction.ApplyDifferential(reader);

            REQUIRE(sendAction == recvAction);
        }

        {
            Buffer buff(1000);
            Buffer::Writer writer(&buff);

            sendAction.EventName = "Plot twist !";

            sendAction.GenerateDifferential(recvAction, writer);

            Buffer::Reader reader(&buff);
            recvAction.ApplyDifferential(reader);

            REQUIRE(sendAction == recvAction);
        }
    }

    GIVEN("Full Mods")
    {
        Mods sendMods, recvMods;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);

        sendMods.ModList.push_back({"Hello", 42});
        sendMods.ModList.push_back({"Hi", 14});
        sendMods.ModList.push_back({"Test", 8});
        sendMods.ModList.push_back({"Toast", 49});

        sendMods.Serialize(writer);

        Buffer::Reader reader(&buff);
        recvMods.Deserialize(reader);

        REQUIRE(sendMods == recvMods);
    }

    GIVEN("AnimationVariables")
    {
        AnimationVariables vars, recvVars;
 
        vars.Booleans.resize(76);
        String testString("\xDE\xAD\xBE\xEF"
                          "\xDE\xAD\xBE\xEF\x76\xB");
        vars.String_to_VectorBool(testString, vars.Booleans);

        vars.Floats.push_back(1.f);
        vars.Floats.push_back(7.f);
        vars.Floats.push_back(12.f);
        vars.Floats.push_back(0.f);
        vars.Floats.push_back(145.f);
        vars.Floats.push_back(100.f);
        vars.Floats.push_back(-1.f);

        vars.Integers.push_back(0);
        vars.Integers.push_back(12000);
        vars.Integers.push_back(06);
        vars.Integers.push_back(7778);
        vars.Integers.push_back(41104539);

        Buffer buff(1000);
        {
            Buffer::Writer writer(&buff);

            vars.GenerateDiff(recvVars, writer);

            Buffer::Reader reader(&buff);
            recvVars.ApplyDiff(reader);

            REQUIRE(vars.Booleans == recvVars.Booleans);
            REQUIRE(vars.Floats == recvVars.Floats);
            REQUIRE(vars.Integers == recvVars.Integers);
        }

        vars.Booleans.resize(33);
        vars.Booleans[16] = false;
        vars.Booleans[17] = false;
        vars.Booleans[18] = false;
        vars.Booleans[19] = false;
        vars.Floats[3] = 42.f;
        vars.Integers[0] = 18;
        vars.Integers[3] = 0;

        {
            Buffer::Writer writer(&buff);

            vars.GenerateDiff(recvVars, writer);

            Buffer::Reader reader(&buff);
            recvVars.ApplyDiff(reader);

            REQUIRE(vars.Booleans == recvVars.Booleans);
            REQUIRE(vars.Floats == recvVars.Floats);
            REQUIRE(vars.Integers == recvVars.Integers);
        }

        // A size change restarts from zeros on both sides, so zeros are left out and the old values must not survive
        vars.Floats.push_back(0.f);
        vars.Floats[1] = 0.f;
        vars.Integers.push_back(0);
        vars.Integers[1] = 0;

        {
            Buffer::Writer writer(&buff);

            vars.GenerateDiff(recvVars, writer);

            Buffer::Reader reader(&buff);
            recvVars.ApplyDiff(reader);

            REQUIRE(vars.Booleans == recvVars.Booleans);
            REQUIRE(vars.Floats == recvVars.Floats);
            REQUIRE(vars.Integers == recvVars.Integers);
        }
    }
}

TEST_CASE("Packets", "[encoding.packets]")
{
    SECTION("AuthenticationRequest")
    {
        Buffer buff(1000);

        AuthenticationRequest sendMessage, recvMessage;
        sendMessage.Token = "TesSt";
        sendMessage.UserMods.ModList.push_back({"Hello", 42});
        sendMessage.UserMods.ModList.push_back({"Hi", 14});
        sendMessage.UserMods.ModList.push_back({"Test", 8});
        sendMessage.UserMods.ModList.push_back({"Toast", 49});

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        recvMessage.DeserializeRaw(reader);

        REQUIRE(sendMessage == recvMessage);
    }

    SECTION("RequestTimeSkip")
    {
        Buffer buff(1000);

        RequestTimeSkip sendMessage, recvMessage;
        sendMessage.Hours = 7.5f;

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        recvMessage.DeserializeRaw(reader);

        REQUIRE(sendMessage == recvMessage);
    }

    SECTION("NotifyTimeSkip")
    {
        Buffer buff(1000);

        NotifyTimeSkip sendMessage, recvMessage;
        sendMessage.Hours = 7.5f;
        sendMessage.ReadyCount = 1;
        sendMessage.RequiredCount = 2;

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        recvMessage.DeserializeRaw(reader);

        REQUIRE(sendMessage == recvMessage);
    }

    SECTION("AuthenticationResponse")
    {
        Buffer buff(1000);

        AuthenticationResponse sendMessage, recvMessage;
        sendMessage.Type = AuthenticationResponse::ResponseType::kAccepted;
        sendMessage.UserMods.ModList.push_back({"Hello", 42});
        sendMessage.UserMods.ModList.push_back({"Hi", 14});
        sendMessage.UserMods.ModList.push_back({"Test", 8});
        sendMessage.UserMods.ModList.push_back({"Toast", 49});

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        recvMessage.DeserializeRaw(reader);

        REQUIRE(sendMessage == recvMessage);
    }

    SECTION("AssignCharacterRequest")
    {
        Buffer buff(1000);

        ActionEvent sendAction;
        sendAction.ActionId = 42;
        sendAction.State1 = 6547;
        sendAction.Tick = 48;
        sendAction.ActorId = 12345678;
        sendAction.EventName = "test";
        sendAction.IdleId = 87964;
        sendAction.State2 = 8963;
        sendAction.TargetEventName = "toast";
        sendAction.TargetId = 963741;
        sendAction.Type = 4;

        AssignCharacterRequest sendMessage, recvMessage;
        sendMessage.Cookie = 14523698;
        sendMessage.AppearanceBuffer = "toto";
        sendMessage.CellId.BaseId = 45;
        sendMessage.FormId.ModId = 48;
        sendMessage.ReferenceId.BaseId = 456799;
        sendMessage.ReferenceId.ModId = 4079;
        sendMessage.LatestAction = sendAction;
        sendMessage.Position.x = -452.4f;
        sendMessage.Position.y = 452.4f;
        sendMessage.Position.z = 125452.4f;
        sendMessage.Rotation.x = -1.87f;
        sendMessage.Rotation.y = 45.35f;

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        recvMessage.DeserializeRaw(reader);

        REQUIRE(sendMessage == recvMessage);
    }

    GIVEN("ClientReferencesMoveRequest")
    {
        ClientReferencesMoveRequest sendMessage, recvMessage;
        sendMessage.Tick = 1712345678901;
        auto& move = sendMessage.Updates[1];
        move.Position.x = 1234.5f;
        move.Direction = 0.75f;
        move.HasLookAt = true;
        move.LookDirection.x = -1.87f;
        move.LookDirection.y = 45.35f;

        AnimationVariables vars;
        vars.Booleans.resize(76);
        String testString("\xDE\xAD\xBE\xEF\x76\xB");
        vars.String_to_VectorBool(testString, vars.Booleans);

        vars.Floats.push_back(1.f);
        vars.Floats.push_back(7.f);
        vars.Floats.push_back(12.f);
        vars.Floats.push_back(0.f);
        vars.Floats.push_back(145.f);
        vars.Floats.push_back(100.f);
        vars.Floats.push_back(-1.f);

        vars.Integers.push_back(0);
        vars.Integers.push_back(12000);
        vars.Integers.push_back(06);
        vars.Integers.push_back(7778);
        vars.Integers.push_back(41104539);

        move.Variables = vars;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        recvMessage.DeserializeRaw(reader);

        REQUIRE(recvMessage.Tick == sendMessage.Tick);
        REQUIRE(recvMessage.Updates[1] == sendMessage.Updates[1]);
    }

    GIVEN("RequestActionEvents")
    {
        ActionEvent firstAction;
        firstAction.Tick = 1712345678901;
        firstAction.ActionId = 42;
        firstAction.TargetId = 963741;
        firstAction.State1 = 6547;
        firstAction.EventName = "jumpStandingStart";

        ActionEvent secondAction = firstAction;
        secondAction.Tick += 120;
        secondAction.ActionId = 43;
        secondAction.EventName = "attackStart";
        secondAction.TargetEventName = "toast";

        RequestActionEvents sendMessage, recvMessage;
        sendMessage.Actions[1] = {firstAction, secondAction};
        sendMessage.Actions[7] = {secondAction};

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        recvMessage.DeserializeRaw(reader);

        REQUIRE(sendMessage == recvMessage);
    }

    GIVEN("NotifyActionEvents")
    {
        ActionEvent action;
        action.Tick = 1712345678901;
        action.ActionId = 42;
        action.EventName = "blockStart";

        NotifyActionEvents sendMessage;
        sendMessage.Actions[3] = {action, action};

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<NotifyActionEvents>(std::move(pMessage)) == sendMessage);
    }

    SECTION("VoiceDataRequest")
    {
        Buffer buff(1000);

        VoiceDataRequest sendMessage;
        sendMessage.Frame.Sequence = 65535;
        for (uint32_t i = 0; i < 97; ++i)
            sendMessage.Frame.Data.push_back(static_cast<uint8_t>(i * 7));

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<VoiceDataRequest>(std::move(pMessage)) == sendMessage);
    }

    SECTION("NotifyVoiceData")
    {
        Buffer buff(1000);

        NotifyVoiceData sendMessage;
        sendMessage.PlayerId = 123456;
        sendMessage.Frame.Sequence = 42;
        for (uint32_t i = 0; i < 60; ++i)
            sendMessage.Frame.Data.push_back(static_cast<uint8_t>(255 - i));

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<NotifyVoiceData>(std::move(pMessage)) == sendMessage);
    }

    SECTION("VoiceFrame rejects oversized data")
    {
        Buffer buff(2000);

        // Written by hand, Serialize itself never writes more than kMaxSize
        Buffer::Writer writer(&buff);
        writer.WriteBits(7, 16);
        Serialization::WriteVarInt(writer, VoiceFrame::kMaxSize + 1);

        Buffer::Reader reader(&buff);

        VoiceFrame frame;
        REQUIRE_FALSE(frame.Deserialize(reader));
        REQUIRE(frame.Data.empty());
    }

    SECTION("VoiceStateRequest")
    {
        Buffer buff(1000);

        VoiceStateRequest sendMessage;
        sendMessage.Listening = true;
        sendMessage.ListenChannel = VoiceStateRequest::kStrangers;

        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<VoiceStateRequest>(std::move(pMessage)) == sendMessage);
    }

    GIVEN("RequestInventorySnapshot")
    {
        Inventory::Entry armor;
        armor.BaseId.BaseId = 0x12E46;
        armor.Count = 1;
        armor.ExtraWorn = true;

        Inventory::Entry gold;
        gold.BaseId.BaseId = 0xF;
        gold.Count = 250;

        RequestInventorySnapshot sendMessage;
        sendMessage.ServerId = 0x10042;
        sendMessage.OwnershipEpoch = 7;
        sendMessage.CurrentInventory.Entries = {armor, gold};
        sendMessage.CurrentInventory.CurrentMagicEquipment.RightHandSpell.BaseId = 0x12FCD;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<RequestInventorySnapshot>(std::move(pMessage)) == sendMessage);
    }

    GIVEN("NotifyInventorySnapshot")
    {
        Inventory::Entry armor;
        armor.BaseId.BaseId = 0x12E46;
        armor.Count = 1;
        armor.ExtraWornLeft = true;

        NotifyInventorySnapshot sendMessage;
        sendMessage.ServerId = 0x10042;
        sendMessage.OwnershipEpoch = 7;
        sendMessage.CurrentInventory.Entries = {armor};
        sendMessage.CurrentInventory.CurrentMagicEquipment.Shout.BaseId = 0x13E07;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<NotifyInventorySnapshot>(std::move(pMessage)) == sendMessage);
    }

    GIVEN("ActivateRequest")
    {
        ActivateRequest sendMessage;
        sendMessage.Id.BaseId = 0x6F595;
        sendMessage.CellId.BaseId = 0x6CCBB;
        sendMessage.ActivatorId = 0x10042;
        sendMessage.PreActivationOpenState = 3;
        sendMessage.CatchUp = true;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ClientMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<ActivateRequest>(std::move(pMessage)) == sendMessage);
    }

    GIVEN("NotifyActivate")
    {
        NotifyActivate sendMessage;
        sendMessage.Id.BaseId = 0x6F595;
        sendMessage.ActivatorId = 0x10042;
        sendMessage.PreActivationOpenState = 3;
        sendMessage.CatchUp = true;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);

        const ServerMessageFactory factory;
        auto pMessage = factory.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
        REQUIRE(*CastUnique<NotifyActivate>(std::move(pMessage)) == sendMessage);
    }
}

TEST_CASE("Chat broadcast", "[encoding.chat]")
{
    NotifyChatMessageBroadcast sendMessage;
    sendMessage.MessageType = kPartyChat;
    sendMessage.PlayerId = 0x1234567;
    sendMessage.PlayerName = "absol";
    sendMessage.ChatMessage = "Follow me";

    Buffer buff(1000);
    Buffer::Writer writer(&buff);
    sendMessage.Serialize(writer);

    Buffer::Reader reader(&buff);

    const ServerMessageFactory factory;
    auto pMessage = factory.Extract(reader);

    REQUIRE(pMessage);
    REQUIRE(pMessage->GetOpcode() == sendMessage.GetOpcode());
    REQUIRE(*CastUnique<NotifyChatMessageBroadcast>(std::move(pMessage)) == sendMessage);
}

TEST_CASE("Mod messages", "[encoding.mod_message]")
{
    String maxPayload(SkyrimTogetherAPI::kMaxMessageSize, 'p');
    maxPayload[10] = '\0'; // payloads are opaque bytes, not text

    // Empty payload, 256-byte payload, 64-byte channel name
    const auto [channel, payload] = GENERATE_COPY(std::make_pair(String("a"), String()), std::make_pair(String("campfire"), maxPayload), std::make_pair(String(SkyrimTogetherAPI::kMaxChannelNameSize, 'c'), String("hi")));

    SECTION("SendModMessageRequest")
    {
        SendModMessageRequest sendMessage;
        sendMessage.Scope = GENERATE(SkyrimTogetherAPI::ChannelScope::Party, SkyrimTogetherAPI::ChannelScope::Nearby);
        sendMessage.Channel = channel;
        sendMessage.TargetPlayerId = 7;
        sendMessage.Data = payload;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);
        auto pMessage = ClientMessageFactory{}.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(*CastUnique<SendModMessageRequest>(std::move(pMessage)) == sendMessage);
    }

    SECTION("NotifyModMessage")
    {
        NotifyModMessage sendMessage;
        sendMessage.Scope = GENERATE(SkyrimTogetherAPI::ChannelScope::Party, SkyrimTogetherAPI::ChannelScope::Nearby);
        sendMessage.Channel = channel;
        sendMessage.SenderPlayerId = 3;
        sendMessage.Data = payload;

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        sendMessage.Serialize(writer);

        Buffer::Reader reader(&buff);
        auto pMessage = ServerMessageFactory{}.Extract(reader);

        REQUIRE(pMessage);
        REQUIRE(*CastUnique<NotifyModMessage>(std::move(pMessage)) == sendMessage);
    }
}

TEST_CASE("Mod message with a bogus length", "[encoding.mod_message]")
{
    // A length prefix far larger than the packet must not be allocated, the message just comes out empty
    Buffer buff(1000);
    Buffer::Writer writer(&buff);
    Serialization::WriteVarInt(writer, 0xFFFFFFFFFFull);

    Buffer::Reader reader(&buff);
    SendModMessageRequest request;
    request.DeserializeRaw(reader);

    REQUIRE(request.Channel.empty());
    REQUIRE(request.Data.empty());
}

TEST_CASE("Dialogue snapshot with a bogus length", "[encoding.dialogue]")
{
    // A list length far larger than the packet is capped at the bytes left (none here), instead of a huge allocation
    Buffer scratch(100);
    Buffer::Writer scratchWriter(&scratch);
    Serialization::WriteBool(scratchWriter, true);
    Serialization::WriteVarInt(scratchWriter, 0);
    Serialization::WriteString(scratchWriter, "");
    Serialization::WriteVarInt(scratchWriter, 0);
    Serialization::WriteString(scratchWriter, "");
    Serialization::WriteBool(scratchWriter, false);
    Serialization::WriteVarInt(scratchWriter, 0);
    Serialization::WriteVarInt(scratchWriter, 0xFFFFFFFFFFull);

    Buffer buff(scratch.GetData(), scratchWriter.Size());

    Buffer::Reader reader(&buff);
    DialogueSnapshot snapshot;
    snapshot.Deserialize(reader);

    REQUIRE(snapshot.Topics.empty());
}

TEST_CASE("Mod message channel names", "[encoding.mod_message]")
{
    REQUIRE(ModMessage::IsValidChannelName("Campfire_Sync-1.0"));
    REQUIRE(ModMessage::IsValidChannelName(String(SkyrimTogetherAPI::kMaxChannelNameSize, 'a')));
    REQUIRE_FALSE(ModMessage::IsValidChannelName(""));
    REQUIRE_FALSE(ModMessage::IsValidChannelName(String(SkyrimTogetherAPI::kMaxChannelNameSize + 1, 'a')));
    REQUIRE_FALSE(ModMessage::IsValidChannelName("has space"));
    REQUIRE_FALSE(ModMessage::IsValidChannelName(String("nul\0", 4)));
}

TEST_CASE("StringCache", "[encoding.string_cache]")
{
    SECTION("Messages")
    {
        StringCacheUpdate update;
        update.Values.push_back("Hello");
        update.Values.push_back("Bye");

        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        update.Serialize(writer);

        Buffer::Reader reader(&buff);

        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        StringCacheUpdate recvUpdate;
        recvUpdate.DeserializeRaw(reader);

        REQUIRE(update == recvUpdate);
    }
}

TEST_CASE("Mod message rejects an unknown audience", "[encoding.mod_message]")
{
    SendModMessageRequest message;
    message.Channel = "Test.Scope";
    message.Scope = static_cast<SkyrimTogetherAPI::ChannelScope>(255);
    Buffer buffer(128);
    Buffer::Writer writer(&buffer);
    message.SerializeRaw(writer);
    Buffer::Reader reader(&buffer);
    SendModMessageRequest received;
    received.DeserializeRaw(reader);
    REQUIRE(received.Channel.empty());
}

TEST_CASE("Health and death updates keep the owner's tick", "[encoding.owner_updates]")
{
    const auto roundTrip = [](const auto& acMessage)
    {
        Buffer buff(1000);
        Buffer::Writer writer(&buff);
        acMessage.Serialize(writer);

        Buffer::Reader reader(&buff);
        uint64_t trash;
        reader.ReadBits(trash, 8); // pop opcode

        std::decay_t<decltype(acMessage)> received;
        received.DeserializeRaw(reader);
        REQUIRE(received == acMessage);
        REQUIRE(received.Tick == acMessage.Tick);
    };

    const auto fill = [](auto aMessage)
    {
        aMessage.Id = 1234;
        aMessage.Tick = 1'766'880'000'123;
        return aMessage;
    };

    auto values = fill(NotifyActorValueChanges{});
    values.OwnershipEpoch = 3;
    values.Values.insert({24, 51.5f});
    roundTrip(values);

    auto maxValues = fill(RequestActorMaxValueChanges{});
    maxValues.OwnershipEpoch = 3;
    maxValues.Values.insert({24, 800.f});
    roundTrip(maxValues);

    auto health = fill(NotifyHealthChangeBroadcast{});
    health.DeltaHealth = -12.f;
    roundTrip(health);

    auto death = fill(RequestDeathStateChange{});
    death.OwnershipEpoch = 3;
    death.IsDead = true;
    roundTrip(death);
}
