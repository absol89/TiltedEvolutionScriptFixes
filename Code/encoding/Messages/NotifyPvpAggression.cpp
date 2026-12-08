#include <Messages/NotifyPvpAggression.h>

void NotifyPvpAggression::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, AttackerPlayerId);
}

void NotifyPvpAggression::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ServerMessage::DeserializeRaw(aReader);

    AttackerPlayerId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
}
