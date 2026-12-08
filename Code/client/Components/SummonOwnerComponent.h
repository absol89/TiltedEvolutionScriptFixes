#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

// On another player's summon: the player whose summon it is. The game can't say, every client commands the other
// players' summons itself so that they don't go after it.
struct SummonOwnerComponent
{
    SummonOwnerComponent(uint32_t aPlayerId)
        : PlayerId(aPlayerId)
    {
    }

    uint32_t PlayerId;
};
