#pragma once

using TiltedPhoques::Buffer;

/**
 * @brief A position in 9 bytes, precise to 1/8 of a game unit (about 2 mm).
 *
 * Reaches a million units each way, about four times as far as Tamriel does. Anything further is held at the limit.
 */
struct Vector3_NetQuantize : glm::vec3
{
    Vector3_NetQuantize() = default;
    ~Vector3_NetQuantize() = default;

    bool operator==(const Vector3_NetQuantize& acRhs) const noexcept;
    bool operator!=(const Vector3_NetQuantize& acRhs) const noexcept;

    Vector3_NetQuantize& operator=(const glm::vec3& acRhs) noexcept;

    /**
     * Serialize to a buffer.
     * @param aWriter Writer wrapping the buffer.
     */
    void Serialize(Buffer::Writer& aWriter) const noexcept;
    /**
     * Deserialize from a buffer.
     * @param aReader Reader wrapping the buffer.
     */
    void Deserialize(Buffer::Reader& aReader) noexcept;
};
