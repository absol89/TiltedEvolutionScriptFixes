#include <TiltedOnlinePCH.h>

#include <Systems/PrecisionDiagnostics.h>

#include <Actor.h>
#include <Games/ActorExtension.h>

#include <Havok/bhkCharacterController.h>
#include <AI/AIProcess.h>
#include <Forms/TESObjectCELL.h>

#include <algorithm>
#include <filesystem>
#include <chrono>
#include <cmath>
#include <functional>
#include <mutex>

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

// RE::hkpContactPointEvent, only the two bodies are read (hkpCollisionEvent::bodies at 0x08 and 0x10).
struct ContactPointEvent
{
    uint32_t Source;
    uint32_t Pad04;
    void* pBodies[2];
};
using TContactListenerCallback = std::function<void(const ContactPointEvent&)>;

// hkpRigidBody: the collidable is at 0x20 (hkpWorldObject::collidable) and its collision filter info at 0x20 + 0x24 + 0x08.
constexpr size_t kCollidableOffset = 0x20;
constexpr size_t kFilterInfoOffset = 0x4C;
// CollisionLayer values of Precision's own layers (PCH.h in Precision).
constexpr uint32_t kLayerCharController = 30;
constexpr uint32_t kLayerPrecisionAttack = 56;
constexpr uint32_t kLayerPrecisionBody = 57;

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
    virtual float GetAttackCollisionCapsuleLength(ActorHandle aActorHandle, uint8_t aCollisionType) const noexcept = 0;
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

std::string DescribeRef(TESObjectREFR* apRef);

// AttackCollision::HasHitRef(ObjectRefHandle) in Precision 2.0.6 (the build with this file size), at this RVA. Precision
// drops a contact when the attack collision already has the target in its hit list, which for actors never expires
// until the collision is removed. Hooked to log its answers for synced targets, it changes nothing.
constexpr uintmax_t kPrecision206FileSize = 1333760;
constexpr uintptr_t kHasHitRefRva = 0x3D080;
// AttackCollision::GetHitNPCCount reads this field.
constexpr size_t kHitNpcCountOffset = 0xBC;

using THasHitRef = bool (*)(void* apCollision, uint32_t aHandle);
THasHitRef s_realHasHitRef = nullptr;

struct HitRefQuery
{
    std::chrono::steady_clock::time_point Time{};
    void* pCollision = nullptr;
    uint32_t Handle = 0;
    bool Result = false;
    uint32_t NpcHits = 0;
};
std::mutex s_hitRefLock;
std::vector<HitRefQuery> s_newHitRefQueries;
std::vector<HitRefQuery> s_loggedHitRefQueries;

bool HookHasHitRef(void* apCollision, uint32_t aHandle)
{
    const bool cResult = s_realHasHitRef(apCollision, aHandle);

    HitRefQuery query{};
    query.Time = std::chrono::steady_clock::now();
    query.pCollision = apCollision;
    query.Handle = aHandle;
    query.Result = cResult;
    query.NpcHits = apCollision ? *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(apCollision) + kHitNpcCountOffset) : 0;

    std::lock_guard _(s_hitRefLock);
    if (s_newHitRefQueries.size() < 512)
        s_newHitRefQueries.push_back(query);
    return cResult;
}

void HookPrecisionHasHitRef(HMODULE ahPrecision)
{
    char path[MAX_PATH]{};
    if (!GetModuleFileNameA(ahPrecision, path, MAX_PATH))
        return;

    std::error_code error;
    const uintmax_t cSize = std::filesystem::file_size(path, error);
    if (error || cSize != kPrecision206FileSize)
    {
        spdlog::info("[PrecisionDiag] Precision.dll is {} bytes, not 2.0.6, hit list logging off", error ? 0 : cSize);
        return;
    }

    s_realHasHitRef = reinterpret_cast<THasHitRef>(reinterpret_cast<uintptr_t>(ahPrecision) + kHasHitRefRva);
    TP_HOOK_IMMEDIATE(&s_realHasHitRef, &HookHasHitRef);
    spdlog::info("[PrecisionDiag] hit list logging on");
}

using Clock = std::chrono::steady_clock;
// The same attacker, target and layer touching again within this window is not logged again (a swing makes contacts
// every physics step while the weapon is inside the body).
constexpr auto kRepeatedContactWindow = std::chrono::milliseconds(500);

// A contact of an attack collision with an actor, as the physics step saw it, before Precision's own filters.
struct Contact
{
    Clock::time_point Time{};
    uint32_t AttackerId = 0;
    uint32_t TargetId = 0;
    uint32_t AttackFilter = 0;
    uint32_t TargetFilter = 0;
    // The bone of the target's cloned skeleton that was touched, and the target's controller state at that moment.
    std::string TargetNode;
    int32_t TargetState = -1;
    // The attack body's speed (hkpRigidBody::motion at 0x150, linear velocity at +0xE0, angular at +0xF0) and the
    // length of the attacker's current attack collision as Precision sees it (0: none). Precision drops a contact
    // when the weapon's point velocity is zero, or when it finds no attack collision for the touching body.
    float AttackLinearSpeed = 0.f;
    float AttackAngularSpeed = 0.f;
    float CurrentCapsuleLength = -1.f;
    bool GaveSpeed = false;
};
std::mutex s_contactLock;
std::vector<Contact> s_newContacts;
std::vector<Contact> s_loggedContacts;

uint32_t FilterInfo(void* apBody) noexcept
{
    return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(apBody) + kFilterInfoOffset);
}

// TESHavokUtilities::FindCollidableObject, the node of a collidable. NiObjectNET::name (a BSFixedString) is at 0x10.
std::string FindCollidableNodeName(void* apBody) noexcept
{
    using TFindCollidableObject = void*(void*);
    POINTER_SKYRIMSE(TFindCollidableObject, s_findCollidableObject, 15870);
    void* pNode = s_findCollidableObject.Get()(static_cast<uint8_t*>(apBody) + kCollidableOffset);
    if (!pNode)
        return "?";
    const char* cpName = *reinterpret_cast<const char**>(static_cast<uint8_t*>(pNode) + 0x10);
    return cpName ? cpName : "?";
}

TESObjectREFR* FindCollidableRef(void* apBody) noexcept
{
    using TFindCollidableRef = TESObjectREFR*(void*);
    POINTER_SKYRIMSE(TFindCollidableRef, s_findCollidableRef, 26003);
    return s_findCollidableRef.Get()(static_cast<uint8_t*>(apBody) + kCollidableOffset);
}

const char* LayerName(uint32_t aFilter) noexcept
{
    switch (aFilter & 0x7F)
    {
    case kLayerCharController: return "char controller";
    case kLayerPrecisionAttack: return "precision attack";
    case kLayerPrecisionBody: return "precision body";
    default: return nullptr;
    }
}

std::string DescribeFilter(uint32_t aFilter)
{
    const char* cpName = LayerName(aFilter);
    return cpName ? fmt::format("{} group {}", cpName, aFilter >> 16) : fmt::format("layer {} group {}", aFilter & 0x7F, aFilter >> 16);
}

// Runs in the physics step, possibly on a worker thread, for every contact Precision's listener gets before it filters
// it. Only records, the logging happens in Update().
void OnContact(const ContactPointEvent& acEvent)
{
    void* pBodyA = acEvent.pBodies[0];
    void* pBodyB = acEvent.pBodies[1];
    if (!pBodyA || !pBodyB)
        return;

    const uint32_t cFilterA = FilterInfo(pBodyA);
    const uint32_t cFilterB = FilterInfo(pBodyB);
    const bool cAttackA = (cFilterA & 0x7F) == kLayerPrecisionAttack;
    const bool cAttackB = (cFilterB & 0x7F) == kLayerPrecisionAttack;
    if (cAttackA == cAttackB)
        return;

    void* pAttackBody = cAttackA ? pBodyA : pBodyB;
    void* pTargetBody = cAttackA ? pBodyB : pBodyA;

    TESObjectREFR* pTarget = FindCollidableRef(pTargetBody);
    Actor* pTargetActor = pTarget ? Cast<Actor>(pTarget) : nullptr;
    if (!pTargetActor)
        return;
    TESObjectREFR* pAttacker = FindCollidableRef(pAttackBody);

    Contact contact{};
    contact.Time = Clock::now();
    contact.AttackerId = pAttacker ? pAttacker->formID : 0;
    contact.TargetId = pTarget->formID;
    contact.AttackFilter = FilterInfo(pAttackBody);
    contact.TargetFilter = FilterInfo(pTargetBody);
    contact.TargetNode = FindCollidableNodeName(pTargetBody);
    {
        auto* pVelocities = reinterpret_cast<float*>(static_cast<uint8_t*>(pAttackBody) + 0x150 + 0xE0);
        contact.AttackLinearSpeed = std::sqrt(pVelocities[0] * pVelocities[0] + pVelocities[1] * pVelocities[1] + pVelocities[2] * pVelocities[2]);
        contact.AttackAngularSpeed = std::sqrt(pVelocities[4] * pVelocities[4] + pVelocities[5] * pVelocities[5] + pVelocities[6] * pVelocities[6]);

        // Right after this callback Precision drops the contact if the weapon's point velocity is zero (and the
        // hand's body has none either). The attack collider's velocity often reads zero against synced targets,
        // so most swings at them were dropped although the weapon was in their body. A contact of a local
        // attacker's weapon with a remote actor gets a small velocity from the attacker towards the target.
        Actor* pAttackerActor = pAttacker ? Cast<Actor>(pAttacker) : nullptr;
        ActorExtension* pAttackerExtension = pAttackerActor ? pAttackerActor->GetExtension() : nullptr;
        ActorExtension* pTargetExtension = pTargetActor->GetExtension();
        if (pAttackerExtension && pAttackerExtension->IsLocal() && pTargetExtension && pTargetExtension->IsRemote() && contact.AttackLinearSpeed < 1e-4f &&
            contact.AttackAngularSpeed < 1e-4f)
        {
            float dx = pTargetActor->position.x - pAttackerActor->position.x;
            float dy = pTargetActor->position.y - pAttackerActor->position.y;
            const float cLength = std::sqrt(dx * dx + dy * dy);
            if (cLength > 1.f)
            {
                // Havok units per second, a slow swing.
                constexpr float kSpeed = 1.f;
                pVelocities[0] = dx / cLength * kSpeed;
                pVelocities[1] = dy / cLength * kSpeed;
                pVelocities[2] = 0.f;
                contact.GaveSpeed = true;
            }
        }
    }
    if (Actor* pAttackerActor = pAttacker ? Cast<Actor>(pAttacker) : nullptr)
    {
        constexpr uint8_t kCurrentCollision = 1; // RequestedAttackCollisionType::Current
        contact.CurrentCapsuleLength = s_pApi->GetAttackCollisionCapsuleLength(ActorHandle{pAttackerActor->GetHandle().handle.iBits}, kCurrentCollision);
    }
    if (bhkCharacterController* pController = pTargetActor->currentProcess ? pTargetActor->currentProcess->GetCharController() : nullptr)
    {
        contact.TargetState = static_cast<int32_t>(pController->currentState);

        // Precision checks the target's jump iframes right after this callback. Moving a remote actor to its synced
        // position can flag its controller as in the air again after Actor::Update put it on the ground, so it is put
        // back on the ground here too. Logged with the state it had.
        ActorExtension* pExtension = pTargetActor->GetExtension();
        if (pExtension && pExtension->IsRemote() &&
            (pController->currentState == bhkCharacterController::kJumping || pController->currentState == bhkCharacterController::kInAir))
            pController->currentState = bhkCharacterController::kOnGround;
    }

    std::lock_guard _(s_contactLock);
    if (s_newContacts.size() < 512)
        s_newContacts.push_back(contact);
}

bool InvolvesSync(Actor* apActor) noexcept
{
    return apActor && apActor->GetExtension() && (apActor->GetExtension()->IsRemote() || apActor->GetExtension()->IsLocalPlayer());
}

// What Precision's contact listener checks after its callbacks, in its order: the hostility and teammate checks only
// while the attacker is in combat, then iframes (jump iframes: a humanoid whose controller is jumping or in the air can
// only be hit on the upper body), then no damage to a target in a killmove.
std::string DescribeFilterInputs(Actor* apAttacker, Actor* apTarget)
{
    if (!apAttacker || !apTarget)
        return {};

    TP_THIS_FUNCTION(TIsHostileToActor, bool, Actor, Actor*);
    POINTER_SKYRIMSE(TIsHostileToActor, s_isHostileToActor, 37537);
    const bool cHostile = TiltedPhoques::ThisCall(s_isHostileToActor, apTarget, apAttacker);

    constexpr uint32_t kPlayerTeammate = 1u << 26; // Actor::boolBits (flags1)
    constexpr uint32_t kInKillMove = 1u << 14;     // Actor::boolFlags (flags2)

    std::string state = "no controller";
    if (bhkCharacterController* pController = apTarget->currentProcess ? apTarget->currentProcess->GetCharController() : nullptr)
        state = pController->currentState == bhkCharacterController::kOnGround ? "on ground"
                : pController->currentState == bhkCharacterController::kJumping ? "JUMPING"
                : pController->currentState == bhkCharacterController::kInAir   ? "IN AIR"
                                                                               : fmt::format("state {}", static_cast<uint32_t>(pController->currentState));

    // Actor::IsGhost: Precision gives ghosts iframes, no hit lands on them.
    TP_THIS_FUNCTION(TIsGhost, bool, Actor);
    POINTER_SKYRIMSE(TIsGhost, s_isGhost, 37275);
    const bool cGhost = TiltedPhoques::ThisCall(s_isGhost, apTarget);

    return fmt::format(" | attacker in combat {}, target in combat {}, target hostile to attacker {}, target teammate {}, target {} now, target in killmove {}, target ghost {}",
                       apAttacker->IsInCombat(), apTarget->IsInCombat(), cHostile, (apTarget->flags1 & kPlayerTeammate) != 0, state,
                       (apTarget->flags2 & kInKillMove) != 0, cGhost);
}

// Logs what HasHitRef answered about synced targets: true means the contact was dropped as already hit.
void FlushHitRefQueries()
{
    std::vector<HitRefQuery> queries;
    {
        std::lock_guard _(s_hitRefLock);
        queries.swap(s_newHitRefQueries);
    }

    const auto cNow = std::chrono::steady_clock::now();
    std::erase_if(s_loggedHitRefQueries, [cNow](const HitRefQuery& acQuery) { return cNow - acQuery.Time > std::chrono::milliseconds(500); });

    for (const HitRefQuery& cQuery : queries)
    {
        const bool cRepeated = std::any_of(s_loggedHitRefQueries.begin(), s_loggedHitRefQueries.end(), [&cQuery](const HitRefQuery& acLogged)
                                           { return acLogged.pCollision == cQuery.pCollision && acLogged.Handle == cQuery.Handle && acLogged.Result == cQuery.Result; });
        if (cRepeated)
            continue;

        Actor* pTarget = Cast<Actor>(TESObjectREFR::GetByHandle(cQuery.Handle));
        if (!pTarget || !pTarget->GetExtension() || !pTarget->GetExtension()->IsRemote())
            continue;

        s_loggedHitRefQueries.push_back(cQuery);
        spdlog::info("[PrecisionDiag] hit list: collision {} asked about {} (handle {:X}): {}, NPC hits on this collision {}", fmt::ptr(cQuery.pCollision), DescribeRef(pTarget),
                     cQuery.Handle, cQuery.Result ? "ALREADY HIT, contact dropped" : "not hit yet", cQuery.NpcHits);
    }
}

void FlushContacts()
{
    std::vector<Contact> contacts;
    {
        std::lock_guard _(s_contactLock);
        contacts.swap(s_newContacts);
    }

    const auto cNow = Clock::now();
    std::erase_if(s_loggedContacts, [cNow](const Contact& acContact) { return cNow - acContact.Time > kRepeatedContactWindow; });

    for (const Contact& cContact : contacts)
    {
        const bool cRepeated = std::any_of(s_loggedContacts.begin(), s_loggedContacts.end(), [&cContact](const Contact& acLogged)
                                           { return acLogged.AttackerId == cContact.AttackerId && acLogged.TargetId == cContact.TargetId && acLogged.TargetNode == cContact.TargetNode; });
        if (cRepeated)
            continue;

        Actor* pAttacker = Cast<Actor>(TESForm::GetById(cContact.AttackerId));
        Actor* pTarget = Cast<Actor>(TESForm::GetById(cContact.TargetId));
        if (!InvolvesSync(pAttacker) && !InvolvesSync(pTarget))
            continue;

        s_loggedContacts.push_back(cContact);
        const char* cpState = cContact.TargetState == bhkCharacterController::kOnGround ? "on ground"
                              : cContact.TargetState == bhkCharacterController::kJumping ? "JUMPING"
                              : cContact.TargetState == bhkCharacterController::kInAir   ? "IN AIR"
                              : cContact.TargetState < 0                                 ? "no controller"
                                                                                         : "other";
        spdlog::info("[PrecisionDiag] contact: {:X} ({}) touched {} on its {} bone \"{}\", controller {} at contact, weapon speed {:.2f} (spin {:.2f}){}, attack collision length {:.0f}{}",
                     cContact.AttackerId, DescribeFilter(cContact.AttackFilter), DescribeRef(pTarget), DescribeFilter(cContact.TargetFilter), cContact.TargetNode, cpState,
                     cContact.AttackLinearSpeed, cContact.AttackAngularSpeed, cContact.GaveSpeed ? " GIVEN SPEED" : "", cContact.CurrentCapsuleLength, DescribeFilterInputs(pAttacker, pTarget));
    }
}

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
    if (InvolvesSync(pAttacker) || InvolvesSync(pTarget))
        spdlog::info("[PrecisionDiag] pre-hit: {:X} hit {}", pAttacker ? pAttacker->formID : 0, DescribeRef(acHitData.pTarget));

    return {};
}
} // namespace

void Update() noexcept
{
    if (s_initialized)
    {
        if (s_pApi)
        {
            FlushContacts();
            FlushHitRefQueries();
        }
        return;
    }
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

    HookPrecisionHasHitRef(hPrecision);

    const uint8_t cResult = s_pApi->AddPreHitCallback(kPluginHandle, TPreHitCallback(&OnPreHit));
    const uint8_t cContactResult = s_pApi->AddContactListenerCallback(kPluginHandle, TContactListenerCallback(&OnContact));
    spdlog::info("[PrecisionDiag] Precision found, pre-hit logging {}, contact logging {}", cResult == 0 ? "on" : "not registered", cContactResult == 0 ? "on" : "not registered");
}

std::string DescribeTarget(Actor* apActor) noexcept
{
    if (!s_pApi || !apActor)
        return {};

    const ActorHandle cHandle{apActor->GetHandle().handle.iBits};

    // The char controller's collision group. Havok never lets two bodies of the same group collide, and Precision
    // gives an actor's attack and cloned body colliders the group of its root collision.
    std::string group = "no controller";
    if (bhkCharacterController* pController = apActor->currentProcess ? apActor->currentProcess->GetCharController() : nullptr)
    {
        using TGetCollisionFilterInfo = void(__fastcall*)(bhkCharacterController*, uint32_t&);
        uint32_t filter = 0;
        (*reinterpret_cast<TGetCollisionFilterInfo**>(pController))[8](pController, filter);
        const uint16_t cGroup = static_cast<uint16_t>(filter >> 16);
        group = fmt::format("group {}{}", cGroup, s_pApi->IsActorActiveCollisionGroup(cGroup) ? "" : " (not a precision group)");
    }

    using TGetbhkWorld = void*(TESObjectCELL*);
    POINTER_SKYRIMSE(TGetbhkWorld, s_getbhkWorld, 18995);
    TESObjectCELL* pCell = apActor->GetParentCellEx();
    void* pWorld = pCell ? s_getbhkWorld.Get()(pCell) : nullptr;

    return fmt::format(" [precision: active {}, controller hittable {}, {}, cell {:X}, havok world {}]", s_pApi->IsActorActive(cHandle) ? "yes" : "NO",
                       s_pApi->IsActorCharacterControllerHittable(cHandle) ? "yes" : "no", group, pCell ? pCell->formID : 0, fmt::ptr(pWorld));
}
} // namespace PrecisionDiagnostics
