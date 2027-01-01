#include <Messages/PickpocketRequest.h>

void PickpocketRequest::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, TargetPlayerId);
    aWriter.WriteBits(Ticket, 32);
    aWriter.WriteBits(RollTicket, 32);
    aWriter.WriteBits(Slot, 8);
}

void PickpocketRequest::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    TargetPlayerId = static_cast<uint32_t>(Serialization::ReadVarInt(aReader));
    uint64_t value{};
    aReader.ReadBits(value, 32);
    Ticket = static_cast<uint32_t>(value);
    aReader.ReadBits(value, 32);
    RollTicket = static_cast<uint32_t>(value);
    aReader.ReadBits(value, 8);
    Slot = static_cast<uint8_t>(value);
}
