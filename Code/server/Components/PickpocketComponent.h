#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

// Attached to the inspecting character. A reconnect or respawn cannot inherit a pending choice.
struct PickpocketComponent
{
    entt::entity Target{entt::null};
    uint32_t TargetEpoch{};
    uint32_t SenderEpoch{};
    uint32_t Ticket{};
    uint32_t RollTicket{};
    uint8_t SelectedSlot{};
    uint64_t ExpiresAt{};
    uint64_t NextAttempt{};
    Vector<GameId> Choices{};
};
