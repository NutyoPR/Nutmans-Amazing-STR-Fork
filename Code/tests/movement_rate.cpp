#include <catch2/catch.hpp>

#include "../client/Systems/MovementRate.h"

#include <vector>

using namespace MovementRate;

namespace
{
double GetTotal(const std::vector<State>& acStates)
{
    double total = 0.0;
    for (const auto& state : acStates)
        total += state.Interval == cFullInterval ? 60.0 : state.Interval == cHalfInterval ? 30.0 : 10.0;
    return total;
}

// Walking NPCs, each a little further away than the one before
std::vector<Candidate> MakeNpcs(std::vector<State>& aStates, const float aSpacing = 10.f)
{
    std::vector<Candidate> candidates;
    for (size_t i = 0; i < aStates.size(); ++i)
    {
        Candidate candidate;
        candidate.pState = &aStates[i];
        candidate.Distance = static_cast<float>(i) * aSpacing;
        candidate.IsMoving = true;
        candidates.push_back(candidate);
    }
    return candidates;
}

size_t CountSnapshots(const State& acState, const double aMinimumRateInterval, const double aFrameTime)
{
    State state = acState;
    size_t count = 0;
    for (double now = 1000.0; now < 11000.0; now += aFrameTime)
    {
        if (!IsDue(state, aMinimumRateInterval, false, now))
            continue;
        state.LastSent = now;
        ++count;
    }
    return count / 10;
}
} // namespace

TEST_CASE("Movement send rates", "[client.movement_rate]")
{
    const double cBudget = static_cast<double>(cBudgetBytes / cSnapshotBytes);

    SECTION("A few actors all get the full rate")
    {
        std::vector<State> states(8);
        auto candidates = MakeNpcs(states);
        Assign(candidates, 1, false, 0.0);
        for (const auto& state : states)
            REQUIRE(state.Interval == cFullInterval);
    }

    SECTION("A crowd stays within the budget and the closest go first")
    {
        std::vector<State> states(33);
        auto candidates = MakeNpcs(states);
        Assign(candidates, 1, false, 0.0);
        REQUIRE(GetTotal(states) <= cBudget);
        REQUIRE(states.front().Interval < cLowInterval);
        REQUIRE(states.back().Interval == cLowInterval);
        for (size_t i = 1; i < states.size(); ++i)
            REQUIRE(states[i - 1].Interval <= states[i].Interval);
    }

    SECTION("More players share the budget")
    {
        std::vector<State> states(20);
        auto candidates = MakeNpcs(states);
        Assign(candidates, 3, false, 0.0);
        REQUIRE(GetTotal(states) <= cBudget / 3.0);
    }

    SECTION("Nobody goes below the minimum, even over budget")
    {
        std::vector<State> states(100);
        auto candidates = MakeNpcs(states);
        for (auto& candidate : candidates)
            candidate.IsInCombat = true;
        Assign(candidates, 7, false, 0.0);
        for (const auto& state : states)
            REQUIRE(state.Interval == cHalfInterval);
    }

    SECTION("Without other players or on a congested connection everyone gets the minimum")
    {
        std::vector<State> states(3);
        auto candidates = MakeNpcs(states);
        Assign(candidates, 0, false, 0.0);
        REQUIRE(GetTotal(states) == 30.0);

        Assign(candidates, 1, false, 1.0);
        REQUIRE(GetTotal(states) == 180.0);
        // Doesn't wait for the hold time
        Assign(candidates, 1, true, 2.0);
        REQUIRE(GetTotal(states) == 30.0);
    }

    SECTION("Distance, standing still and scenes")
    {
        std::vector<State> states(5);
        auto candidates = MakeNpcs(states);
        candidates[0].IsMoving = false;
        candidates[1].Distance = 3000.f;
        candidates[2].Distance = 9000.f;
        candidates[3].Distance = 9000.f;
        candidates[3].IsInScene = true;
        candidates[4].IsDead = true;
        Assign(candidates, 1, false, 0.0);
        REQUIRE(states[0].Interval == cHalfInterval);
        REQUIRE(states[1].Interval == cHalfInterval);
        REQUIRE(states[2].Interval == cLowInterval);
        REQUIRE(states[3].Interval == cFullInterval);
        REQUIRE(states[4].Interval == cLowInterval);
    }

    SECTION("Background actors drop to the minimum and wake up right away")
    {
        std::vector<State> states(3);
        auto candidates = MakeNpcs(states);
        for (auto& candidate : candidates)
            candidate.IsMoving = false;
        candidates[1].IsInScene = true;
        candidates[2].IsPlayer = true;
        State* pNpc = candidates[0].pState;
        State* pSceneNpc = candidates[1].pState;
        State* pPlayer = candidates[2].pState;

        Assign(candidates, 1, false, 1000.0);
        REQUIRE(pNpc->Interval == cHalfInterval);
        Assign(candidates, 1, false, 1000.0 + cRestTime);
        REQUIRE(pNpc->Interval == cLowInterval);
        REQUIRE(pNpc->IsResting);
        REQUIRE(pSceneNpc->Interval == cHalfInterval);
        REQUIRE(pPlayer->Interval == cFullInterval);

        pNpc->LastSent = 20000.0;
        REQUIRE_FALSE(IsDue(*pNpc, cLowInterval, false, 20033.0));
        REQUIRE(IsDue(*pNpc, cLowInterval, true, 20033.0));
    }

    SECTION("A lower rate waits, a higher one doesn't")
    {
        std::vector<State> states(1);
        auto candidates = MakeNpcs(states);
        Assign(candidates, 1, false, 100.0);
        REQUIRE(states[0].Interval == cFullInterval);

        candidates[0].Distance = 9000.f;
        Assign(candidates, 1, false, 1100.0);
        REQUIRE(states[0].Interval == cFullInterval);
        Assign(candidates, 1, false, 100.0 + cHoldTime);
        REQUIRE(states[0].Interval == cLowInterval);

        candidates[0].Distance = 0.f;
        Assign(candidates, 1, false, 101.0 + cHoldTime);
        REQUIRE(states[0].Interval == cFullInterval);
    }

    SECTION("Rates come out right at common frame rates")
    {
        State cFull;
        cFull.Interval = cFullInterval;
        const State cLow;
        REQUIRE(CountSnapshots(cFull, cLowInterval, 1000.0 / 60.0) == 60);
        REQUIRE(CountSnapshots(cFull, cLowInterval, 1000.0 / 144.0) <= 60);
        REQUIRE(CountSnapshots(cFull, cLowInterval, 1000.0 / 30.0) == 30);
        REQUIRE(CountSnapshots(cLow, cLowInterval, 1000.0 / 60.0) == 10);
        // A calm NPC that starts to fight doesn't wait for the next assignment
        REQUIRE(CountSnapshots(cLow, cHalfInterval, 1000.0 / 60.0) == 30);
    }
}
