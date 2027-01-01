#include "ServerSettings.h"
#include <TiltedCore/Serialization.hpp>

using TiltedPhoques::Serialization;

bool ServerSettings::operator==(const ServerSettings& acRhs) const noexcept
{
    return Difficulty == acRhs.Difficulty && GreetingsEnabled == acRhs.GreetingsEnabled && PvpEnabled == acRhs.PvpEnabled && SyncPlayerHomes == acRhs.SyncPlayerHomes && DeathSystemEnabled == acRhs.DeathSystemEnabled && AutoPartyJoin == acRhs.AutoPartyJoin && ItemDropsEnabled == acRhs.ItemDropsEnabled && ConsoleCommandsAllowed == acRhs.ConsoleCommandsAllowed && VoipEnabled == acRhs.VoipEnabled &&
           PersonalContainerLoot == acRhs.PersonalContainerLoot && PersonalCorpseLoot == acRhs.PersonalCorpseLoot &&
           PlayerPickpocketing == acRhs.PlayerPickpocketing && PartyDamageScaling == acRhs.PartyDamageScaling;
}

bool ServerSettings::operator!=(const ServerSettings& acRhs) const noexcept
{
    return !this->operator==(acRhs);
}

void ServerSettings::Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    Serialization::WriteVarInt(aWriter, Difficulty);
    Serialization::WriteBool(aWriter, GreetingsEnabled);
    Serialization::WriteBool(aWriter, PvpEnabled);
    Serialization::WriteBool(aWriter, SyncPlayerHomes);
    Serialization::WriteBool(aWriter, PersonalContainerLoot);
    Serialization::WriteBool(aWriter, PersonalCorpseLoot);
    Serialization::WriteBool(aWriter, PlayerPickpocketing);
    Serialization::WriteBool(aWriter, DeathSystemEnabled);
    Serialization::WriteBool(aWriter, SyncPlayerCalendar);
    Serialization::WriteBool(aWriter, AutoPartyJoin);
    Serialization::WriteBool(aWriter, ItemDropsEnabled);
    Serialization::WriteBool(aWriter, ConsoleCommandsAllowed);
    Serialization::WriteBool(aWriter, VoipEnabled);
    Serialization::WriteBool(aWriter, PartyDamageScaling);
}

void ServerSettings::Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    Difficulty = Serialization::ReadVarInt(aReader) & 0xFFFFFFFF;
    GreetingsEnabled = Serialization::ReadBool(aReader);
    PvpEnabled = Serialization::ReadBool(aReader);
    SyncPlayerHomes = Serialization::ReadBool(aReader);
    PersonalContainerLoot = Serialization::ReadBool(aReader);
    PersonalCorpseLoot = Serialization::ReadBool(aReader);
    PlayerPickpocketing = Serialization::ReadBool(aReader);
    DeathSystemEnabled = Serialization::ReadBool(aReader);
    SyncPlayerCalendar = Serialization::ReadBool(aReader);
    AutoPartyJoin = Serialization::ReadBool(aReader);
    ItemDropsEnabled = Serialization::ReadBool(aReader);
    ConsoleCommandsAllowed = Serialization::ReadBool(aReader);
    VoipEnabled = Serialization::ReadBool(aReader);
    PartyDamageScaling = Serialization::ReadBool(aReader);
}
