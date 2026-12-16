#include <Events/PlayerJoinEvent.h>
#include <Events/PlayerLeaveEvent.h>
#include <Events/UpdateEvent.h>
#include <GameServer.h>
#include <Services/ServerListService.h>

#include <console/Setting.h>
#include <future>

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

extern Console::Setting<uint32_t> uMaxPlayerCount;

static constexpr char kMasterServerEndpoint[] =
    //"http://127.0.0.1:8000";
    "https://skyrim-reborn-list.skyrim-together.com";

ServerListService::ServerListService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
    , m_updateConnection(aDispatcher.sink<UpdateEvent>().connect<&ServerListService::OnUpdate>(this))
    , m_nextAnnounce(std::chrono::seconds(0))
{
    if (!GameServer::Get()->IsPublicServer())
        spdlog::warn("bAnnounceServer is set to false. The server will not show up as a public server. "
                     "If you are just playing with friends, this is probably what you want.");
}

ServerListService::~ServerListService() noexcept
{
    if (m_pendingAnnouncement.valid())
        m_pendingAnnouncement.wait();
}

void ServerListService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    HandleAnnouncementResult();

    if (m_nextAnnounce < std::chrono::steady_clock::now())
    {
        Announce();

        m_nextAnnounce = (std::chrono::steady_clock::now() + std::chrono::minutes(1));
    }
}

void ServerListService::OnPlayerJoin(const PlayerJoinEvent& acEvent) noexcept
{
    Announce();

    m_nextAnnounce = (std::chrono::steady_clock::now() + std::chrono::minutes(1));
}

void ServerListService::OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept
{
    Announce();

    m_nextAnnounce = (std::chrono::steady_clock::now() + std::chrono::minutes(1));
}

void ServerListService::Announce() noexcept
{
    // The previous request is still out (slow or unreachable list). Skip this one rather than pile up workers; the next
    // regular announcement carries the current state.
    if (m_pendingAnnouncement.valid())
        return;

    auto* pServer = GameServer::Get();
    const auto& cInfo = pServer->GetInfo();

    Announcement announcement{};
    announcement.Name = std::string(cInfo.name.c_str(), cInfo.name.size());
    announcement.Desc = std::string(cInfo.desc.c_str(), cInfo.desc.size());
    announcement.IconUrl = std::string(cInfo.icon_url.c_str(), cInfo.icon_url.size());
    announcement.TagList = std::string(cInfo.tagList.c_str(), cInfo.tagList.size());
    announcement.Port = pServer->GetPort();
    announcement.TickRate = cInfo.tick_rate;
    announcement.PlayerCount = static_cast<uint16_t>(m_world.GetPlayerManager().Count());
    announcement.MaxPlayerCount = uMaxPlayerCount.value_as<uint16_t>();
    // Built from the current settings each time, so turning the server private or removing the password is announced too
    announcement.IsPublic = pServer->IsPublicServer();
    announcement.HasPassword = pServer->IsPasswordProtected();
    if (announcement.IsPublic)
        announcement.Flags |= kIsPublic;
    if (announcement.HasPassword)
        announcement.Flags |= kHasPassword;

    // std::async throws std::system_error when it cannot start a thread; skip this announcement rather than terminate.
    try
    {
        m_pendingAnnouncement = std::async(std::launch::async, [announcement = std::move(announcement)]() { return PostAnnouncement(announcement); });
    }
    catch (const std::exception& acException)
    {
        spdlog::error("Could not start the server list announcement: {}", acException.what());
    }
}

void ServerListService::HandleAnnouncementResult() noexcept
{
    if (!m_pendingAnnouncement.valid() || m_pendingAnnouncement.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;

    const AnnouncementResult cResult = m_pendingAnnouncement.get();

    if (!cResult.Reached)
    {
        spdlog::error("Server could not reach the server list! {}", cResult.Detail);
        return;
    }

    // If we send a 403 it means we banned this server
    if (cResult.Status == 403)
        GameServer::Get()->Kill();
    else if (cResult.Status != 200)
        spdlog::error("Server list error! {}", cResult.Detail);
}

ServerListService::AnnouncementResult ServerListService::PostAnnouncement(const Announcement& acAnnouncement) noexcept
{
    const std::string kVersion{BUILD_COMMIT};
    const httplib::Params params{
        {"name", acAnnouncement.Name},
        {"desc", acAnnouncement.Desc},
        {"icon_url", acAnnouncement.IconUrl},
        {"version", kVersion},
        {"port", std::to_string(acAnnouncement.Port)},
        {"tick", std::to_string(acAnnouncement.TickRate)},
        {"player_count", std::to_string(acAnnouncement.PlayerCount)},
        {"max_player_count", std::to_string(acAnnouncement.MaxPlayerCount)},
        {"tags", acAnnouncement.TagList},
        {"public", acAnnouncement.IsPublic ? "true" : "false"},
        {"pass", acAnnouncement.HasPassword ? "true" : "false"},
        {"flags", std::to_string(acAnnouncement.Flags)},
    };

    httplib::Client client(kMasterServerEndpoint);
    client.enable_server_certificate_verification(false);
    client.set_connection_timeout(std::chrono::seconds(10));
    client.set_write_timeout(std::chrono::seconds(10));
    client.set_read_timeout(std::chrono::milliseconds(30000));
    const auto response = client.Post("/announce", params);

    AnnouncementResult result{};
    if (response)
    {
        result.Reached = true;
        result.Status = response->status;
        result.Detail = response->body;
    }
    else
    {
        result.Detail = to_string(response.error());
    }

    return result;
}
