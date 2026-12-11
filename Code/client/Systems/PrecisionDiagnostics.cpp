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
#include <unordered_map>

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

// RE::hkpContactPointEvent, only the two bodies (hkpCollisionEvent::bodies at 0x08 and 0x10) and the contact point
// (0x28, an hkContactPoint whose position is its first hkVector4) are read.
struct ContactPointEvent
{
    uint32_t Source;
    uint32_t Pad04;
    void* pBodies[2];
    void* pContactMgr;
    uint32_t Type;
    uint32_t Pad24;
    const float* pContactPoint;
};
static_assert(offsetof(ContactPointEvent, pContactPoint) == 0x28);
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
// Precision's internals are hooked (2.0.6 only): contacts get the step that dropped them.
bool s_hooksOn = false;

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

// What ContactListener::ContactPointCallback (RVA 0x44BC0 in 2.0.6) checks between the contact listener callbacks and
// AttackCollision::HasHitRef, for an attack body touching an actor, read from the 2.0.6 binary and its PDB:
//  1. the attack body's user data (the attacker) must be a Character, else the contact is dropped;
//  2. PrecisionHandler::GetAttackCollision(attacker handle, node of the attack body) must find a collision, else dropped;
//  3. that collision must not be recoiling (AttackCollision::bIsRecoiling), else dropped;
//  4. the attack body's point velocity at the contact (linear + angular x (contact - center of mass)) must not be
//     zero within 0.001; if it is, GetParentNodePointVelocity on the attack node is used, and zero again drops it;
//  5. weapon-weapon and weapon-projectile contacts go to their own callbacks (not an actor body, not logged here);
//  6. an attacker touching its own body is dropped.
// The contact callback records the contact's inputs and parks it per thread, then the hooks below fill in what
// Precision saw, and the contact is logged with the step that stopped it.
constexpr uintptr_t kGetAttackCollisionRva = 0x65680;      // PrecisionHandler::GetAttackCollision(ActorHandle, NiAVObject*)
constexpr uintptr_t kGetParentNodePointVelocityRva = 0x46F00; // GetParentNodePointVelocity(hkVector4&, NiAVObject*, const hkVector4&)
// AttackCollision::bIsRecoiling (2.0.6 PDB).
constexpr size_t kIsRecoilingOffset = 0x64;
// hkpRigidBody (hkpEntity::motion at 0x150): center of mass at 0x1C0, linear velocity at 0x230, angular at 0x240.
constexpr size_t kCenterOfMassOffset = 0x1C0;
constexpr size_t kLinearVelocityOffset = 0x230;
constexpr size_t kAngularVelocityOffset = 0x240;
// Precision's zero test for the point velocity.
constexpr float kZeroVelocity = 0.001f;

using TGetAttackCollision = void** (*)(void* apHandler, void** apResult, uint32_t aActorHandle, void* apNode);
TGetAttackCollision s_realGetAttackCollision = nullptr;
using TGetParentNodePointVelocity = float* (*)(float* apResult, void* apNode, const float* apPoint);
TGetParentNodePointVelocity s_realGetParentNodePointVelocity = nullptr;
thread_local int s_parentVelocityDepth = 0;

void OnHasHitRefForPending(uint32_t aHandle, bool aResult) noexcept;
void OnGetAttackCollisionForPending(void* apNode, void* apCollision) noexcept;
void OnParentVelocityForPending(const float* apVelocity) noexcept;

void** HookGetAttackCollision(void* apHandler, void** apResult, uint32_t aActorHandle, void* apNode)
{
    void** pResult = s_realGetAttackCollision(apHandler, apResult, aActorHandle, apNode);
    OnGetAttackCollisionForPending(apNode, pResult ? pResult[0] : nullptr);
    return pResult;
}

// Recursive in Precision (it walks up to the first parent with a collision object), only the outermost answer counts.
float* HookGetParentNodePointVelocity(float* apResult, void* apNode, const float* apPoint)
{
    ++s_parentVelocityDepth;
    float* pResult = s_realGetParentNodePointVelocity(apResult, apNode, apPoint);
    --s_parentVelocityDepth;
    if (s_parentVelocityDepth == 0)
        OnParentVelocityForPending(pResult);
    return pResult;
}

bool HookHasHitRef(void* apCollision, uint32_t aHandle)
{
    const bool cResult = s_realHasHitRef(apCollision, aHandle);
    OnHasHitRefForPending(aHandle, cResult);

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

    const uintptr_t cBase = reinterpret_cast<uintptr_t>(ahPrecision);
    s_realHasHitRef = reinterpret_cast<THasHitRef>(cBase + kHasHitRefRva);
    TP_HOOK_IMMEDIATE(&s_realHasHitRef, &HookHasHitRef);
    s_realGetAttackCollision = reinterpret_cast<TGetAttackCollision>(cBase + kGetAttackCollisionRva);
    TP_HOOK_IMMEDIATE(&s_realGetAttackCollision, &HookGetAttackCollision);
    s_realGetParentNodePointVelocity = reinterpret_cast<TGetParentNodePointVelocity>(cBase + kGetParentNodePointVelocityRva);
    TP_HOOK_IMMEDIATE(&s_realGetParentNodePointVelocity, &HookGetParentNodePointVelocity);
    s_hooksOn = true;
    spdlog::info("[PrecisionDiag] hit list and drop step logging on");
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

    // What Precision's own checks saw, filled in by the hooks (see the list above HookGetAttackCollision).
    uint32_t TargetHandle = 0;
    void* pAttackNode = nullptr;
    bool AttackerIsCharacter = false;
    bool SelfHit = false;
    // The point velocity at the contact as Precision computes it, after the speed given above.
    float PointSpeed = 0.f;
    bool CollisionLookedUp = false;
    bool CollisionNodeMatched = false;
    bool CollisionFound = false;
    bool CollisionRecoiling = false;
    bool ParentVelocityAsked = false;
    float ParentSpeed = 0.f;
    bool HitListAsked = false;
    bool HitListAlreadyHit = false;
    // The step that stopped the contact, as logged.
    std::string Verdict;
};
std::mutex s_contactLock;
std::vector<Contact> s_newContacts;
std::vector<Contact> s_loggedContacts;
// The contact each physics thread is going through Precision's checks with, keyed by thread id.
std::unordered_map<uint32_t, Contact> s_pendingContacts;
// A parked contact whose checks didn't finish (no further call seen) is logged after this long.
constexpr auto kPendingTimeout = std::chrono::milliseconds(200);

float Length3(const float* apVector) noexcept
{
    return std::sqrt(apVector[0] * apVector[0] + apVector[1] * apVector[1] + apVector[2] * apVector[2]);
}

bool IsZeroVelocity(const float* apVector) noexcept
{
    return std::abs(apVector[0]) <= kZeroVelocity && std::abs(apVector[1]) <= kZeroVelocity && std::abs(apVector[2]) <= kZeroVelocity;
}

// The step of Precision's checks that stopped the contact, in Precision's order.
std::string DescribeVerdict(const Contact& acContact)
{
    if (!s_hooksOn)
        return {};
    if (!acContact.AttackerIsCharacter)
        return "DROPPED: attacker is not a Character";
    if (!acContact.CollisionLookedUp)
        return "DROPPED before the attack collision lookup (no lookup seen)";
    if (!acContact.CollisionFound)
        return fmt::format("DROPPED: no attack collision for the touching body{}", acContact.CollisionNodeMatched ? "" : " (lookup node differs from the body's node)");
    if (acContact.CollisionRecoiling)
        return "DROPPED: attack collision is recoiling";
    if (acContact.ParentVelocityAsked && acContact.ParentSpeed <= kZeroVelocity)
        return fmt::format("DROPPED: weapon point velocity zero ({:.4f}) and parent node velocity zero ({:.4f})", acContact.PointSpeed, acContact.ParentSpeed);
    if (acContact.SelfHit)
        return "DROPPED: attacker touched its own body";
    const std::string cVelocity = acContact.ParentVelocityAsked ? fmt::format("point velocity {:.4f}, parent node velocity {:.4f}", acContact.PointSpeed, acContact.ParentSpeed)
                                                                : fmt::format("point velocity {:.4f}", acContact.PointSpeed);
    if (!acContact.HitListAsked)
        return fmt::format("DROPPED after the velocity check, before the hit list ({}; no hit list query seen)", cVelocity);
    return fmt::format("passed to the hit list: {} ({})", acContact.HitListAlreadyHit ? "already hit" : "NOT HIT YET, hit goes on", cVelocity);
}

// Moves the calling thread's parked contact to the log queue. Holds s_contactLock.
void FinishPendingLocked(uint32_t aThreadId) noexcept
{
    auto it = s_pendingContacts.find(aThreadId);
    if (it == s_pendingContacts.end())
        return;
    if (s_newContacts.size() < 512)
        s_newContacts.push_back(std::move(it->second));
    s_pendingContacts.erase(it);
}

void OnGetAttackCollisionForPending(void* apNode, void* apCollision) noexcept
{
    std::lock_guard _(s_contactLock);
    auto it = s_pendingContacts.find(GetCurrentThreadId());
    if (it == s_pendingContacts.end() || it->second.CollisionLookedUp)
        return;
    Contact& contact = it->second;
    contact.CollisionLookedUp = true;
    contact.CollisionNodeMatched = apNode == contact.pAttackNode;
    contact.CollisionFound = apCollision != nullptr;
    contact.CollisionRecoiling = apCollision && *(static_cast<uint8_t*>(apCollision) + kIsRecoilingOffset) != 0;
    if (!contact.CollisionFound || contact.CollisionRecoiling)
        FinishPendingLocked(GetCurrentThreadId());
}

void OnParentVelocityForPending(const float* apVelocity) noexcept
{
    std::lock_guard _(s_contactLock);
    auto it = s_pendingContacts.find(GetCurrentThreadId());
    if (it == s_pendingContacts.end() || !it->second.CollisionLookedUp || it->second.ParentVelocityAsked)
        return;
    Contact& contact = it->second;
    contact.ParentVelocityAsked = true;
    contact.ParentSpeed = apVelocity ? Length3(apVelocity) : 0.f;
    if (!apVelocity || IsZeroVelocity(apVelocity))
        FinishPendingLocked(GetCurrentThreadId());
}

void OnHasHitRefForPending(uint32_t aHandle, bool aResult) noexcept
{
    std::lock_guard _(s_contactLock);
    auto it = s_pendingContacts.find(GetCurrentThreadId());
    if (it == s_pendingContacts.end() || it->second.TargetHandle != aHandle)
        return;
    it->second.HitListAsked = true;
    it->second.HitListAlreadyHit = aResult;
    FinishPendingLocked(GetCurrentThreadId());
}

uint32_t FilterInfo(void* apBody) noexcept
{
    return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(apBody) + kFilterInfoOffset);
}

// TESHavokUtilities::FindCollidableObject, the node of a collidable. NiObjectNET::name (a BSFixedString) is at 0x10.
void* FindCollidableObjectNode(void* apBody) noexcept
{
    using TFindCollidableObject = void*(void*);
    POINTER_SKYRIMSE(TFindCollidableObject, s_findCollidableObject, 15870);
    return s_findCollidableObject.Get()(static_cast<uint8_t*>(apBody) + kCollidableOffset);
}

std::string FindCollidableNodeName(void* apBody) noexcept
{
    void* pNode = FindCollidableObjectNode(apBody);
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

    // The inputs of Precision's own checks (see the list above HookGetAttackCollision).
    contact.TargetHandle = pTarget->GetHandle().handle.iBits;
    contact.pAttackNode = FindCollidableObjectNode(pAttackBody);
    contact.AttackerIsCharacter = pAttacker && Cast<Actor>(pAttacker) != nullptr;
    contact.SelfHit = pAttacker == pTarget;
    if (acEvent.pContactPoint)
    {
        const auto* pBody = static_cast<const uint8_t*>(pAttackBody);
        const auto* pLinear = reinterpret_cast<const float*>(pBody + kLinearVelocityOffset);
        const auto* pAngular = reinterpret_cast<const float*>(pBody + kAngularVelocityOffset);
        const auto* pCenter = reinterpret_cast<const float*>(pBody + kCenterOfMassOffset);
        const float cArm[3] = {acEvent.pContactPoint[0] - pCenter[0], acEvent.pContactPoint[1] - pCenter[1], acEvent.pContactPoint[2] - pCenter[2]};
        const float cPoint[3] = {pLinear[0] + pAngular[1] * cArm[2] - pAngular[2] * cArm[1], pLinear[1] + pAngular[2] * cArm[0] - pAngular[0] * cArm[2],
                                 pLinear[2] + pAngular[0] * cArm[1] - pAngular[1] * cArm[0]};
        contact.PointSpeed = Length3(cPoint);
    }

    std::lock_guard _(s_contactLock);
    const uint32_t cThreadId = GetCurrentThreadId();
    // A contact still parked on this thread got no further call from Precision.
    FinishPendingLocked(cThreadId);
    if (!s_hooksOn || !contact.AttackerIsCharacter)
    {
        if (s_newContacts.size() < 512)
            s_newContacts.push_back(std::move(contact));
        return;
    }
    s_pendingContacts[cThreadId] = std::move(contact);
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
    const auto cNow = Clock::now();
    std::vector<Contact> contacts;
    {
        std::lock_guard _(s_contactLock);
        for (auto it = s_pendingContacts.begin(); it != s_pendingContacts.end();)
        {
            if (cNow - it->second.Time > kPendingTimeout)
            {
                if (s_newContacts.size() < 512)
                    s_newContacts.push_back(std::move(it->second));
                it = s_pendingContacts.erase(it);
            }
            else
                ++it;
        }
        contacts.swap(s_newContacts);
    }

    std::erase_if(s_loggedContacts, [cNow](const Contact& acContact) { return cNow - acContact.Time > kRepeatedContactWindow; });

    for (Contact& contact : contacts)
    {
        // A contact is logged again within the window when Precision's checks ended differently for it.
        contact.Verdict = DescribeVerdict(contact);
        const Contact& cContact = contact;
        const bool cRepeated = std::any_of(s_loggedContacts.begin(), s_loggedContacts.end(), [&cContact](const Contact& acLogged)
                                           {
                                               return acLogged.AttackerId == cContact.AttackerId && acLogged.TargetId == cContact.TargetId && acLogged.TargetNode == cContact.TargetNode &&
                                                      acLogged.Verdict == cContact.Verdict;
                                           });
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
        spdlog::info("[PrecisionDiag] contact: {:X} ({}) touched {} on its {} bone \"{}\", controller {} at contact, weapon speed {:.2f} (spin {:.2f}){}, attack collision length {:.0f}{}{}{}",
                     cContact.AttackerId, DescribeFilter(cContact.AttackFilter), DescribeRef(pTarget), DescribeFilter(cContact.TargetFilter), cContact.TargetNode, cpState,
                     cContact.AttackLinearSpeed, cContact.AttackAngularSpeed, cContact.GaveSpeed ? " GIVEN SPEED" : "", cContact.CurrentCapsuleLength, DescribeFilterInputs(pAttacker, pTarget),
                     cContact.Verdict.empty() ? "" : " | precision: ", cContact.Verdict);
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
