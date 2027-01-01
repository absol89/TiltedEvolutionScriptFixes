#include "InventoryService.h"

#include <Components.h>
#include <World.h>
#include <GameServer.h>
#include <Game/Player.h>
#include <Game/PlayerManager.h>
#include <Services/UniqueItemFilter.h>
#include <Structs/TradeValidation.h>
#include <Messages/PickpocketRequest.h>
#include <Messages/NotifyPickpocket.h>
#include <Messages/NotifyChatMessageBroadcast.h>
#include <Messages/NotifyObjectInventoryChanges.h>
#include <Messages/RequestInventoryChanges.h>
#include <Messages/NotifyInventoryChanges.h>
#include <Messages/RequestInventorySnapshot.h>
#include <Messages/NotifyInventorySnapshot.h>
#include <Messages/RequestEquipmentChanges.h>
#include <Messages/NotifyEquipmentChanges.h>
#include <Messages/DrawWeaponRequest.h>
#include <cmath>

extern Console::Setting<bool> bPlayerPickpocketing;

InventoryService::InventoryService(World& aWorld, entt::dispatcher& aDispatcher)
    : m_world(aWorld)
{
    m_pickpocketConnection = aDispatcher.sink<PacketEvent<PickpocketRequest>>().connect<&InventoryService::OnPickpocket>(this);
    m_inventoryChangeConnection = aDispatcher.sink<PacketEvent<RequestInventoryChanges>>().connect<&InventoryService::OnInventoryChanges>(this);
    m_inventorySnapshotConnection = aDispatcher.sink<PacketEvent<RequestInventorySnapshot>>().connect<&InventoryService::OnInventorySnapshot>(this);
    m_equipmentChangeConnection = aDispatcher.sink<PacketEvent<RequestEquipmentChanges>>().connect<&InventoryService::OnEquipmentChanges>(this);
    m_drawWeaponConnection = aDispatcher.sink<PacketEvent<DrawWeaponRequest>>().connect<&InventoryService::OnWeaponDrawnRequest>(this);
}

namespace
{
bool IsPickpocketStack(const Inventory::Entry& acEntry) noexcept
{
    // Leave the last copy, including unflagged unique items. Never transfer instance metadata.
    return acEntry.Count > 1 && acEntry.BaseId.BaseId != 0 && acEntry.BaseId.ModId != UINT32_MAX &&
           !IsProtectedUniqueItem(acEntry) && !IsExcludedTradeItem(acEntry) && !acEntry.ContainsExtraData() &&
           acEntry.EnchantData.Effects.empty() && acEntry.PoisonData.Effects.empty();
}

bool CanReachPockets(const MovementComponent& acSender, const MovementComponent& acTarget, uint64_t aNow) noexcept
{
    constexpr uint64_t cFreshnessMs = 1500;
    constexpr float cReach = 160.f;
    if (!acSender.Sneaking || !acSender.ReceivedAt || !acTarget.ReceivedAt ||
        acSender.Tick != acSender.InteractionTick || acTarget.Tick != acTarget.InteractionTick ||
        aNow - acSender.ReceivedAt > cFreshnessMs || aNow - acTarget.ReceivedAt > cFreshnessMs)
        return false;

    // Skyrim yaw zero faces +Y. Require a position behind the target even when PvP detection is suppressed.
    const auto offset = acSender.Position - acTarget.Position;
    const float cForward = offset.x * std::sin(acTarget.Rotation.z) + offset.y * std::cos(acTarget.Rotation.z);
    return glm::dot(offset, offset) <= cReach * cReach && cForward < 0.f;
}
}

void InventoryService::OnPickpocket(const PacketEvent<PickpocketRequest>& acMessage) noexcept
{
    Player* pSender = acMessage.pPlayer;
    if (!bPlayerPickpocketing || !pSender)
        return;

    const auto& request = acMessage.Packet;
    Player* pTarget = m_world.GetPlayerManager().GetById(request.TargetPlayerId);
    if (!pTarget || pTarget == pSender)
        return;

    const auto sender = pSender->GetCharacter();
    const auto target = pTarget->GetCharacter();
    auto view = m_world.view<OwnerComponent, CharacterComponent, CellIdComponent, MovementComponent, InventoryComponent>();
    if (!sender || !target || *sender == *target || !view.contains(*sender) || !view.contains(*target))
        return;

    const auto& senderOwner = view.get<OwnerComponent>(*sender);
    const auto& targetOwner = view.get<OwnerComponent>(*target);
    if (!senderOwner.IsCurrentOwner(pSender, senderOwner.OwnershipEpoch) || !targetOwner.IsCurrentOwner(pTarget, targetOwner.OwnershipEpoch))
        return;

    auto& state = m_world.get_or_emplace<PickpocketComponent>(*sender);
    const uint64_t cNow = GameServer::Get()->GetTick();
    const bool cInspect = request.Ticket == 0;
    if (cInspect && request.RollTicket)
        return;
    if (!cInspect)
    {
        if (state.Ticket != request.Ticket || state.Target != *target || state.SenderEpoch != senderOwner.OwnershipEpoch ||
            state.TargetEpoch != targetOwner.OwnershipEpoch || request.Slot >= state.Choices.size() ||
            request.RollTicket != state.RollTicket || (state.RollTicket && request.Slot != state.SelectedSlot))
            return;
        state.Ticket = 0; // Consume before validation so a denied attempt cannot be replayed.
    }

    auto feedback = [pSender](const char* apText) {
        NotifyChatMessageBroadcast msg{};
        msg.MessageType = ChatMessageType::kSystemMessage;
        msg.PlayerName = "[Pickpocket]";
        msg.ChatMessage = apText;
        pSender->Send(msg);
    };
    if (cNow < state.NextAttempt || (!cInspect && cNow >= state.ExpiresAt))
    {
        feedback("Wait before trying again.");
        return;
    }

    const auto& from = view.get<CharacterComponent>(*target);
    const auto& to = view.get<CharacterComponent>(*sender);
    const auto& a = view.get<CellIdComponent>(*sender);
    const auto& b = view.get<CellIdComponent>(*target);
    if (!from.IsPlayer() || !to.IsPlayer() || from.IsDead() || to.IsDead() || pSender->IsDowned() || pTarget->IsDowned() ||
        m_world.GetTradeService().IsPlayerBusy(pSender) || m_world.GetTradeService().IsPlayerBusy(pTarget) ||
        !a.Cell || a.Cell != b.Cell || a.WorldSpaceId != b.WorldSpaceId ||
        !CanReachPockets(view.get<MovementComponent>(*sender), view.get<MovementComponent>(*target), cNow))
    {
        feedback("Sneak close behind a standing player outside a trade.");
        return;
    }

    auto& source = view.get<InventoryComponent>(*target).Content;
    auto& destination = view.get<InventoryComponent>(*sender).Content;
    auto nextTicket = [this]() {
        // CEF passes the picker ticket as a signed JavaScript integer.
        m_nextTicket = m_nextTicket >= INT32_MAX ? 1 : m_nextTicket + 1;
        return m_nextTicket;
    };
    if (cInspect)
    {
        state.Ticket = 0;
        state.RollTicket = 0;
        state.Choices.clear();
        for (const auto& entry : source.Entries)
        {
            if (!IsPickpocketStack(entry) || std::count_if(source.Entries.begin(), source.Entries.end(), [&entry](const auto& other) { return entry.BaseId == other.BaseId; }) != 1)
                continue;
            state.Choices.push_back(entry.BaseId);
            if (state.Choices.size() == NotifyPickpocket::kMaxItems)
                break;
        }
        if (state.Choices.empty())
        {
            feedback("No eligible items.");
            return;
        }

        state.Ticket = nextTicket();
        state.Target = *target;
        state.TargetEpoch = targetOwner.OwnershipEpoch;
        state.SenderEpoch = senderOwner.OwnershipEpoch;
        state.ExpiresAt = cNow + 10000;
        NotifyPickpocket reply{};
        reply.Ticket = state.Ticket;
        reply.TargetPlayerId = pTarget->GetId();
        reply.Items = state.Choices;
        pSender->Send(reply);
        return;
    }

    const GameId cId = state.Choices[request.Slot];
    const Inventory::Entry* pStack = nullptr;
    for (const auto& entry : source.Entries)
    {
        if (entry.BaseId != cId)
            continue;
        if (pStack || !IsPickpocketStack(entry))
        {
            feedback("That item is protected or no longer available.");
            return;
        }
        pStack = &entry;
    }
    if (!pStack)
    {
        feedback("That item is no longer available.");
        return;
    }
    for (const auto& entry : destination.Entries)
        if (entry.CanBeMerged(*pStack) && (entry.Count < 0 || entry.Count == INT32_MAX))
            return;

    if (!request.RollTicket)
    {
        // Authorize one native attempt. Only a successful roll returns this ticket.
        state.Ticket = request.Ticket;
        state.RollTicket = nextTicket();
        state.SelectedSlot = request.Slot;
        state.ExpiresAt = cNow + 3000;
        NotifyPickpocket attempt{};
        attempt.TargetPlayerId = request.TargetPlayerId;
        attempt.Ticket = state.Ticket;
        attempt.RollTicket = state.RollTicket;
        attempt.Items.push_back(cId);
        pSender->Send(attempt);
        return;
    }

    // Both changes are derived from the same authoritative stack. No native transfer occurred on the sender.
    NotifyInventoryChanges debit{};
    debit.ServerId = World::ToInteger(*target);
    debit.OwnershipEpoch = targetOwner.OwnershipEpoch;
    debit.Item = *pStack;
    debit.Item.Count = -1;
    NotifyInventoryChanges credit{};
    credit.ServerId = World::ToInteger(*sender);
    credit.OwnershipEpoch = senderOwner.OwnershipEpoch;
    credit.Item = debit.Item;
    credit.Item.Count = 1;

    state.NextAttempt = cNow + 30000;
    source.AddOrRemoveEntry(debit.Item);
    destination.AddOrRemoveEntry(credit.Item);
    pTarget->Send(debit);
    pSender->Send(credit);
    GameServer::Get()->SendToPlayersInRange(debit, *target, pTarget);
    GameServer::Get()->SendToPlayersInRange(credit, *sender, pSender);
    feedback("You stole one item.");
}

void InventoryService::OnInventoryChanges(const PacketEvent<RequestInventoryChanges>& acMessage) noexcept
{
    auto& message = acMessage.Packet;

    auto view = m_world.view<InventoryComponent>();

    const auto it = view.find(static_cast<entt::entity>(message.ServerId));

    if (it == view.end())
        return;

    bool isRemoteNpcInteraction = false;

    const auto* pOwnerComponent = m_world.try_get<OwnerComponent>(*it);
    if (pOwnerComponent)
    {
        const auto* pOwner = pOwnerComponent->GetOwner();
        if (pOwnerComponent->OwnershipEpoch != message.OwnershipEpoch)
        {
            const uint32_t ownerId = pOwner ? pOwner->GetId() : 0;
            spdlog::debug(
                "Rejected inventory change from player {:X} for actor {:X} at stale epoch {}; current owner is {:X} at epoch {}",
                acMessage.pPlayer->GetId(), message.ServerId, message.OwnershipEpoch, ownerId, pOwnerComponent->OwnershipEpoch);
            return;
        }

        if (pOwner != acMessage.pPlayer)
        {
            const auto* pCharacterComponent = m_world.try_get<CharacterComponent>(*it);
            const auto* pCellComponent = m_world.try_get<CellIdComponent>(*it);
            // A non-owner may still change an NPC's inventory through normal gameplay interactions
            // such as pickpocketing or looting. The epoch and range checks keep the interaction tied
            // to the currently visible incarnation of that NPC.
            isRemoteNpcInteraction = pOwner && pCharacterComponent && pCellComponent && !pCharacterComponent->IsPlayer()
                && acMessage.pPlayer->GetCellComponent().IsInRange(*pCellComponent, pCharacterComponent->IsDragon());

            if (!isRemoteNpcInteraction)
            {
                const uint32_t ownerId = pOwner ? pOwner->GetId() : 0;
                spdlog::debug(
                    "Rejected inventory change from player {:X} for actor {:X} because it is owned by player {:X}", acMessage.pPlayer->GetId(), message.ServerId, ownerId);
                return;
            }
        }
    }
    else if (message.OwnershipEpoch != 0)
    {
        spdlog::warn(
            "Rejected inventory change from player {:X} because object {:X} unexpectedly carried ownership epoch {}",
            acMessage.pPlayer->GetId(), message.ServerId, message.OwnershipEpoch);
        return;
    }

    auto& inventoryComponent = view.get<InventoryComponent>(*it);
    inventoryComponent.Content.AddOrRemoveEntry(message.Item);

    if (!message.UpdateClients && !isRemoteNpcInteraction)
        return;

    NotifyInventoryChanges notify;
    notify.ServerId = message.ServerId;
    notify.OwnershipEpoch = message.OwnershipEpoch;
    notify.Item = message.Item;

    const entt::entity cOrigin = static_cast<entt::entity>(message.ServerId);
    if (!GameServer::Get()->SendToPlayersInRange(notify, cOrigin, acMessage.GetSender()))
        spdlog::error("{}: SendToPlayersInRange failed", __FUNCTION__);
}

void InventoryService::OnInventorySnapshot(const PacketEvent<RequestInventorySnapshot>& acMessage) noexcept
{
    auto& message = acMessage.Packet;

    auto view = m_world.view<InventoryComponent, OwnerComponent>();

    const auto it = view.find(static_cast<entt::entity>(message.ServerId));

    if (it == view.end())
        return;

    const auto& ownerComponent = view.get<OwnerComponent>(*it);
    if (!ownerComponent.IsCurrentOwner(acMessage.pPlayer, message.OwnershipEpoch))
    {
        const uint32_t ownerId = ownerComponent.GetOwner() ? ownerComponent.GetOwner()->GetId() : 0;
        spdlog::debug(
            "Rejected inventory snapshot from player {:X} for actor {:X}; current owner is {:X} and requested epoch {} does not match {}",
            acMessage.pPlayer->GetId(), message.ServerId, ownerId, message.OwnershipEpoch, ownerComponent.OwnershipEpoch);
        return;
    }

    auto& content = view.get<InventoryComponent>(*it).Content;

    // An NPC is briefly undressed while its 3D loads. A snapshot taken then would strip it for everyone, and a
    // living NPC never legitimately loses every worn item at once (looting and pickpocketing are incremental).
    if (!message.CurrentInventory.HasWornItems() && content.HasWornItems())
    {
        const auto* pCharacterComponent = m_world.try_get<CharacterComponent>(*it);
        if (pCharacterComponent && !pCharacterComponent->IsPlayer() && !pCharacterComponent->IsDead())
        {
            spdlog::info("Ignored an inventory snapshot without worn items for living actor {:X}", message.ServerId);
            return;
        }
    }

    content = message.CurrentInventory;

    NotifyInventorySnapshot notify;
    notify.ServerId = message.ServerId;
    notify.OwnershipEpoch = message.OwnershipEpoch;
    notify.CurrentInventory = message.CurrentInventory;

    if (!GameServer::Get()->SendToPlayersInRange(notify, *it, acMessage.GetSender()))
        spdlog::error("{}: SendToPlayersInRange failed", __FUNCTION__);
}

void InventoryService::OnEquipmentChanges(const PacketEvent<RequestEquipmentChanges>& acMessage) noexcept
{
    auto& message = acMessage.Packet;

    auto view = m_world.view<InventoryComponent>();

    const auto it = view.find(static_cast<entt::entity>(message.ServerId));

    if (it == view.end())
        return;

    const auto* pOwnerComponent = m_world.try_get<OwnerComponent>(*it);
    if (pOwnerComponent)
    {
        if (pOwnerComponent->GetOwner() != acMessage.pPlayer || pOwnerComponent->OwnershipEpoch != message.OwnershipEpoch)
        {
            const uint32_t ownerId = pOwnerComponent->GetOwner() ? pOwnerComponent->GetOwner()->GetId() : 0;
            spdlog::debug(
                "Rejected equipment change from player {:X} for actor {:X}; current owner is {:X} and requested epoch {} does not match {}",
                acMessage.pPlayer->GetId(), message.ServerId, ownerId, message.OwnershipEpoch, pOwnerComponent->OwnershipEpoch);
            return;
        }
    }
    else if (message.OwnershipEpoch != 0)
    {
        spdlog::warn(
            "Rejected equipment change from player {:X} because object {:X} unexpectedly carried ownership epoch {}",
            acMessage.pPlayer->GetId(), message.ServerId, message.OwnershipEpoch);
        return;
    }

    auto& inventoryComponent = view.get<InventoryComponent>(*it);
    inventoryComponent.Content.UpdateEquipment(message.CurrentInventory);

    NotifyEquipmentChanges notify;
    notify.ServerId = message.ServerId;
    notify.OwnershipEpoch = message.OwnershipEpoch;
    notify.ItemId = message.ItemId;
    notify.EquipSlotId = message.EquipSlotId;
    notify.Count = message.Count;
    notify.Unequip = message.Unequip;
    notify.IsSpell = message.IsSpell;
    notify.IsShout = message.IsShout;

    const entt::entity cOrigin = static_cast<entt::entity>(message.ServerId);
    if (!GameServer::Get()->SendToPlayersInRange(notify, cOrigin, acMessage.GetSender()))
        spdlog::error("{}: SendToPlayersInRange failed", __FUNCTION__);
}

void InventoryService::OnWeaponDrawnRequest(const PacketEvent<DrawWeaponRequest>& acMessage) noexcept
{
    auto& message = acMessage.Packet;

    auto characterView = m_world.view<CharacterComponent, OwnerComponent>();
    const auto it = characterView.find(static_cast<entt::entity>(message.Id));

    if (it != std::end(characterView) && characterView.get<OwnerComponent>(*it).GetOwner() == acMessage.pPlayer)
    {
        auto& characterComponent = characterView.get<CharacterComponent>(*it);
        characterComponent.SetWeaponDrawn(message.IsWeaponDrawn);
        spdlog::debug("Updating weapon drawn state {:x}:{}", message.Id, message.IsWeaponDrawn);
    }
}
