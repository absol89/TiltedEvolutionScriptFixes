#include <TiltedOnlinePCH.h>

#include <Systems/PrecisionCompatibility.h>

#include <Actor.h>
#include <PlayerCharacter.h>
#include <Games/ActorExtension.h>
#include <AI/AIProcess.h>
#include <Havok/bhkCharacterController.h>

#include <cmath>
#include <functional>

namespace PrecisionCompatibility
{
namespace
{
// The parts of Precision's API (src/PrecisionAPI.h in ersh1/Precision, interface V4) that are used here. The virtual
// functions are declared in Precision's order up to the last one called, the others only hold their vtable slot.

// RE::hkpContactPointEvent, only the two bodies are read (hkpCollisionEvent::bodies at 0x08 and 0x10).
struct ContactPointEvent
{
    uint32_t Source;
    uint32_t Pad04;
    void* pBodies[2];
};
using TContactListenerCallback = std::function<void(const ContactPointEvent&)>;

struct IVPrecision4
{
    // IVPrecision1
    virtual void AddPreHitCallback() noexcept = 0;
    virtual void AddPostHitCallback() noexcept = 0;
    virtual void AddPrePhysicsStepCallback() noexcept = 0;
    virtual void AddCollisionFilterComparisonCallback() noexcept = 0;
    virtual void RemovePreHitCallback() noexcept = 0;
    virtual void RemovePostHitCallback() noexcept = 0;
    virtual void RemovePrePhysicsStepCallback() noexcept = 0;
    virtual void RemoveCollisionFilterComparisonCallback() noexcept = 0;
    virtual void GetAttackCollisionCapsuleLength() noexcept = 0;
    // IVPrecision2
    virtual void AddWeaponWeaponCollisionCallback() noexcept = 0;
    virtual void RemoveWeaponWeaponCollisionCallback() noexcept = 0;
    virtual void AddWeaponProjectileCollisionCallback() noexcept = 0;
    virtual void RemoveWeaponProjectileCollisionCallback() noexcept = 0;
    virtual void ApplyHitImpulse() noexcept = 0;
    // IVPrecision3
    virtual void AddCollisionFilterSetupCallback() noexcept = 0;
    virtual void RemoveCollisionFilterSetupCallback() noexcept = 0;
    virtual uint8_t AddContactListenerCallback(uint32_t aPluginHandle, TContactListenerCallback&& aCallback) noexcept = 0;
};

constexpr uint8_t kInterfaceV4 = 3;
// Precision keys callbacks by the SKSE handle of the plugin that adds them. Skyrim Together isn't an SKSE plugin, so
// it takes a value no SKSE plugin gets.
constexpr uint32_t kPluginHandle = 0xFFFF5354;

using TRequestPluginAPI = void* (*)(uint8_t);

// hkpRigidBody: the collidable is at 0x20 (hkpWorldObject::collidable), its collision filter info at 0x4C, and the
// motion at 0x150 with the linear velocity at +0xE0 and the angular one at +0xF0.
constexpr size_t kCollidableOffset = 0x20;
constexpr size_t kFilterInfoOffset = 0x4C;
constexpr size_t kLinearVelocityOffset = 0x150 + 0xE0;
// Precision's attack collider layer (CollisionLayer::kPrecisionAttack).
constexpr uint32_t kLayerPrecisionAttack = 56;
// Below this Precision counts a velocity as zero.
constexpr float kZeroVelocity = 1e-3f;
// The velocity given to a still weapon, in Havok units per second: a slow swing. Precision uses it for the hit's
// direction and impulse.
constexpr float kGivenSpeed = 1.f;

bool s_initialized = false;

uint32_t FilterInfo(void* apBody) noexcept
{
    return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(apBody) + kFilterInfoOffset);
}

TESObjectREFR* FindCollidableRef(void* apBody) noexcept
{
    using TFindCollidableRef = TESObjectREFR*(void*);
    POINTER_SKYRIMSE(TFindCollidableRef, s_findCollidableRef, 26003);
    return s_findCollidableRef.Get()(static_cast<uint8_t*>(apBody) + kCollidableOffset);
}

float Length(const float* apVector) noexcept
{
    return std::sqrt(apVector[0] * apVector[0] + apVector[1] * apVector[1] + apVector[2] * apVector[2]);
}

// Runs in the physics step for every contact Precision's listener gets, before its own checks.
void OnContact(const ContactPointEvent& acEvent)
{
    void* pBodyA = acEvent.pBodies[0];
    void* pBodyB = acEvent.pBodies[1];
    if (!pBodyA || !pBodyB)
        return;

    const bool cAttackA = (FilterInfo(pBodyA) & 0x7F) == kLayerPrecisionAttack;
    const bool cAttackB = (FilterInfo(pBodyB) & 0x7F) == kLayerPrecisionAttack;
    if (cAttackA == cAttackB)
        return;

    void* pAttackBody = cAttackA ? pBodyA : pBodyB;
    void* pTargetBody = cAttackA ? pBodyB : pBodyA;

    TESObjectREFR* pTargetRef = FindCollidableRef(pTargetBody);
    Actor* pTarget = pTargetRef ? Cast<Actor>(pTargetRef) : nullptr;
    if (!pTarget)
        return;
    TESObjectREFR* pAttackerRef = FindCollidableRef(pAttackBody);
    Actor* pAttacker = pAttackerRef ? Cast<Actor>(pAttackerRef) : nullptr;
    if (!pAttacker || pAttacker == pTarget)
        return;

    ActorExtension* pAttackerExtension = pAttacker->GetExtension();
    ActorExtension* pTargetExtension = pTarget->GetExtension();
    if (!pAttackerExtension || !pTargetExtension)
        return;
    const bool cTargetIsRemote = pTargetExtension->IsRemote();

    // Jump iframes: a remote target's controller is put back on the ground, see HookActorProcess. Moving it to its
    // synced position can flag it in the air again after that update.
    if (cTargetIsRemote)
    {
        if (bhkCharacterController* pController = pTarget->currentProcess ? pTarget->currentProcess->GetCharController() : nullptr)
        {
            if (pController->currentState == bhkCharacterController::kJumping || pController->currentState == bhkCharacterController::kInAir)
                pController->currentState = bhkCharacterController::kOnGround;
        }
    }

    // Zero velocity: only the hits that this client decides, a local attacker's, and of those the ones at another
    // client's actor or by the local player.
    if (!pAttackerExtension->IsLocal() || (!cTargetIsRemote && pAttacker != PlayerCharacter::Get()))
        return;

    auto* pVelocities = reinterpret_cast<float*>(static_cast<uint8_t*>(pAttackBody) + kLinearVelocityOffset);
    if (Length(pVelocities) >= kZeroVelocity || Length(pVelocities + 4) >= kZeroVelocity)
        return;

    const float cDx = pTarget->position.x - pAttacker->position.x;
    const float cDy = pTarget->position.y - pAttacker->position.y;
    const float cDistance = std::sqrt(cDx * cDx + cDy * cDy);
    if (cDistance < 1.f)
        return;

    pVelocities[0] = cDx / cDistance * kGivenSpeed;
    pVelocities[1] = cDy / cDistance * kGivenSpeed;
    pVelocities[2] = 0.f;
}
} // namespace

void Update() noexcept
{
    if (s_initialized)
        return;
    s_initialized = true;

    HMODULE hPrecision = GetModuleHandleA("Precision.dll");
    if (!hPrecision)
        return;

    auto* pRequest = reinterpret_cast<TRequestPluginAPI>(GetProcAddress(hPrecision, "RequestPluginAPI"));
    if (!pRequest)
    {
        spdlog::warn("[Precision] Precision.dll is loaded but has no RequestPluginAPI, its hits on synced actors aren't fixed");
        return;
    }

    auto* pApi = static_cast<IVPrecision4*>(pRequest(kInterfaceV4));
    if (!pApi)
    {
        spdlog::warn("[Precision] Precision didn't give out its V4 API, its hits on synced actors aren't fixed");
        return;
    }

    const uint8_t cResult = pApi->AddContactListenerCallback(kPluginHandle, TContactListenerCallback(&OnContact));
    spdlog::info("[Precision] Precision found, melee hit fixes for synced actors {}", cResult == 0 ? "on" : "not registered");
}
} // namespace PrecisionCompatibility
