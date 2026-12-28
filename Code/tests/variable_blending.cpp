#include <catch2/catch.hpp>

#include <EncodingPch.h>

#include "../client/Systems/VariableBlending.h"

TEST_CASE("Animation variable blending", "[client.variable_blending]")
{
    AnimationVariables first, second;
    first.Booleans = {false};
    second.Booleans = {true};
    first.Integers = {1};
    second.Integers = {5};
    first.Floats.assign(13, 0.f);
    second.Floats.assign(13, 100.f);

    SECTION("Only the given floats are blended, states switch with the second snapshot")
    {
        const auto cResult = VariableBlending::Blend(first, second, 0.25f, VariableBlending::cHumanoidSlots);
        REQUIRE(cResult.Booleans == second.Booleans);
        REQUIRE(cResult.Integers == second.Integers);
        for (size_t i = 0; i < cResult.Floats.size(); ++i)
        {
            const bool cIsBlended = i == 0 || i == 2 || i == 4 || i == 7 || i == 8;
            REQUIRE(cResult.Floats[i] == (cIsBlended ? 25.f : 100.f));
        }
    }

    SECTION("Ends exactly at the second snapshot")
    {
        REQUIRE(VariableBlending::Blend(first, second, 1.f, VariableBlending::cHumanoidSlots) == second);
    }

    SECTION("Variables of a different behavior aren't mixed")
    {
        first.Floats.assign(4, 0.f);
        REQUIRE(VariableBlending::Blend(first, second, 0.5f, VariableBlending::cHumanoidSlots) == second);
    }
}
