#pragma once

#include "Message.h"

// Ticket zero asks to inspect a player. A selection identifies only a server-issued slot.
struct PickpocketRequest final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kPickpocketRequest;
    PickpocketRequest() : ClientMessage(Opcode) {}

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    uint32_t TargetPlayerId{};
    uint32_t Ticket{};
    uint32_t RollTicket{}; // Nonzero for the native attempt and its successful reply.
    uint8_t Slot{};
};
