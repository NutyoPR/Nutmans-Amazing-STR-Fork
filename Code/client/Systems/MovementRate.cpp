#include "MovementRate.h"

#include <algorithm>

namespace MovementRate
{
namespace
{
double GetSnapshotsPerSecond(const double aInterval) noexcept
{
    if (aInterval <= cFullInterval)
        return 60.0;
    return aInterval <= cHalfInterval ? 30.0 : 10.0;
}

bool IsResting(const Candidate& acCandidate, const double aNow) noexcept
{
    return !acCandidate.IsPlayer && !acCandidate.IsInCombat && !acCandidate.IsInScene && !acCandidate.IsMoving && aNow - acCandidate.pState->LastMoved >= cRestTime;
}

double GetBestInterval(const Candidate& acCandidate, const double aNow) noexcept
{
    if (acCandidate.IsDead)
        return cLowInterval;

    const float cDistance = acCandidate.IsInScene ? 0.f : acCandidate.Distance;
    if (cDistance > cHalfRateDistance || IsResting(acCandidate, aNow))
        return cLowInterval;

    // Someone who stands still looks the same at half the rate
    const bool cIsActive = acCandidate.IsPlayer || acCandidate.IsInCombat || acCandidate.IsMoving;
    return cDistance <= cFullRateDistance && cIsActive ? cFullInterval : cHalfInterval;
}
} // namespace

double GetMinimumRateInterval(const bool aIsPlayer, const bool aIsInCombat) noexcept
{
    return aIsPlayer || aIsInCombat ? cHalfInterval : cLowInterval;
}

void Assign(std::vector<Candidate>& aCandidates, const size_t aOtherPlayers, const bool aIsCongested, const double aNow) noexcept
{
    for (const auto& candidate : aCandidates)
    {
        // An actor that was just added counts as having moved
        if (candidate.IsMoving || candidate.pState->LastMoved == 0.0)
            candidate.pState->LastMoved = aNow;
    }

    // Players first, then the closest
    std::stable_sort(
        aCandidates.begin(), aCandidates.end(),
        [](const Candidate& acLhs, const Candidate& acRhs)
        {
            if (acLhs.IsPlayer != acRhs.IsPlayer)
                return acLhs.IsPlayer;
            return (acLhs.IsInScene ? 0.f : acLhs.Distance) < (acRhs.IsInScene ? 0.f : acRhs.Distance);
        });

    std::vector<double> intervals;
    intervals.reserve(aCandidates.size());
    double used = 0.0;
    for (const auto& candidate : aCandidates)
    {
        intervals.push_back(GetMinimumRateInterval(candidate.IsPlayer, candidate.IsInCombat));
        used += GetSnapshotsPerSecond(intervals.back());
    }

    if (aOtherPlayers > 0 && !aIsCongested)
    {
        // Every player's connection carries the actors of all the others, so they share its budget
        const double cBudget = static_cast<double>(cBudgetBytes / cSnapshotBytes) / static_cast<double>(aOtherPlayers);

        const auto raise = [&](const size_t aIndex, const double aInterval)
        {
            if (aInterval >= intervals[aIndex] || aInterval < GetBestInterval(aCandidates[aIndex], aNow))
                return;

            const double cCost = GetSnapshotsPerSecond(aInterval) - GetSnapshotsPerSecond(intervals[aIndex]);
            if (used + cCost > cBudget)
                return;

            used += cCost;
            intervals[aIndex] = aInterval;
        };

        for (size_t i = 0; i < aCandidates.size() && aCandidates[i].IsPlayer; ++i)
            raise(i, cFullInterval);
        // From 10 to 30 takes about 65 ms off an actor's delay, from 30 to 60 only another 15
        for (const double cInterval : {cHalfInterval, cFullInterval})
        {
            for (size_t i = 0; i < aCandidates.size(); ++i)
                raise(i, cInterval);
        }
    }

    for (size_t i = 0; i < aCandidates.size(); ++i)
    {
        auto& state = *aCandidates[i].pState;
        state.IsResting = !aIsCongested && !aCandidates[i].IsDead && aCandidates[i].Distance <= cHalfRateDistance && IsResting(aCandidates[i], aNow);
        const bool cIsLowered = intervals[i] > state.Interval;
        if (intervals[i] == state.Interval || (cIsLowered && !aIsCongested && aNow - state.ChangedAt < cHoldTime))
            continue;

        state.Interval = intervals[i];
        state.ChangedAt = aNow;
    }
}

bool IsDue(const State& acState, const double aMinimumRateInterval, const bool aHasMoved, const double aNow) noexcept
{
    const double cInterval = std::min(acState.Interval, aMinimumRateInterval);
    return aNow - acState.LastSent >= (acState.IsResting && aHasMoved ? std::min(cInterval, cHalfInterval) : cInterval);
}
} // namespace MovementRate
