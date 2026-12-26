#pragma once

#include "buffer.hpp"
#include "compression.hpp"
#include "../physics/world.hpp"

#include <rtc/rtc.hpp>
#include <rtc/websocket.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace haxball {

struct ServerConfig {
    std::string token;                    // Headless token from https://www.haxball.com/headlesstoken
    std::string roomName = "C++ Native HaxBall Server";
    std::string password;                 // Empty = open room
    std::string flag = "nl";              // 2-3 letter country code
    float lat = 52.37f;                   // Geo latitude for room list distance
    float lon = 4.89f;                    // Geo longitude for room list distance
    int maxPlayers = 16;                  // 2..30
    bool publicRoom = true;               // Show in public HaxBall room list
    bool autoAdminFirst = true;           // Automatically give admin to first player / when no admin exists
    bool verbose = false;
    std::shared_ptr<Stadium> stadium;     // Initial stadium (defaults to Classic)
};

struct DiscPropUpdate {
    std::optional<float> x;
    std::optional<float> y;
    std::optional<float> xspeed;
    std::optional<float> yspeed;
    std::optional<float> xgravity;
    std::optional<float> ygravity;
    std::optional<float> radius;
    std::optional<float> bCoef;
    std::optional<float> invMass;
    std::optional<float> damping;
    std::optional<int32_t> color;
    std::optional<int32_t> cMask;
    std::optional<int32_t> cGroup;

    bool empty() const {
        return !x && !y && !xspeed && !yspeed && !xgravity && !ygravity &&
               !radius && !bCoef && !invMass && !damping &&
               !color && !cMask && !cGroup;
    }
};

class HaxballServer {
public:
    HaxballServer();
    ~HaxballServer();

    bool start(const ServerConfig& cfg);
    void stop();
    void runBlocking(); // Runs 60Hz authoritative tick loop until stop() is called

    bool isRunning() const { return running.load(); }
    std::string getRoomId() const;
    std::string getRoomLink() const;
    World& getWorld() { return world; }
    const World& getWorld() const { return world; }

    // Server-side room control helpers (broadcast to all players)
    void sendAnnouncement(const std::string& msg, uint32_t color = 0xFFFFFF, uint8_t style = 0, uint8_t sound = 1, std::optional<uint32_t> targetPlayerId = std::nullopt);
    void setStadium(std::shared_ptr<Stadium> st);
    void setPlayerAdmin(uint32_t playerId, bool isAdmin);
    void setPlayerTeam(uint32_t playerId, int team);
    void setHeadlessAvatar(uint32_t playerId, const std::optional<std::string>& avatar);
    void setDiscProperties(int32_t id, bool isPlayer, const std::optional<float> fProps[10], const std::optional<int32_t> iProps[3]);
    void setDiscProperties(int32_t id, bool isPlayer, const DiscPropUpdate& props);
    void setScoreLimit(int limit);
    void setTimeLimit(int minutes);
    void setTeamsLock(bool locked);
    void startGame();
    void stopGame();
    void pauseGame(bool pause);

    // Per-player targeted ImmediateAction helpers (sent ONLY to targetPlayerId — ideal for private HUDs!)
    void sendDiscPropertiesToPlayer(uint32_t targetPlayerId, int32_t discId, bool isPlayer, const DiscPropUpdate& props);
    void sendHeadlessAvatarToPlayer(uint32_t targetPlayerId, uint32_t avatarPlayerId, const std::optional<std::string>& avatar);

    // Custom scripting hooks
    std::function<void(World& world, uint32_t frame)> onTick;
    std::function<void(const Player& player)> onPlayerJoin;
    std::function<void(uint32_t playerId, const std::string& name)> onPlayerLeave;
    std::function<bool(const Player& player, const std::string& msg)> onPlayerChat; // return false to suppress broadcast
    std::function<void(int scoringTeam)> onGoal;
    std::function<void(const BallKickEvent& ev)> onPlayerBallKick;
    std::function<void()> onGameStart;
    std::function<void()> onGameStop;

    // Optional local/offline loopback hooks (used by haxball_client's Local 2.5D mode)
    std::function<void(uint32_t targetPlayerId, int32_t discId, bool isPlayer, const DiscPropUpdate& props)> onLocalTargetedDiscUpdate;
    std::function<void(const std::string& msg, uint32_t color, uint8_t style, uint8_t sound)> onLocalAnnouncement;

private:
    struct PendingOffer {
        uint32_t connId = 0;
        std::string ipHash;
        std::shared_ptr<rtc::PeerConnection> pc;
        std::shared_ptr<rtc::DataChannel> dcs[3];
        std::atomic<int> channelsOpen{0};
        bool answerSent = false;
        bool signalingClosed = false;
        std::vector<nlohmann::json> localCandidates;
    };

    struct PeerSession {
        uint32_t connId = 0;
        uint32_t playerId = 0;
        std::string ipHash;
        std::shared_ptr<rtc::PeerConnection> pc;
        std::shared_ptr<rtc::DataChannel> dcs[3];
        std::vector<uint8_t> challenge;
        bool authenticated = false;
        bool disconnected = false;
        uint32_t lastTimedFrame = 0;
        int32_t ping = 0;
    };

    struct QueuedAction {
        uint32_t frame = 0;
        uint32_t order = 0;
        uint16_t senderId = 0;
        uint32_t clientSeq = 0;
        uint8_t eventType = 0;
        std::vector<uint8_t> payload; // Serialized payload bytes (after eventType)
    };

    bool requestHostEndpoint(const std::string& token, std::string& outWsUrl, std::string& outWsToken);
    void openSignalingWebSocket(const std::string& wsUrl, const std::string& wsToken);

    void handleSignalingMessage(const uint8_t* data, size_t size);
    void handleIncomingOffer(BufferReader& r);
    void handleIncomingCandidate(BufferReader& r);
    void sendSignalingReject(uint32_t connId, uint16_t reasonCode);
    void sendSignalingPacket(uint8_t opcode, uint32_t connId, const uint8_t* uncompressed, size_t len);
    void sendRoomInfoLocked();
    void sendKeepAliveLocked();

    void promotePendingToPeerLocked(const std::shared_ptr<PendingOffer>& pending);
    void handlePeerMessage(const std::shared_ptr<PeerSession>& peer, int channelIdx, const uint8_t* data, size_t size);
    void handlePeerAuth(const std::shared_ptr<PeerSession>& peer, BufferReader& r);
    void handlePeerAction(const std::shared_ptr<PeerSession>& peer, BufferReader& r);
    void handlePeerPing(const std::shared_ptr<PeerSession>& peer, BufferReader& r);
    void handlePeerDisconnect(const std::shared_ptr<PeerSession>& peer);

    void sendGameStateLocked(const std::shared_ptr<PeerSession>& peer);
    void broadcastActionLocked(const QueuedAction& act);
    void writeBroadcastActionPayload(BufferWriter& bw, const QueuedAction& act) const;
    void broadcastFrameSyncLocked();
    void broadcastPingsLocked();
    void sendRawToPeer(const std::shared_ptr<PeerSession>& peer, int channelIdx, const std::vector<uint8_t>& bytes);
    void broadcastRawLocked(int channelIdx, const std::vector<uint8_t>& bytes);

    void emitServerActionLocked(uint8_t eventType, const std::vector<uint8_t>& payload, uint16_t senderId = 0, uint32_t clientSeq = 0, bool isTimed = false, std::optional<uint32_t> explicitFrame = std::nullopt);
    bool applyActionPayloadLocked(uint8_t eventType, uint16_t senderId, const std::vector<uint8_t>& payload);
    void stepOneTickLocked();
    double getHostFrameFloatLocked() const;
    void ensureAdminPresentLocked();

    ServerConfig config;
    std::atomic<bool> running{false};

    mutable std::recursive_mutex serverMutex;
    std::shared_ptr<rtc::WebSocket> ws;
    std::string signalingWsUrl;
    std::string roomId;
    std::string reconnectToken;
    bool wsNeedsReconnect = false;
    std::chrono::steady_clock::time_point wsClosedAt;

    std::unordered_map<uint32_t, std::shared_ptr<PendingOffer>> pendingOffers;
    std::unordered_map<uint32_t, std::shared_ptr<PeerSession>> peersByConn;
    std::unordered_map<uint32_t, std::shared_ptr<PeerSession>> peersByPlayerId;
    uint32_t nextPlayerId = 1;

    World world;
    uint32_t currentFrame = 0;
    uint32_t totalActionsProcessed = 0;
    uint32_t actionsAtCurrentFrame = 0;
    uint32_t lastFrameSyncSent = 0;
    std::vector<QueuedAction> futureActions;

    std::chrono::steady_clock::time_point hostStartTime;
    std::chrono::steady_clock::time_point lastKeepAliveTime;
    std::chrono::steady_clock::time_point lastRoomInfoTime;
    std::chrono::steady_clock::time_point lastPingBroadcastTime;
    bool roomInfoDirty = false;
};

} // namespace haxball
