#pragma once

#include <Games/Primitives.h>
#include <Havok/hkStepInfo.h>

struct bhkCharacterController : NiRefObject
{
    // hkpCharacterStateType
    enum State : uint32_t
    {
        kOnGround = 0,
        kJumping = 1,
        kInAir = 2,
    };

    bool UpdateStepTiming(float aMovementDeltaTime = 0.f) noexcept;

    uint8_t pad10[0x80 - 0x10];
    hkStepInfo stepInfo;
    uint8_t pad90[0x200 - 0x90];
    // hkpCharacterContext::currentState, the context being at 0x1E0.
    State currentState;
};

static_assert(offsetof(bhkCharacterController, stepInfo) == 0x80);
static_assert(offsetof(bhkCharacterController, stepInfo) + offsetof(hkStepInfo, deltaTime) == 0x88);
static_assert(offsetof(bhkCharacterController, stepInfo) + offsetof(hkStepInfo, invDeltaTime) == 0x8C);
static_assert(offsetof(bhkCharacterController, currentState) == 0x200);
