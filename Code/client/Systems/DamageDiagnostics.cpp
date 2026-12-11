#include <TiltedOnlinePCH.h>

#include <Systems/DamageDiagnostics.h>
#include <Systems/PrecisionDiagnostics.h>

#include <World.h>
#include <Actor.h>
#include <PlayerCharacter.h>
#include <Games/ActorExtension.h>
#include <Forms/ActorValueInfo.h>
#include <Components.h>
#include <NetImmerse/NiNode.h>
#include <AI/AIProcess.h>
#include <Havok/bhkCharacterController.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>

namespace DamageDiagnostics
{
namespace
{
using Clock = std::chrono::steady_clock;

// How long events are kept to compare with later ones.
constexpr auto kHistory = std::chrono::milliseconds(2000);
// The same hit twice closer than this counts as one hit applied twice.
constexpr auto kSameHitWindow = std::chrono::milliseconds(150);
// Hits below this are damage-over-time ticks, too many and too small to log.
constexpr float kMinLoggedDamage = 1.f;
// A spell sent again to the same victim within this window is not logged again (cloaks and
// script spells such as Follower Delegate Spell re-apply every half second).
constexpr auto kRepeatedSpellWindow = std::chrono::seconds(30);

struct Record
{
    uint64_t Id = 0;
    Clock::time_point Time{};
    uint32_t SourceId = 0;
    uint32_t TargetId = 0;
    float Damage = 0.f;
};

std::mutex s_lock;
uint64_t s_nextId = 1;
std::deque<Record> s_localHits;
std::deque<Record> s_receivedHits;
std::deque<Record> s_broadcasts;
std::deque<Record> s_receivedSpells;
struct SentSpell
{
    Clock::time_point Time{};
    uint32_t CasterId = 0;
    uint32_t VictimId = 0;
    uint32_t EffectId = 0;
};
std::deque<SentSpell> s_sentSpells;

long long Ms(Clock::duration aDuration) noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(aDuration).count();
}

void Prune(std::deque<Record>& aRecords, Clock::time_point aNow) noexcept
{
    while (!aRecords.empty() && aNow - aRecords.front().Time > kHistory)
        aRecords.pop_front();
}

bool Close(float aA, float aB) noexcept
{
    return std::abs(aA - aB) <= std::max(0.5f, std::max(std::abs(aA), std::abs(aB)) * 0.05f);
}

// Pushes the record and returns the earlier one it duplicates, if any.
std::optional<Record> Track(std::deque<Record>& aRecords, const Record& acRecord) noexcept
{
    Prune(aRecords, acRecord.Time);
    std::optional<Record> twin;
    for (auto it = aRecords.rbegin(); it != aRecords.rend(); ++it)
    {
        if (acRecord.Time - it->Time > kSameHitWindow)
            break;
        if (it->SourceId == acRecord.SourceId && it->TargetId == acRecord.TargetId && Close(it->Damage, acRecord.Damage))
        {
            twin = *it;
            break;
        }
    }
    aRecords.push_back(acRecord);
    return twin;
}

const char* Role(Actor* apActor) noexcept
{
    if (!apActor)
        return "none";
    ActorExtension* pExtension = apActor->GetExtension();
    if (!pExtension)
        return "no-ext";
    if (pExtension->IsLocalPlayer())
        return "local player";
    if (pExtension->IsRemotePlayer())
        return "remote player";
    return pExtension->IsRemote() ? "remote npc" : "local npc";
}

bool IsPlayer(Actor* apActor) noexcept
{
    return apActor && apActor->GetExtension() && apActor->GetExtension()->IsPlayer();
}

std::string Describe(Actor* apActor)
{
    if (!apActor)
        return "none";
    const char* cpName = apActor->baseForm ? apActor->baseForm->GetName() : nullptr;
    return fmt::format("{}({:X}, {})", cpName && *cpName ? cpName : "?", apActor->formID, Role(apActor));
}

int32_t Difficulty() noexcept
{
    const auto* pPlayer = PlayerCharacter::Get();
    return pPlayer ? pPlayer->difficulty : -1;
}
} // namespace

uint64_t OnLocalHit(Actor* apHittee, Actor* apHitter, float aRawDamage, float aRealDamage, const char* acpPath) noexcept
{
    if (!apHittee || aRealDamage < kMinLoggedDamage || !(IsPlayer(apHittee) || IsPlayer(apHitter)))
        return 0;

    std::scoped_lock lock(s_lock);
    const Record cRecord{s_nextId++, Clock::now(), apHitter ? apHitter->formID : 0, apHittee->formID, aRawDamage};
    const auto cTwin = Track(s_localHits, cRecord);

    spdlog::info(
        "[DmgDiag] #{} HIT path={} hitter={} hittee={} raw={:.1f} real={:.1f} hp={:.1f}/{:.1f} diff={}", cRecord.Id, acpPath, Describe(apHitter), Describe(apHittee), aRawDamage,
        aRealDamage, apHittee->GetActorValue(ActorValueInfo::kHealth), apHittee->GetActorPermanentValue(ActorValueInfo::kHealth), Difficulty());
    if (cTwin)
        spdlog::warn("[DmgDiag] #{} FLAG DUP_LOCAL_HIT: same hitter, hittee and damage as #{} {} ms earlier", cRecord.Id, cTwin->Id, Ms(cRecord.Time - cTwin->Time));

    return cRecord.Id;
}

void OnDamageApplied(uint64_t aHitId, Actor* apHittee, float aHealthBefore) noexcept
{
    if (!apHittee || aHitId == 0)
        return;

    const float cHealthAfter = apHittee->GetActorValue(ActorValueInfo::kHealth);
    spdlog::info("[DmgDiag] #{} APPLIED hp {:.1f} -> {:.1f}", aHitId, aHealthBefore, cHealthAfter);
}

void OnPlayerHitSent(Actor* apHittee, Actor* apAttacker, float aPhysicalDamage) noexcept
{
    if (!apHittee || aPhysicalDamage < kMinLoggedDamage)
        return;

    std::scoped_lock lock(s_lock);
    const uint64_t cId = s_nextId++;
    spdlog::info(
        "[DmgDiag] #{} SENT hit attacker={} victim={} before-armor={:.1f}, the victim's client applies armor, block and difficulty", cId, Describe(apAttacker), Describe(apHittee),
        aPhysicalDamage);
}

void OnPlayerHitReceived(Actor* apAttacker, float aPhysicalDamage, float aAfterArmor, float aAfterPerks, float aHealthBefore, float aHealthAfter) noexcept
{
    if (aPhysicalDamage < kMinLoggedDamage)
        return;

    std::scoped_lock lock(s_lock);
    const Record cRecord{s_nextId++, Clock::now(), apAttacker ? apAttacker->formID : 0, 0x14, aPhysicalDamage};
    const auto cTwin = Track(s_receivedHits, cRecord);

    spdlog::info(
        "[DmgDiag] #{} RECV hit attacker={} before-armor={:.1f} after-armor-block={:.1f} after-perks={:.1f} hp {:.1f} -> {:.1f} diff={}", cRecord.Id, Describe(apAttacker),
        aPhysicalDamage, aAfterArmor, aAfterPerks, aHealthBefore, aHealthAfter, Difficulty());
    if (cTwin)
        spdlog::warn("[DmgDiag] #{} FLAG DUP_RECEIVED_HIT: same attacker and damage as #{} {} ms earlier", cRecord.Id, cTwin->Id, Ms(cRecord.Time - cTwin->Time));
}

void OnSpellHitSent(Actor* apHittee, Actor* apCaster, const char* acpSpellName, uint32_t aEffectId, float aMagnitude) noexcept
{
    if (!apHittee || aMagnitude < kMinLoggedDamage)
        return;

    std::scoped_lock lock(s_lock);

    const auto cNow = Clock::now();
    while (!s_sentSpells.empty() && cNow - s_sentSpells.front().Time > kRepeatedSpellWindow)
        s_sentSpells.pop_front();

    const uint32_t cCasterId = apCaster ? apCaster->formID : 0;
    for (const SentSpell& cSent : s_sentSpells)
    {
        if (cSent.CasterId == cCasterId && cSent.VictimId == apHittee->formID && cSent.EffectId == aEffectId)
            return;
    }

    s_sentSpells.push_back(SentSpell{cNow, cCasterId, apHittee->formID, aEffectId});
    const uint64_t cId = s_nextId++;

    spdlog::info(
        "[DmgDiag] #{} SENT spell caster={} victim={} spell={} effect={:X} magnitude={:.1f}, the victim's client applies resistances and difficulty", cId, Describe(apCaster),
        Describe(apHittee), acpSpellName && *acpSpellName ? acpSpellName : "?", aEffectId, aMagnitude);
}

void OnSpellHitReceived(Actor* apCaster, const char* acpSpellName, uint32_t aEffectId, float aMagnitude, bool aApplied, float aHealthBefore, float aHealthAfter) noexcept
{
    if (aMagnitude < kMinLoggedDamage)
        return;

    std::scoped_lock lock(s_lock);
    const Record cRecord{s_nextId++, Clock::now(), apCaster ? apCaster->formID : 0, aEffectId, aMagnitude};
    const auto cTwin = Track(s_receivedSpells, cRecord);

    // Health can drop a frame later, when the effect starts.
    spdlog::info(
        "[DmgDiag] #{} RECV spell caster={} spell={} effect={:X} magnitude={:.1f} applied={} hp {:.1f} -> {:.1f} diff={}", cRecord.Id, Describe(apCaster),
        acpSpellName && *acpSpellName ? acpSpellName : "?", aEffectId, aMagnitude, aApplied ? "yes" : "no", aHealthBefore, aHealthAfter, Difficulty());
    if (!aApplied)
        spdlog::warn("[DmgDiag] #{} FLAG SPELL_REFUSED: the game refused it, resisted in full, blocked by a condition or already active", cRecord.Id);
    if (cTwin)
        spdlog::warn("[DmgDiag] #{} FLAG DUP_RECEIVED_SPELL: same caster, effect and magnitude as #{} {} ms earlier", cRecord.Id, cTwin->Id, Ms(cRecord.Time - cTwin->Time));
}

void OnHealthBroadcastReceived(uint32_t aServerId, float aDelta) noexcept
{
    if (std::abs(aDelta) < kMinLoggedDamage)
        return;

    std::scoped_lock lock(s_lock);
    const Record cRecord{s_nextId++, Clock::now(), 0, aServerId, aDelta};
    if (const auto cTwin = Track(s_broadcasts, cRecord))
        spdlog::warn("[DmgDiag] FLAG DUP_BROADCAST: health delta {:.1f} for server id {:X} arrived twice within {} ms", aDelta, aServerId, Ms(cRecord.Time - cTwin->Time));
}
namespace
{
// Who counts as standing in front of a swing: within this distance of the attacker (a bit more than the longest reach,
// a werewolf's or a giant's) and this many degrees either side of where its body faces.
constexpr float kSwingRadius = 350.f;
constexpr float kSwingHalfAngle = 70.f;
// A hit this long after a swing logged as a miss belongs to that swing.
constexpr auto kLateHitWindow = std::chrono::milliseconds(1000);
// The 3D of an actor further than this from its reference counts as out of place.
constexpr float kOffset3DFlag = 30.f;

struct MissedSwing
{
    uint64_t Id = 0;
    Clock::time_point Time{};
    uint32_t AttackerId = 0;
};
std::deque<MissedSwing> s_missedSwings;
uint64_t s_nextSwingId = 1;

struct SwingCandidate
{
    Actor* pActor = nullptr;
    float Distance = 0.f;
    float Angle = 0.f;
    float HeightDiff = 0.f;
};

// Degrees between where apFrom's body faces and apTo, -180 to 180, positive to the right.
float AngleTo(Actor* apFrom, Actor* apTo) noexcept
{
    constexpr float kRadToDeg = 57.2957795f;
    const float cAngle = (std::atan2(apTo->position.x - apFrom->position.x, apTo->position.y - apFrom->position.y) - apFrom->rotation.z) * kRadToDeg;
    return std::remainder(cAngle, 360.f);
}

// Where the actor's 3D and collision are compared to its reference, which is what the game aims the swing with.
std::string DescribeBody(Actor* apActor)
{
    NiNode* pRoot = apActor->GetNiNode();
    if (!pRoot)
        return "no 3D";

    const NiPoint3 cRoot = pRoot->worldTranslate;
    const float cDx = cRoot.x - apActor->position.x;
    const float cDy = cRoot.y - apActor->position.y;
    const float cDz = cRoot.z - apActor->position.z;
    const float cOffset = std::sqrt(cDx * cDx + cDy * cDy + cDz * cDz);
    bhkCharacterController* pController = apActor->currentProcess ? apActor->currentProcess->GetCharController() : nullptr;

    // Where the physics has the character controller, which spells' aim and the game's own melee checks collide with.
    std::string controller = "NO CONTROLLER";
    if (pController)
    {
        // bhkCharacterController::GetPositionImpl(hkVector4&, bool applyCenterOffset), vtable slot 2, in Havok units.
        using TGetPosition = void(__fastcall*)(bhkCharacterController*, float*, bool);
        alignas(16) float position[4]{};
        (*reinterpret_cast<TGetPosition**>(pController))[2](pController, position, false);

        constexpr float kHavokToGame = 1.f / 0.0142875f;
        const float cCx = position[0] * kHavokToGame - apActor->position.x;
        const float cCy = position[1] * kHavokToGame - apActor->position.y;
        const float cCz = position[2] * kHavokToGame - apActor->position.z;
        const float cControllerOffset = std::sqrt(cCx * cCx + cCy * cCy + cCz * cCz);
        const char* cpState = pController->currentState == bhkCharacterController::kOnGround ? "on ground"
                              : pController->currentState == bhkCharacterController::kJumping ? "JUMPING"
                              : pController->currentState == bhkCharacterController::kInAir   ? "IN AIR"
                                                                                               : "other";
        controller = fmt::format("controller {:.0f} from ref (x {:+.0f}, y {:+.0f}, z {:+.0f}){}, {} (state {})", cControllerOffset, cCx, cCy, cCz,
                                 cControllerOffset > kOffset3DFlag ? " (OUT OF PLACE)" : "", cpState, static_cast<uint32_t>(pController->currentState));
    }

    return fmt::format("3D {:.0f} from ref{}, {}{}", cOffset, cOffset > kOffset3DFlag ? " (OUT OF PLACE)" : "", controller,
                       PrecisionDiagnostics::DescribeTarget(apActor));
}

std::vector<SwingCandidate> FindSwingCandidates(Actor* apAttacker)
{
    std::vector<SwingCandidate> candidates;

    const auto consider = [&](Actor* apActor)
    {
        if (!apActor || apActor == apAttacker || apActor->IsDead() || !apActor->GetNiNode())
            return;
        if (std::any_of(candidates.begin(), candidates.end(), [apActor](const SwingCandidate& acCandidate) { return acCandidate.pActor == apActor; }))
            return;

        const float cDx = apActor->position.x - apAttacker->position.x;
        const float cDy = apActor->position.y - apAttacker->position.y;
        const float cDistance = std::sqrt(cDx * cDx + cDy * cDy);
        const float cAngle = AngleTo(apAttacker, apActor);
        if (cDistance > kSwingRadius || std::abs(cAngle) > kSwingHalfAngle)
            return;

        candidates.push_back({apActor, cDistance, cAngle, apActor->position.z - apAttacker->position.z});
    };

    consider(PlayerCharacter::Get());

    auto view = World::Get().view<FormIdComponent>();
    for (const auto cEntity : view)
        consider(Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(cEntity).Id)));

    std::sort(candidates.begin(), candidates.end(), [](const SwingCandidate& acLeft, const SwingCandidate& acRight) { return acLeft.Distance < acRight.Distance; });
    return candidates;
}
} // namespace

namespace
{
// The game finds a swing's targets a frame or so after the hit frame (12 to 17 ms in the Dec 8 test), and Precision
// later still, so a swing is only judged once this has passed.
constexpr auto kSwingVerdictDelay = std::chrono::milliseconds(300);

struct PendingSwing
{
    uint64_t Id = 0;
    Clock::time_point Time{};
    uint32_t AttackerId = 0;
    std::string AttackerText;
    // Who stood in front within reach at the hit frame, empty if nobody.
    std::string InFront;
    bool InvolvesPlayer = false;
    std::vector<uint32_t> Hits;
    std::string HitsText;
    bool HitPlayer = false;
};
std::deque<PendingSwing> s_pendingSwings;

void AddHit(PendingSwing& aSwing, Actor* apHittee, uint32_t aHitteeId, Clock::time_point aNow)
{
    aSwing.HitsText += fmt::format("{}{} after {} ms", aSwing.Hits.empty() ? "" : ", ", apHittee ? Describe(apHittee) : fmt::format("{:X}", aHitteeId), Ms(aNow - aSwing.Time));
    aSwing.Hits.push_back(aHitteeId);
    aSwing.HitPlayer = aSwing.HitPlayer || IsPlayer(apHittee);
}

void Judge(const PendingSwing& acSwing)
{
    if (acSwing.Hits.empty())
    {
        // Nobody to hit or no player involved: a plain whiff, or NPCs missing each other, not logged.
        if (acSwing.InFront.empty() || !acSwing.InvolvesPlayer)
            return;

        spdlog::warn("[MeleeDiag] swing #{} by {} FLAG MISS: hit nothing within {} ms, in front within reach at the hit frame: {}", acSwing.Id, acSwing.AttackerText,
                     Ms(kSwingVerdictDelay), acSwing.InFront);
        s_missedSwings.push_back({acSwing.Id, acSwing.Time, acSwing.AttackerId});
        return;
    }

    bool hitTwice = false;
    for (const uint32_t cId : acSwing.Hits)
        hitTwice = hitTwice || std::count(acSwing.Hits.begin(), acSwing.Hits.end(), cId) > 1;

    // NPCs hitting NPCs is too common to log every time, only what involves a player or looks wrong.
    if (!acSwing.InvolvesPlayer && !acSwing.HitPlayer && !hitTwice)
        return;

    spdlog::info("[MeleeDiag] swing #{} by {} HIT {}", acSwing.Id, acSwing.AttackerText, acSwing.HitsText);
    if (hitTwice)
        spdlog::warn("[MeleeDiag] swing #{} FLAG MULTI_HIT: one swing hit the same target more than once", acSwing.Id);
}
} // namespace

void OnMeleeSwing(Actor* apAttacker, const uint32_t* apHitTargets, size_t aHitCount) noexcept
{
    if (!apAttacker)
        return;

    const auto cNow = Clock::now();

    PendingSwing swing{};
    swing.Time = cNow;
    swing.AttackerId = apAttacker->formID;
    swing.AttackerText = Describe(apAttacker);
    swing.InvolvesPlayer = IsPlayer(apAttacker);

    const auto cCandidates = FindSwingCandidates(apAttacker);
    for (size_t i = 0; i < cCandidates.size(); ++i)
    {
        const auto& cCandidate = cCandidates[i];
        swing.InvolvesPlayer = swing.InvolvesPlayer || IsPlayer(cCandidate.pActor);
        if (i < 4)
            swing.InFront += fmt::format("{}{} at {:.0f} units, {:.0f} deg, height {:+.0f}, {}", i ? "; " : "", Describe(cCandidate.pActor), cCandidate.Distance,
                                         cCandidate.Angle, cCandidate.HeightDiff, DescribeBody(cCandidate.pActor));
    }
    if (!swing.InFront.empty())
        swing.InFront += fmt::format(". Attacker: {}, in combat: {}", DescribeBody(apAttacker), apAttacker->IsInCombat());

    for (size_t i = 0; i < aHitCount; ++i)
        AddHit(swing, Cast<Actor>(TESForm::GetById(apHitTargets[i])), apHitTargets[i], cNow);

    std::lock_guard _(s_lock);
    swing.Id = s_nextSwingId++;
    s_pendingSwings.push_back(std::move(swing));
}

void OnMeleeHitOutsideSwing(Actor* apAttacker, Actor* apHittee) noexcept
{
    if (!apAttacker)
        return;

    const auto cNow = Clock::now();
    std::lock_guard _(s_lock);

    // The hit of a swing still waiting for its verdict, the latest one of this attacker.
    for (auto it = s_pendingSwings.rbegin(); it != s_pendingSwings.rend(); ++it)
    {
        if (it->AttackerId == apAttacker->formID)
        {
            AddHit(*it, apHittee, apHittee ? apHittee->formID : 0, cNow);
            return;
        }
    }

    for (auto it = s_missedSwings.rbegin(); it != s_missedSwings.rend(); ++it)
    {
        if (it->AttackerId != apAttacker->formID || cNow - it->Time > kLateHitWindow)
            continue;

        spdlog::warn("[MeleeDiag] swing #{} FLAG LATE_HIT: {} hit {} {} ms after this swing's hit frame, after it was logged as a miss", it->Id, Describe(apAttacker),
                     Describe(apHittee), Ms(cNow - it->Time));
        return;
    }
}

void Update() noexcept
{
    PrecisionDiagnostics::Update();

    const auto cNow = Clock::now();
    std::lock_guard _(s_lock);

    while (!s_missedSwings.empty() && cNow - s_missedSwings.front().Time > kHistory)
        s_missedSwings.pop_front();

    while (!s_pendingSwings.empty() && cNow - s_pendingSwings.front().Time > kSwingVerdictDelay)
    {
        Judge(s_pendingSwings.front());
        s_pendingSwings.pop_front();
    }
}
} // namespace DamageDiagnostics
