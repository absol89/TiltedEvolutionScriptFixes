#include <Services/CombatService.h>
#include <Services/TransportService.h>

#include <Events/UpdateEvent.h>
#include <Events/ProjectileLaunchedEvent.h>
#include <Events/HitEvent.h>
#include <Systems/PvpHostilitySystem.h>
#include <Messages/NotifyPvpAggression.h>
#include <Systems/DamageDiagnostics.h>
#include <Systems/PrecisionCompatibility.h>

#include <Messages/ProjectileLaunchRequest.h>
#include <Messages/NotifyProjectileLaunch.h>

#include <Systems/ModSystem.h>
#include <World.h>

#include <Projectiles/Projectile.h>
#include <Forms/TESObjectWEAP.h>
#include <Forms/TESAmmo.h>
#include <Games/ActorExtension.h>
#include <Actor.h>
#include <PlayerCharacter.h>

namespace
{
// How long after the last hit between two players the local summons keep attacking the other player.
constexpr float kSummonAggroSeconds = 30.f;
// How often local summons look for the closest enemy of a hostile player's side, and how far they look.
constexpr float kSummonRetargetSeconds = 1.f;
constexpr float kSummonRetargetRange = 4096.f;
// A summon only switches to another enemy when that one is closer than this share of the distance to its target.
constexpr float kSummonRetargetCloserRatio = 0.75f;
}

CombatService::CombatService(World& aWorld, TransportService& aTransport, entt::dispatcher& aDispatcher)
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&CombatService::OnUpdate>(this);
    m_hitConnection = aDispatcher.sink<HitEvent>().connect<&CombatService::OnHitEvent>(this);
    m_pvpAggressionConnection = aDispatcher.sink<NotifyPvpAggression>().connect<&CombatService::OnNotifyPvpAggression>(this);
    m_localComponentRemoved = m_world.on_destroy<LocalComponent>().connect<&CombatService::OnLocalComponentRemoved>(this);
    m_projectileLaunchedConnection = aDispatcher.sink<ProjectileLaunchedEvent>().connect<&CombatService::OnProjectileLaunchedEvent>(this);
    m_projectileLaunchConnection = aDispatcher.sink<NotifyProjectileLaunch>().connect<&CombatService::OnNotifyProjectileLaunch>(this);
}

void CombatService::OnUpdate(const UpdateEvent& acEvent) const noexcept
{
    RunTargetUpdates(static_cast<float>(acEvent.Delta));
    PvpHostilitySystem::Update(static_cast<float>(acEvent.Delta));
    RunSummonTargetUpdates(static_cast<float>(acEvent.Delta));
    RunSummonRetargeting(static_cast<float>(acEvent.Delta));
    DamageDiagnostics::Update();
    PrecisionCompatibility::Update();
}

void CombatService::OnLocalComponentRemoved(entt::registry& aRegistry, entt::entity aEntity) const noexcept
{
    m_world.remove<CombatComponent>(aEntity);
}

void CombatService::OnProjectileLaunchedEvent(const ProjectileLaunchedEvent& acEvent) const noexcept
{
    ModSystem& modSystem = m_world.Get().GetModSystem();

    uint32_t shooterFormId = acEvent.ShooterID;
    auto view = m_world.view<FormIdComponent, LocalComponent>();
    const auto shooterEntityIt = std::find_if(std::begin(view), std::end(view), [shooterFormId, view](entt::entity entity) { return view.get<FormIdComponent>(entity).Id == shooterFormId; });

    if (shooterEntityIt == std::end(view))
        return;

    LocalComponent& localComponent = view.get<LocalComponent>(*shooterEntityIt);

    ProjectileLaunchRequest request{};

    request.OriginX = acEvent.Origin.x;
    request.OriginY = acEvent.Origin.y;
    request.OriginZ = acEvent.Origin.z;

    modSystem.GetServerModId(acEvent.ProjectileBaseID, request.ProjectileBaseID);
    modSystem.GetServerModId(acEvent.WeaponID, request.WeaponID);
    modSystem.GetServerModId(acEvent.AmmoID, request.AmmoID);

    request.ShooterID = localComponent.Id;

    request.ZAngle = acEvent.ZAngle;
    request.XAngle = acEvent.XAngle;
    request.YAngle = acEvent.YAngle;

    modSystem.GetServerModId(acEvent.ParentCellID, request.ParentCellID);
    modSystem.GetServerModId(acEvent.SpellID, request.SpellID);

    request.CastingSource = acEvent.CastingSource;

    request.Area = acEvent.Area;
    request.Power = acEvent.Power;
    request.Scale = acEvent.Scale;

    request.AlwaysHit = acEvent.AlwaysHit;
    request.NoDamageOutsideCombat = acEvent.NoDamageOutsideCombat;
    request.AutoAim = acEvent.AutoAim;
    request.DeferInitialization = acEvent.DeferInitialization;
    request.ForceConeOfFire = acEvent.ForceConeOfFire;

    request.UnkBool1 = acEvent.UnkBool1;
    request.UnkBool2 = acEvent.UnkBool2;

    m_transport.Send(request);
}

void CombatService::OnNotifyProjectileLaunch(const NotifyProjectileLaunch& acMessage) const noexcept
{
    ModSystem& modSystem = World::Get().GetModSystem();

    auto remoteView = m_world.view<RemoteComponent, FormIdComponent>();
    const auto remoteIt = std::find_if(std::begin(remoteView), std::end(remoteView), [remoteView, Id = acMessage.ShooterID](auto entity) { return remoteView.get<RemoteComponent>(entity).Id == Id; });

    if (remoteIt == std::end(remoteView))
    {
        spdlog::warn("Shooter with remote id {:X} not found.", acMessage.ShooterID);
        return;
    }

    FormIdComponent formIdComponent = remoteView.get<FormIdComponent>(*remoteIt);

    Projectile::LaunchData launchData{};

    // Projectile::Launch relies on pParentCell being valid.
    // TODO: it's possible that more of these values must have a value, should probably check for that in the game code.
    const uint32_t cParentCellId = modSystem.GetGameId(acMessage.ParentCellID);
    launchData.pParentCell = Cast<TESObjectCELL>(TESForm::GetById(cParentCellId));

    if (!launchData.pParentCell)
    {
        spdlog::warn("Cannot launch projectile, invalid parent cell: {:X}", cParentCellId);
        return;
    }

    launchData.pShooter = Cast<TESObjectREFR>(TESForm::GetById(formIdComponent.Id));

    launchData.Origin.x = acMessage.OriginX;
    launchData.Origin.y = acMessage.OriginY;
    launchData.Origin.z = acMessage.OriginZ;

    const uint32_t cProjectileBaseId = modSystem.GetGameId(acMessage.ProjectileBaseID);
    launchData.pProjectileBase = TESForm::GetById(cProjectileBaseId);

    const uint32_t cFromWeaponId = modSystem.GetGameId(acMessage.WeaponID);
    launchData.pFromWeapon = Cast<TESObjectWEAP>(TESForm::GetById(cFromWeaponId));

    const uint32_t cFromAmmoId = modSystem.GetGameId(acMessage.AmmoID);
    launchData.pFromAmmo = Cast<TESAmmo>(TESForm::GetById(cFromAmmoId));

    launchData.fZAngle = acMessage.ZAngle;
    launchData.fXAngle = acMessage.XAngle;
    launchData.fYAngle = acMessage.YAngle;

    const uint32_t cSpellId = modSystem.GetGameId(acMessage.SpellID);
    launchData.pSpell = Cast<MagicItem>(TESForm::GetById(cSpellId));

    launchData.eCastingSource = (MagicSystem::CastingSource)acMessage.CastingSource;

    launchData.iArea = acMessage.Area;
    launchData.fPower = acMessage.Power;
    launchData.fScale = acMessage.Scale;

    launchData.bAlwaysHit = acMessage.AlwaysHit;
    launchData.bNoDamageOutsideCombat = acMessage.NoDamageOutsideCombat;
    launchData.bAutoAim = acMessage.AutoAim;

    launchData.bForceConeOfFire = acMessage.ForceConeOfFire;

    // always use origin, or it'll recalculate it and it desyncs
    launchData.bUseOrigin = true;

    launchData.bUnkBool1 = acMessage.UnkBool1;
    launchData.bUnkBool2 = acMessage.UnkBool2;

    BSPointerHandle<Projectile> result;

    Projectile::Launch(&result, launchData);
}

void CombatService::OnHitEvent(const HitEvent& acEvent) const noexcept
{
    PvpHostilitySystem::OnHit(Cast<Actor>(TESForm::GetById(acEvent.HitterId)), Cast<Actor>(TESForm::GetById(acEvent.HitteeId)));
    SendSummonsAtEnemyPlayer(acEvent);

#if 0
    if (!m_transport.IsConnected())
        return;

    // The targeting system does not apply to players, and only local actors should be considered.
    auto* pHittee = Cast<Actor>(TESForm::GetById(acEvent.HitteeId));
    if (!pHittee || pHittee->GetExtension()->IsPlayer() || pHittee->GetExtension()->IsRemote())
        return;

    // NPCs should not affect targeting.
    auto* pHitter = Cast<Actor>(TESForm::GetById(acEvent.HitterId));
    if (!pHitter || !pHitter->GetExtension()->IsPlayer())
        return;

    // If the target is not in combat, don't start combat, let the game take care of that first.
    if (!pHittee->IsInCombat())
        return;

    auto view = m_world.view<FormIdComponent, LocalComponent>(entt::exclude<ObjectComponent>);

    const auto hitteeIt = std::find_if(std::begin(view), std::end(view), [id = acEvent.HitteeId, view](entt::entity entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (hitteeIt == std::end(view))
    {
        spdlog::warn(__FUNCTION__ ": hittee form id component not found, form id: {:X}", acEvent.HitterId);
        return;
    }

    if (m_world.any_of<CombatComponent>(*hitteeIt))
        return;

    m_world.emplace_or_replace<CombatComponent>(*hitteeIt, acEvent.HitterId);

    pHittee->SetCombatTargetEx(pHitter);
#endif
}

void CombatService::OnNotifyPvpAggression(const NotifyPvpAggression& acMessage) const noexcept
{
    PvpHostilitySystem::OnAggressionReceived(acMessage.AttackerPlayerId);

    // That player hurt the local player or one of its summons on their client.
    auto view = m_world.view<FormIdComponent, PlayerComponent>();
    for (const auto entity : view)
    {
        if (view.get<PlayerComponent>(entity).Id == acMessage.AttackerPlayerId)
        {
            SendSummonsAt(Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id)));
            return;
        }
    }
}

void CombatService::SendSummonsAtEnemyPlayer(const HitEvent& acEvent) const noexcept
{
    if (!m_world.GetServerSettings().PvpEnabled)
        return;

    Actor* pHitter = Cast<Actor>(TESForm::GetById(acEvent.HitterId));
    Actor* pHittee = Cast<Actor>(TESForm::GetById(acEvent.HitteeId));
    if (!pHitter || !pHittee)
        return;

    Actor* pEnemy = nullptr;
    if (pHitter->GetExtension()->IsRemotePlayer() && pHittee->GetExtension()->IsLocalPlayer())
        pEnemy = pHitter;
    else if (pHitter->GetExtension()->IsLocalPlayer() && pHittee->GetExtension()->IsRemotePlayer())
        pEnemy = pHittee;

    SendSummonsAt(pEnemy);
}

void CombatService::SendSummonsAt(Actor* apEnemy) const noexcept
{
    if (!m_world.GetServerSettings().PvpEnabled || !apEnemy || apEnemy->IsDead())
        return;

    auto view = m_world.view<FormIdComponent, LocalComponent>();
    for (const auto entity : view)
    {
        Actor* pSummon = Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id));
        if (!pSummon || !pSummon->IsPlayerSummon() || pSummon->IsDead())
            continue;

        const auto* pCombatComponent = m_world.try_get<CombatComponent>(entity);
        const bool cIsAttackingEnemy = pCombatComponent && pCombatComponent->TargetFormId == apEnemy->formID && pSummon->IsInCombat();

        m_world.emplace_or_replace<CombatComponent>(entity, apEnemy->formID).Timer = kSummonAggroSeconds;

        // Commanded actors are only hostile to whoever is fighting their commander according to the target's own
        // combat group, and a remote copy doesn't have one, so the target has to be forced.
        if (!cIsAttackingEnemy)
            pSummon->StartCombat(apEnemy);
    }
}

void CombatService::RunSummonTargetUpdates(const float acDelta) const noexcept
{
    const bool cIsPvpEnabled = m_world.GetServerSettings().PvpEnabled;

    Vector<entt::entity> toRemove{};

    auto view = m_world.view<FormIdComponent, CombatComponent>();
    for (const auto entity : view)
    {
        auto& combatComponent = view.get<CombatComponent>(entity);
        combatComponent.Timer -= acDelta;

        Actor* pEnemy = Cast<Actor>(TESForm::GetById(combatComponent.TargetFormId));
        // The fight goes on as long as the two players are hostile, see PvpHostilitySystem.
        if (cIsPvpEnabled && pEnemy && !pEnemy->IsDead() && PvpHostilitySystem::AreHostile(PlayerCharacter::Get(), pEnemy))
            combatComponent.Timer = std::max(combatComponent.Timer, 1.f);
        if (cIsPvpEnabled && combatComponent.Timer > 0.f && pEnemy && !pEnemy->IsDead())
            continue;

        // Combat also ends against anyone else here, but the summon picks actual enemies right back up.
        if (Actor* pSummon = Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id)))
            pSummon->StopCombat();

        toRemove.push_back(entity);
    }

    for (const auto entity : toRemove)
        m_world.remove<CombatComponent>(entity);
}

// With PvP hostilities, local summons go after whichever enemy is closest: the hostile player, or one of that player's
// summons, so summons end up fighting each other when they're nearer than the players.
void CombatService::RunSummonRetargeting(const float acDelta) const noexcept
{
    static float s_timer = 0.f;
    s_timer -= acDelta;
    if (s_timer > 0.f)
        return;
    s_timer = kSummonRetargetSeconds;

    if (!m_world.GetServerSettings().PvpEnabled || !PvpHostilitySystem::HasAnyHostility())
        return;

    // Every other player's copy and summon here, the only actors a side can be hostile to.
    Vector<Actor*> enemies{};
    auto playerView = m_world.view<FormIdComponent, PlayerComponent>();
    for (const auto entity : playerView)
        if (Actor* pActor = Cast<Actor>(TESForm::GetById(playerView.get<FormIdComponent>(entity).Id)); pActor && !pActor->IsDead())
            enemies.push_back(pActor);
    auto summonView = m_world.view<FormIdComponent, SummonOwnerComponent>();
    for (const auto entity : summonView)
        if (Actor* pActor = Cast<Actor>(TESForm::GetById(summonView.get<FormIdComponent>(entity).Id)); pActor && !pActor->IsDead())
            enemies.push_back(pActor);

    const auto distanceSq = [](Actor* apA, Actor* apB)
    {
        const float cDx = apA->position.x - apB->position.x;
        const float cDy = apA->position.y - apB->position.y;
        const float cDz = apA->position.z - apB->position.z;
        return cDx * cDx + cDy * cDy + cDz * cDz;
    };

    auto view = m_world.view<FormIdComponent, LocalComponent>();
    for (const auto entity : view)
    {
        Actor* pSummon = Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id));
        if (!pSummon || !pSummon->IsPlayerSummon() || pSummon->IsDead())
            continue;

        Actor* pClosest = nullptr;
        float closestSq = kSummonRetargetRange * kSummonRetargetRange;
        for (Actor* pEnemy : enemies)
        {
            const float cSq = distanceSq(pSummon, pEnemy);
            if (cSq < closestSq && PvpHostilitySystem::AreHostile(pSummon, pEnemy))
            {
                pClosest = pEnemy;
                closestSq = cSq;
            }
        }
        if (!pClosest)
            continue;

        const auto* pCombatComponent = m_world.try_get<CombatComponent>(entity);
        Actor* pCurrent = pCombatComponent ? Cast<Actor>(TESForm::GetById(pCombatComponent->TargetFormId)) : nullptr;
        const bool cHasTarget = pCurrent && !pCurrent->IsDead() && PvpHostilitySystem::AreHostile(pSummon, pCurrent) && pSummon->IsInCombat();
        if (pCurrent == pClosest && cHasTarget)
            continue;
        if (cHasTarget && closestSq > distanceSq(pSummon, pCurrent) * kSummonRetargetCloserRatio * kSummonRetargetCloserRatio)
            continue;

        spdlog::info("[PvpHostility] summon {:X} goes after {:X}, the closest enemy", pSummon->formID, pClosest->formID);
        m_world.emplace_or_replace<CombatComponent>(entity, pClosest->formID).Timer = kSummonAggroSeconds;
        pSummon->StartCombat(pClosest);
    }
}

void CombatService::RunTargetUpdates(const float acDelta) const noexcept
{
#if 0
    static std::chrono::steady_clock::time_point lastSendTimePoint;
    constexpr auto cDelayBetweenUpdates = 200ms;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastSendTimePoint < cDelayBetweenUpdates)
        return;

    lastSendTimePoint = now;

    const auto view = m_world.view<FormIdComponent, CombatComponent>();

    Vector<entt::entity> toRemove{};

    for (const auto entity : view)
    {
        auto& combatComponent = view.get<CombatComponent>(entity);
        combatComponent.Timer = combatComponent.Timer - acDelta;

        if (combatComponent.Timer <= 0.f)
        {
            toRemove.push_back(entity);
            continue;
        }

        auto* pTarget = Cast<Actor>(TESForm::GetById(combatComponent.TargetFormId));
        if (!pTarget)
        {
            spdlog::warn(__FUNCTION__ ": combat target not found, form id {:X}", combatComponent.TargetFormId);
            toRemove.push_back(entity);
            continue;
        }

        const auto& formIdComponent = view.get<FormIdComponent>(entity);
        auto* pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
        if (!pActor)
        {
            spdlog::error(__FUNCTION__ ": actor not found, form id {:X}", formIdComponent.Id);
            toRemove.push_back(entity);
            continue;
        }
    }

    for (const auto entity : toRemove)
        m_world.remove<CombatComponent>(entity);
#endif
}
