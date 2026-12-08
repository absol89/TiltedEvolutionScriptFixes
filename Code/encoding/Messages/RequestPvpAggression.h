#pragma once

#include "Message.h"

/**
 * With PvP on, the sender's player or one of its summons hurt another player or another player's summon. The server
 * tells that player's client, which then treats the sender's player and summons as hostile, see PvpHostilitySystem.
 */
struct RequestPvpAggression final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kRequestPvpAggression;

    RequestPvpAggression()
        : ClientMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const RequestPvpAggression& acRhs) const noexcept { return GetOpcode() == acRhs.GetOpcode() && HitteeId == acRhs.HitteeId; }

    // Server id of the player or summon that was hurt.
    uint32_t HitteeId{};
};
