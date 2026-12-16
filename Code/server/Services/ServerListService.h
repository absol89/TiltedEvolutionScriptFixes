#pragma once

#include <future>

struct World;
struct UpdateEvent;
struct PlayerJoinEvent;
struct PlayerLeaveEvent;

/**
 * @brief Dispatches the current player list to the clients.
 */
struct ServerListService
{
    ServerListService(World& aWorld, entt::dispatcher& aDispatcher) noexcept;
    ~ServerListService() noexcept;

    TP_NOCOPYMOVE(ServerListService);

protected:
    void OnUpdate(const UpdateEvent& acEvent) noexcept;
    void OnPlayerJoin(const PlayerJoinEvent& acEvent) noexcept;
    void OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept;

private:
    // Everything one announcement sends, copied on the server thread so the worker never reads live server state.
    struct Announcement
    {
        std::string Name;
        std::string Desc;
        std::string IconUrl;
        std::string TagList;
        uint16_t Port{};
        uint16_t TickRate{};
        uint16_t PlayerCount{};
        uint16_t MaxPlayerCount{};
        bool IsPublic{};
        bool HasPassword{};
        int32 Flags{};
    };

    struct AnnouncementResult
    {
        bool Reached{};
        int Status{};
        std::string Detail;
    };

    void Announce() noexcept;
    void HandleAnnouncementResult() noexcept;

    static AnnouncementResult PostAnnouncement(const Announcement& acAnnouncement) noexcept;

    World& m_world;

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_playerJoinConnection;
    entt::scoped_connection m_playerLeaveConnection;
    mutable std::chrono::steady_clock::time_point m_nextAnnounce;
    // At most one request in flight. Its result is handled on the server thread, and destroying the service waits for
    // it, bounded by the request timeouts.
    std::future<AnnouncementResult> m_pendingAnnouncement;


    enum
    {
        kHasPassword = 1 << 0,
        kIsPublic = 1 << 1
    };
};
