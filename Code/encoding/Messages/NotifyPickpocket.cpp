#include <Messages/NotifyPickpocket.h>

void NotifyPickpocket::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, TargetPlayerId);
    aWriter.WriteBits(Ticket, 32);
    aWriter.WriteBits(RollTicket, 32);
    const size_t cCount = std::min(Items.size(), kMaxItems);
    aWriter.WriteBits(cCount, 6);
    for (size_t i = 0; i < cCount; ++i)
        Items[i].Serialize(aWriter);
}

void NotifyPickpocket::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    TargetPlayerId = static_cast<uint32_t>(Serialization::ReadVarInt(aReader));
    uint64_t value{};
    aReader.ReadBits(value, 32);
    Ticket = static_cast<uint32_t>(value);
    aReader.ReadBits(value, 32);
    RollTicket = static_cast<uint32_t>(value);
    aReader.ReadBits(value, 6);
    Items.clear();
    if (value > kMaxItems)
        return;
    Items.resize(static_cast<size_t>(value));
    for (auto& item : Items)
        item.Deserialize(aReader);
}
