#include <Messages/RequestPvpAggression.h>

void RequestPvpAggression::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, HitteeId);
}

void RequestPvpAggression::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ClientMessage::DeserializeRaw(aReader);

    HitteeId = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
}
