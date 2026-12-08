#pragma once

#include "Message.h"

/**
 * Another player, or one of their summons, hurt this client's player or one of its summons with PvP on, see
 * RequestPvpAggression.
 */
struct NotifyPvpAggression final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyPvpAggression;

    NotifyPvpAggression()
        : ServerMessage(Opcode)
    {
    }

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const NotifyPvpAggression& acRhs) const noexcept { return GetOpcode() == acRhs.GetOpcode() && AttackerPlayerId == acRhs.AttackerPlayerId; }

    uint32_t AttackerPlayerId{};
};
