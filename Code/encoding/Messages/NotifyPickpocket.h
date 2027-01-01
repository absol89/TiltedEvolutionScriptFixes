#pragma once

#include "Message.h"
#include <Structs/GameId.h>

struct NotifyPickpocket final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyPickpocket;
    static constexpr size_t kMaxItems = 32;
    NotifyPickpocket() : ServerMessage(Opcode) {}

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    uint32_t TargetPlayerId{};
    uint32_t Ticket{};
    TiltedPhoques::Vector<GameId> Items{};
};
