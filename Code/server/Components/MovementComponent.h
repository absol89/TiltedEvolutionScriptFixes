#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

#include <Structs/AnimationVariables.h>

struct MovementComponent
{
    uint64_t Tick;
    glm::vec3 Position;
    glm::vec3 Rotation;
    AnimationVariables Variables;
    float Direction;
    // Last owner snapshot used for player interactions. Do not refresh it with out-of-order movement.
    uint64_t InteractionTick{};
    uint64_t ReceivedAt{};
    bool Sneaking{};
};
