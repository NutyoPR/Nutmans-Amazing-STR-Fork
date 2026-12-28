#include <Structs/Vector3_NetQuantize.h>
#include <TiltedCore/Serialization.hpp>

#include <cmath>

namespace
{
// Steps per game unit. Whole units aren't enough: someone walking covers 1.3 of them between two snapshots at 60 per
// second, so they would be shown moving 1 unit, then 2, at a speed that keeps jumping.
constexpr float cScale = 8.f;
// One of them for the sign, which leaves room for a million units each way
constexpr uint32_t cAxisBits = 24;
constexpr int32_t cMaxSteps = (1 << (cAxisBits - 1)) - 1;

int32_t Quantize(const float aValue) noexcept
{
    // Also turns NaN into zero, converting it would be undefined
    const float cSteps = std::round(aValue * cScale);
    if (!(std::abs(cSteps) <= static_cast<float>(cMaxSteps)))
        return cSteps > 0.f ? cMaxSteps : cSteps < 0.f ? -cMaxSteps : 0;

    return static_cast<int32_t>(cSteps);
}

void WriteAxis(TiltedPhoques::Buffer::Writer& aWriter, const float aValue) noexcept
{
    aWriter.WriteBits(static_cast<uint32_t>(Quantize(aValue) + cMaxSteps), cAxisBits);
}

float ReadAxis(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    uint64_t data = 0;
    aReader.ReadBits(data, cAxisBits);

    return static_cast<float>(static_cast<int32_t>(data & ((1u << cAxisBits) - 1)) - cMaxSteps) / cScale;
}
} // namespace

bool Vector3_NetQuantize::operator==(const Vector3_NetQuantize& acRhs) const noexcept
{
    return Quantize(x) == Quantize(acRhs.x) && Quantize(y) == Quantize(acRhs.y) && Quantize(z) == Quantize(acRhs.z);
}

bool Vector3_NetQuantize::operator!=(const Vector3_NetQuantize& acRhs) const noexcept
{
    return !this->operator==(acRhs);
}

Vector3_NetQuantize& Vector3_NetQuantize::operator=(const glm::vec3& acRhs) noexcept
{
    glm::vec3::operator=(acRhs);
    return *this;
}

void Vector3_NetQuantize::Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    WriteAxis(aWriter, x);
    WriteAxis(aWriter, y);
    WriteAxis(aWriter, z);
}

void Vector3_NetQuantize::Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    x = ReadAxis(aReader);
    y = ReadAxis(aReader);
    z = ReadAxis(aReader);
}
