#include <TiltedOnlinePCH.h>

#include <OverlayRenderHandler.hpp>
#include <DInputHook.hpp>

#include <Services/OverlayClient.h>
#include <Services/TransportService.h>
#include <Services/TradeService.h>

#include <Structs/Inventory.h>
#include <Services/VoiceService.h>

#include <Messages/SendChatMessageRequest.h>
#include <Messages/TeleportRequest.h>
#include <Messages/TradeActionRequest.h>
#include <Messages/PickpocketRequest.h>
#include <Messages/SpellTeachActionRequest.h>
#include <Messages/PlayerRespawnRequest.h>

#include <Events/SetTimeCommandEvent.h>
#include <Events/WaveCommandEvent.h>

#include <Services/NameTagService.h>

#include <PlayerCharacter.h>
#include <Forms/TESForm.h>
#include <sstream>
#include <fstream>
#include <filesystem>
#include <cstdlib>

#ifdef _WIN32
#include <Windows.h>
#endif

#include <World.h>
#include <OverlayApp.hpp>
#include <Services/OverlayService.h>

OverlayClient::OverlayClient(TransportService& aTransport, TiltedPhoques::OverlayRenderHandler* apHandler)
    : TiltedPhoques::OverlayClient(apHandler)
    , m_transport(aTransport)
{
}

OverlayClient::~OverlayClient() noexcept
{
}

bool OverlayClient::OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefProcessId source_process, CefRefPtr<CefProcessMessage> message)
{
    if (message->GetName() == "ui-event")
    {
        auto pArguments = message->GetArgumentList();

        auto eventName = pArguments->GetString(0).ToString();
        auto eventArgs = pArguments->GetList(1);

#ifndef PUBLIC_BUILD
        LOG(INFO) << "event=ui_event name=" << eventName;
#endif

        if (eventName == "connect")
            ProcessConnectMessage(eventArgs);
        else if (eventName == "disconnect")
            ProcessDisconnectMessage();
        else if (eventName == "revealPlayers")
            ProcessRevealPlayersMessage();
        else if (eventName == "setNameTagSettings")
            ProcessSetNameTagSettings(eventArgs);
        else if (eventName == "sendMessage")
            ProcessChatMessage(eventArgs);
        else if (eventName == "setTime")
            ProcessSetTimeCommand(eventArgs);
        else if (eventName == "wave")
            ProcessWaveCommand();
        else if (eventName == "launchParty")
            World::Get().GetPartyService().CreateParty();
        else if (eventName == "leaveParty")
            World::Get().GetPartyService().LeaveParty();
        else if (eventName == "createPartyInvite")
        {
            uint32_t aPlayerId = eventArgs->GetInt(0);
            World::Get().GetPartyService().CreateInvite(aPlayerId);
        }
        else if (eventName == "acceptPartyInvite")
        {
            uint32_t aInviterId = eventArgs->GetInt(0);
            // push to main thread because the party service has to check validity of invite thread safely
            World::Get().GetRunner().Queue([aInviterId]() { World::Get().GetPartyService().AcceptInvite(aInviterId); });
        }
        else if (eventName == "kickPartyMember")
        {
            uint32_t aPlayerId = eventArgs->GetInt(0);
            World::Get().GetPartyService().KickPartyMember(aPlayerId);
        }
        else if (eventName == "changePartyLeader")
        {
            uint32_t aPlayerId = eventArgs->GetInt(0);
            World::Get().GetPartyService().ChangePartyLeader(aPlayerId);
        }
        else if (eventName == "teleportToPlayer")
            ProcessTeleportMessage(eventArgs);
        else if (eventName == "toggleDebugUI")
            ProcessToggleDebugUI();
        else if (eventName == "openPlayGuide")
            ProcessOpenPlayGuide();
        else if (eventName == "pingServers")
            ProcessPingServersMessage(eventArgs);
        else if (eventName == "sendTradeInvite")
        {
            uint32_t aPlayerId = eventArgs->GetInt(0);
            World::Get().GetRunner().Queue([aPlayerId]() { World::Get().GetTradeService().SendInvite(aPlayerId); });
        }
        else if (eventName == "respondTradeInvite")
        {
            uint32_t inviterId = eventArgs->GetInt(0);
            bool accept = eventArgs->GetBool(1);
            World::Get().GetRunner().Queue([inviterId, accept]() { World::Get().GetTradeService().RespondToInvite(inviterId, accept); });
        }
        else if (eventName == "cancelTrade")
        {
            World::Get().GetRunner().Queue([]() { World::Get().GetTradeService().CancelTrade(); });
        }
        else if (eventName == "setTradeReady")
        {
            bool ready = eventArgs->GetBool(0);
            World::Get().GetRunner().Queue([ready]() { World::Get().GetTradeService().SetReady(ready); });
        }
        else if (eventName == "updateTradeOffer")
        {
            TiltedPhoques::Vector<TradeService::OfferSelection> selections;
            auto pList = eventArgs->GetList(0);
            if (pList)
            {
                const auto cCount = pList->GetSize();
                selections.reserve(cCount);
                for (size_t i = 0; i < cCount; ++i)
                {
                    TradeService::OfferSelection selection{};

                    if (pList->GetType(static_cast<int>(i)) == VTYPE_DICTIONARY)
                    {
                        auto pEntry = pList->GetDictionary(static_cast<int>(i));
                        if (!pEntry)
                            continue;

                        selection.Index = static_cast<uint32_t>(pEntry->GetInt("index"));
                        selection.Count = pEntry->GetInt("count");
                    }
                    else
                    {
                        auto pEntry = pList->GetList(static_cast<int>(i));
                        if (!pEntry || pEntry->GetSize() < 2)
                            continue;

                        selection.Index = static_cast<uint32_t>(pEntry->GetInt(0));
                        selection.Count = pEntry->GetInt(1);
                    }

                    if (selection.Count <= 0)
                        continue;

                    selections.push_back(selection);
                }
            }
            World::Get().GetRunner().Queue([selections = std::move(selections)]() { World::Get().GetTradeService().UpdateOffer(selections); });
        }
        else if (eventName == "voiceRefresh")
            World::Get().GetRunner().Queue([]() { World::Get().ctx().at<VoiceService>().RefreshUi(); });
        else if (eventName == "setVoiceSettings")
            ProcessSetVoiceSettings(eventArgs);
        else if (eventName == "setVoicePlayerVolume")
        {
            const uint32_t playerId = eventArgs->GetInt(0);
            const float volume = static_cast<float>(eventArgs->GetInt(1)) / 100.f;
            World::Get().GetRunner().Queue([playerId, volume]() { World::Get().ctx().at<VoiceService>().SetPlayerVolume(playerId, volume); });
        }
        else if (eventName == "setVoiceMeter")
        {
            const bool enabled = eventArgs->GetInt(0) != 0;
            World::Get().GetRunner().Queue([enabled]() { World::Get().ctx().at<VoiceService>().SetMeterEnabled(enabled); });
        }
        else if (eventName == "closeInteractionWheel")
            SetUIVisible(false);
        else if (eventName == "requestLocalInventory")
        {
            World::Get().GetRunner().Queue([]() { World::Get().GetOverlayService().PushLocalInventoryToUI(); });
        }
        else if (eventName == "requestLocalSpells")
        {
            World::Get().GetRunner().Queue([]() { World::Get().GetOverlayService().PushLocalSpellsToUI(); });
        }
        else if (eventName == "pickpocketItem")
        {
            PickpocketRequest request{};
            request.TargetPlayerId = static_cast<uint32_t>(eventArgs->GetInt(0));
            request.Ticket = static_cast<uint32_t>(eventArgs->GetInt(1));
            request.Slot = static_cast<uint8_t>(eventArgs->GetInt(2));
            World::Get().GetRunner().Queue([request]() {
                auto* pPlayer = PlayerCharacter::Get();
                auto& world = World::Get();
                if (pPlayer && pPlayer->actorState.IsSneaking() && world.GetServerSettings().PlayerPickpocketing && world.GetTransport().IsConnected())
                    world.GetOverlayService().SelectPickpocket(request);
            });
        }
        else if (eventName == "tradeAction")
        {
            TradeActionRequest req{};
            req.Action = static_cast<uint8_t>(eventArgs->GetInt(0));
            req.TargetPlayerId = static_cast<uint32_t>(eventArgs->GetInt(1));
            req.GoldOffer = static_cast<uint32_t>(eventArgs->GetInt(2));
            req.Ready = eventArgs->GetInt(3) != 0;
            const std::string encoded = eventArgs->GetString(4).ToString();
            if (!encoded.empty())
            {
                std::istringstream ss(encoded);
                std::string token;
                while (std::getline(ss, token, ';'))
                {
                    if (token.empty())
                        continue;
                    std::istringstream ts(token);
                    std::string idStr, countStr, nameStr, catStr;
                    if (!std::getline(ts, idStr, '|') || !std::getline(ts, countStr, '|'))
                        continue;
                    std::getline(ts, nameStr, '|');
                    std::getline(ts, catStr, '|');

                    char* pEnd = nullptr;
                    const uint64_t id = std::strtoull(idStr.c_str(), &pEnd, 16);
                    const int32_t count = static_cast<int32_t>(std::strtol(countStr.c_str(), nullptr, 10));
                    if (!id || *pEnd || count <= 0)
                        continue;

                    TradeOfferItem item{};
                    item.BaseId = GameId{static_cast<uint32_t>(id >> 32), static_cast<uint32_t>(id)};
                    item.Count = count;
                    item.Name = nameStr.c_str();
                    item.Category = catStr.c_str();
                    req.Items.push_back(std::move(item));
                }
            }
            m_transport.Send(req);
        }
        else if (eventName == "spellTeachAction")
        {
            SpellTeachActionRequest req{};
            req.Action = static_cast<uint8_t>(eventArgs->GetInt(0));
            req.TargetPlayerId = static_cast<uint32_t>(eventArgs->GetInt(1));
            const std::string hexStr = eventArgs->GetString(2).ToString();
            char* pEnd = nullptr;
            const uint32_t spellId = static_cast<uint32_t>(std::strtoul(hexStr.c_str(), &pEnd, 16));
            if (!World::Get().GetModSystem().GetServerModId(spellId, req.SpellId))
                req.SpellId = GameId{0, spellId};
            req.SpellName = eventArgs->GetString(3).ToString().c_str();
            req.Difficulty = static_cast<uint8_t>(eventArgs->GetInt(4));
            spdlog::info(
                "[SpellTeach] UI action={} target={:X} hex='{}' -> {:X}:{:X} ('{}', diff={})",
                req.Action, req.TargetPlayerId, hexStr, req.SpellId.ModId, req.SpellId.BaseId, req.SpellName.c_str(), req.Difficulty);
            m_transport.Send(req);
        }

        return true;
    }

    return false;
}

void OverlayClient::ProcessConnectMessage(CefRefPtr<CefListValue> aEventArgs)
{
    std::string baseIp = aEventArgs->GetString(0);
    if (baseIp == "localhost")
    {
        baseIp = "127.0.0.1";
    }

    uint16_t port = aEventArgs->GetInt(1) ? aEventArgs->GetInt(1) : 10578;
    World::Get().GetTransport().SetServerPassword(aEventArgs->GetString(2));

    std::string endpoint = baseIp + ":" + std::to_string(port);

    World::Get().GetRunner().Queue([endpoint] { World::Get().GetTransport().Connect(endpoint); });
}

void OverlayClient::ProcessDisconnectMessage()
{
    World::Get().GetRunner().Queue([]() { World::Get().GetTransport().Close(); });
}

void OverlayClient::ProcessRevealPlayersMessage()
{
    SetUIVisible(false);
    World::Get().GetMagicService().StartRevealingOtherPlayers();
}

void OverlayClient::ProcessChatMessage(CefRefPtr<CefListValue> aEventArgs)
{
    std::string contents = aEventArgs->GetString(1).ToString();
    if (!contents.empty())
    {
        SendChatMessageRequest messageRequest;
        messageRequest.MessageType = static_cast<ChatMessageType>(aEventArgs->GetInt(0));
        messageRequest.ChatMessage = contents;

        spdlog::info(L"Send chat message of type {}: '{}' ", messageRequest.MessageType, aEventArgs->GetString(1).ToWString());

        m_transport.Send(messageRequest);
    }
}

void OverlayClient::ProcessSetTimeCommand(CefRefPtr<CefListValue> aEventArgs)
{
    const uint8_t hours = static_cast<uint8_t>(aEventArgs->GetInt(0));
    const uint8_t minutes = static_cast<uint8_t>(aEventArgs->GetInt(1));
    const uint32_t senderId = m_transport.GetLocalPlayerId();
    World::Get().GetDispatcher().trigger(SetTimeCommandEvent(hours, minutes, senderId));
}

void OverlayClient::ProcessWaveCommand()
{
    World::Get().GetRunner().Trigger(WaveCommandEvent());
}

void OverlayClient::ProcessTeleportMessage(CefRefPtr<CefListValue> aEventArgs)
{
    TeleportRequest request{};
    request.PlayerId = aEventArgs->GetInt(0);

    m_transport.Send(request);
}

void OverlayClient::ProcessToggleDebugUI()
{
    World::Get().GetDebugService().m_showDebugStuff = !World::Get().GetDebugService().m_showDebugStuff;
}

void OverlayClient::ProcessOpenPlayGuide()
{
    ShellExecuteW(nullptr, L"open", LR"(https://wiki.tiltedphoques.com/tilted-online/general-information/playguide)", nullptr, nullptr, SW_SHOWNORMAL);
}

void OverlayClient::ProcessPingServersMessage(CefRefPtr<CefListValue> aEventArgs)
{
    if (!aEventArgs)
        return;

    auto pServers = aEventArgs->GetList(0);
    if (!pServers)
        return;

    OverlayService::ServerAddresses servers;
    for (size_t i = 0; i < pServers->GetSize(); ++i)
    {
        auto pServer = pServers->GetList(static_cast<int>(i));
        if (pServer && pServer->GetSize() >= 3)
            servers.emplace_back(static_cast<uint32_t>(pServer->GetInt(0)), pServer->GetString(1).ToString(), static_cast<uint16_t>(pServer->GetInt(2)));
    }

    World::Get().GetRunner().Queue([servers = std::move(servers)] { World::Get().GetOverlayService().PingServers(servers); });
}

// Numbers come as whole numbers from the UI: percentages for the volumes and units for the fade start
void OverlayClient::ProcessSetVoiceSettings(CefRefPtr<CefListValue> aEventArgs)
{
    VoiceService::Settings settings{};
    settings.InputDevice = aEventArgs->GetString(0).ToString().c_str();
    settings.Connect = aEventArgs->GetInt(1) != 0;
    settings.OutputDevice = aEventArgs->GetString(2).ToString().c_str();

    const auto channel = aEventArgs->GetString(3).ToString();
    settings.ListenChannel = channel == "party" ? VoiceService::Channel::kParty : channel == "strangers" ? VoiceService::Channel::kStrangers : VoiceService::Channel::kEveryone;

    settings.FadeStart = static_cast<float>(aEventArgs->GetInt(4));
    settings.MicVolume = static_cast<float>(aEventArgs->GetInt(5)) / 100.f;
    settings.NoiseGate = static_cast<float>(aEventArgs->GetInt(6)) / 100.f;
    if (aEventArgs->GetSize() > 7)
        settings.MasterVolume = static_cast<float>(aEventArgs->GetInt(7)) / 100.f;

    World::Get().GetRunner().Queue([settings]() { World::Get().ctx().at<VoiceService>().ApplySettings(settings); });
}

void OverlayClient::SetUIVisible(bool aVisible) noexcept
{
    auto pRenderer = GetOverlayRenderHandler();
    if (!pRenderer)
        return;

    TiltedPhoques::DInputHook::Get().SetEnabled(aVisible);
    World::Get().GetOverlayService().SetActive(aVisible);
    pRenderer->SetCursorVisible(aVisible);
}

void OverlayClient::ProcessSetNameTagSettings(CefRefPtr<CefListValue> aEventArgs)
{
    auto pDict = aEventArgs->GetDictionary(0);
    if (!pDict)
        return;

    // JS numbers arrive as int or double depending on their value.
    auto getNumber = [&pDict](const char* acKey, float aDefault) {
        switch (pDict->GetType(acKey))
        {
        case VTYPE_INT: return static_cast<float>(pDict->GetInt(acKey));
        case VTYPE_DOUBLE: return static_cast<float>(pDict->GetDouble(acKey));
        default: return aDefault;
        }
    };
    // A missing key keeps the setting's default.
    auto getFilter = [&getNumber](const char* acKey, NameTagService::Filter aDefault) {
        const int value = static_cast<int>(getNumber(acKey, static_cast<float>(aDefault)));
        return static_cast<NameTagService::Filter>(std::clamp(value, 0, 2));
    };

    NameTagService::Settings settings{};
    settings.NameTags = getFilter("nameTags", settings.NameTags);
    settings.Backdrop = getFilter("backdrop", settings.Backdrop);
    settings.FloatingChat = getFilter("floatingChat", settings.FloatingChat);
    settings.FontSize = getNumber("fontSize", settings.FontSize);
    settings.NameFadeStart = getNumber("nameFadeStart", settings.NameFadeStart);
    settings.NameInvisible = getNumber("nameInvisible", settings.NameInvisible);
    settings.PartyFadeStart = getNumber("partyFadeStart", settings.PartyFadeStart);
    settings.PartyInvisible = getNumber("partyInvisible", settings.PartyInvisible);

    const std::string strangerLabel = pDict->GetString("strangerLabel").ToString();
    if (!strangerLabel.empty())
        settings.StrangerLabel = strangerLabel.c_str();

    auto readIds = [&pDict](const char* acKey, Set<uint32_t>& aIds) {
        auto pIds = pDict->GetList(acKey);
        if (!pIds)
            return;

        for (size_t i = 0; i < pIds->GetSize(); ++i)
        {
            const auto type = pIds->GetType(i);
            if (type == VTYPE_INT)
                aIds.insert(static_cast<uint32_t>(pIds->GetInt(i)));
            else if (type == VTYPE_DOUBLE)
                aIds.insert(static_cast<uint32_t>(pIds->GetDouble(i)));
        }
    };
    readIds("revealedPlayerIds", settings.RevealedPlayerIds);
    readIds("revealedChatPlayerIds", settings.RevealedChatPlayerIds);

    World::Get().GetRunner().Queue([settings = std::move(settings)]() mutable { World::Get().ctx().at<NameTagService>().SetSettings(std::move(settings)); });
}
