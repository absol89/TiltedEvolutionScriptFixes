#include <TiltedOnlinePCH.h>

#include <Systems/PrecisionDiagnostics.h>

#include <Actor.h>
#include <Games/ActorExtension.h>

#include <functional>

namespace PrecisionDiagnostics
{
namespace
{
// The parts of Precision's API (src/PrecisionAPI.h in ersh1/Precision, interface V4) that are used here. The virtual
// functions are declared in Precision's order up to the last one called, the others only hold their vtable slot.
struct PreHitModifier
{
    uint8_t ModifierType;
    uint8_t ModifierOperation;
    float ModifierValue;
};

struct PreHitCallbackReturn
{
    bool bIgnoreHit = false;
    std::vector<PreHitModifier> Modifiers;
};

// Only the first two fields of PRECISION_API::PrecisionHitData are read.
struct PrecisionHitData
{
    Actor* pAttacker;
    TESObjectREFR* pTarget;
};

// RE::ActorHandle, passed by value.
struct ActorHandle
{
    uint32_t Bits;
};

using TPreHitCallback = std::function<PreHitCallbackReturn(const PrecisionHitData&)>;

struct IVPrecision4
{
    // IVPrecision1
    virtual uint8_t AddPreHitCallback(uint32_t aPluginHandle, TPreHitCallback&& aCallback) noexcept = 0;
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
    virtual void AddContactListenerCallback() noexcept = 0;
    virtual void RemoveContactListenerCallback() noexcept = 0;
    virtual bool IsActorActive(ActorHandle aActorHandle) const noexcept = 0;
    virtual bool IsActorActiveCollisionGroup(uint16_t aCollisionGroup) const noexcept = 0;
    virtual bool IsActorCharacterControllerHittable(ActorHandle aActorHandle) const noexcept = 0;
};

constexpr uint8_t kInterfaceV4 = 3;
// Precision keys callbacks by the SKSE handle of the plugin that adds them. Skyrim Together isn't an SKSE plugin, so
// it takes a value no SKSE plugin gets.
constexpr uint32_t kPluginHandle = 0xFFFF5354;

using TRequestPluginAPI = void* (*)(uint8_t);

bool s_initialized = false;
IVPrecision4* s_pApi = nullptr;

std::string DescribeRef(TESObjectREFR* apRef)
{
    if (!apRef)
        return "nothing";

    if (Actor* pActor = Cast<Actor>(apRef))
        return fmt::format("{}({:X}){}", pActor->baseForm ? pActor->baseForm->GetName() : "?", pActor->formID, DescribeTarget(pActor));

    return fmt::format("ref {:X}", apRef->formID);
}

PreHitCallbackReturn OnPreHit(const PrecisionHitData& acHitData)
{
    Actor* pAttacker = acHitData.pAttacker;
    Actor* pTarget = Cast<Actor>(acHitData.pTarget);

    // Only hits that involve another client's actor, or the local player, are of interest here.
    const auto involvesSync = [](Actor* apActor) { return apActor && apActor->GetExtension() && (apActor->GetExtension()->IsRemote() || apActor->GetExtension()->IsLocalPlayer()); };
    if (involvesSync(pAttacker) || involvesSync(pTarget))
        spdlog::info("[PrecisionDiag] pre-hit: {:X} hit {}", pAttacker ? pAttacker->formID : 0, DescribeRef(acHitData.pTarget));

    return {};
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
        spdlog::warn("[PrecisionDiag] Precision.dll is loaded but has no RequestPluginAPI");
        return;
    }

    s_pApi = static_cast<IVPrecision4*>(pRequest(kInterfaceV4));
    if (!s_pApi)
    {
        spdlog::warn("[PrecisionDiag] Precision didn't give out its V4 API");
        return;
    }

    const uint8_t cResult = s_pApi->AddPreHitCallback(kPluginHandle, TPreHitCallback(&OnPreHit));
    spdlog::info("[PrecisionDiag] Precision found, pre-hit logging {}", cResult == 0 ? "on" : "not registered");
}

std::string DescribeTarget(Actor* apActor) noexcept
{
    if (!s_pApi || !apActor)
        return {};

    const ActorHandle cHandle{apActor->GetHandle().handle.iBits};
    return fmt::format(" [precision: active {}, controller hittable {}]", s_pApi->IsActorActive(cHandle) ? "yes" : "NO",
                       s_pApi->IsActorCharacterControllerHittable(cHandle) ? "yes" : "no");
}
} // namespace PrecisionDiagnostics
