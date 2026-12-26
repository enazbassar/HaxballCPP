#include "haxball_server.hpp"

#include <openssl/ssl.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>

using json = nlohmann::json;

namespace haxball {

namespace {

static std::string urlEncode(const std::string& value) {
    std::ostringstream escaped;
    escaped.fill('0');
    escaped << std::hex;
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            escaped << c;
        } else {
            escaped << std::uppercase << '%' << std::setw(2) << static_cast<int>(c) << std::nouppercase;
        }
    }
    return escaped.str();
}

static std::string httpsPostForm(const std::string& host, const std::string& path, const std::string& formBody, int& outHttpStatus) {
    outHttpStatus = 0;
    SSL_library_init();
    OpenSSL_add_all_algorithms();
    SSL_load_error_strings();

    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return "";

    BIO* bio = BIO_new_ssl_connect(ctx);
    if (!bio) {
        SSL_CTX_free(ctx);
        return "";
    }

    SSL* ssl = nullptr;
    BIO_get_ssl(bio, &ssl);
    SSL_set_mode(ssl, SSL_MODE_AUTO_RETRY);
    SSL_set_tlsext_host_name(ssl, host.c_str());
    BIO_set_conn_hostname(bio, (host + ":443").c_str());

    if (BIO_do_connect(bio) <= 0) {
        std::cerr << "[Server] TLS connect to " << host << " failed." << std::endl;
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return "";
    }

    std::ostringstream req;
    req << "POST " << path << " HTTP/1.0\r\n"
        << "Host: " << host << "\r\n"
        << "Origin: https://www.haxball.com\r\n"
        << "Referer: https://www.haxball.com/headless\r\n"
        << "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/133.0.0.0 Safari/537.36\r\n"
        << "Accept: */*\r\n"
        << "Content-Type: application/x-www-form-urlencoded\r\n"
        << "Content-Length: " << formBody.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << formBody;

    std::string reqStr = req.str();
    BIO_write(bio, reqStr.data(), static_cast<int>(reqStr.size()));

    std::string resp;
    char buf[8192];
    int len = 0;
    while ((len = BIO_read(bio, buf, sizeof(buf))) > 0) {
        resp.append(buf, len);
    }
    BIO_free_all(bio);
    SSL_CTX_free(ctx);

    size_t hdrEnd = resp.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) return "";

    size_t sp1 = resp.find(' ');
    if (sp1 != std::string::npos && sp1 < hdrEnd) {
        try { outHttpStatus = std::stoi(resp.substr(sp1 + 1, 3)); } catch (...) {}
    }

    return resp.substr(hdrEnd + 4);
}

static std::string toHexHash(const std::vector<uint8_t>& bytes) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(hex[(b >> 4) & 0xF]);
        out.push_back(hex[b & 0xF]);
    }
    return out;
}

} // namespace

HaxballServer::HaxballServer() {}

HaxballServer::~HaxballServer() {
    stop();
}

std::string HaxballServer::getRoomId() const {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    return roomId;
}

std::string HaxballServer::getRoomLink() const {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    if (roomId.empty()) return "";
    return "https://www.haxball.com/play?c=" + roomId;
}

bool HaxballServer::requestHostEndpoint(const std::string& token, std::string& outWsUrl, std::string& outWsToken) {
    std::string body = "token=" + urlEncode(token) + "&rcr=";
    int httpStatus = 0;
    std::string respBody = httpsPostForm("www.haxball.com", "/rs/api/host", body, httpStatus);
    if (respBody.empty()) {
        std::cerr << "[Server] Empty response from https://www.haxball.com/rs/api/host (HTTP " << httpStatus << ")" << std::endl;
        return false;
    }

    try {
        auto j = json::parse(respBody);
        const auto& d = (j.contains("data") && j["data"].is_object()) ? j["data"] : j;
        std::string action = d.value("action", "");
        if (action == "connect") {
            outWsUrl = d.value("url", "");
            outWsToken = d.value("token", "");
            if (outWsUrl.empty() || outWsToken.empty()) {
                std::cerr << "[Server] Missing url/token in host API response: " << respBody << std::endl;
                return false;
            }
            return true;
        } else if (action == "recaptcha") {
            std::cerr << "[Server] Token rejected / expired (HaxBall requested recaptcha)." << std::endl;
            std::cerr << "[Server] Get a fresh headless token at: https://www.haxball.com/headlesstoken" << std::endl;
            return false;
        } else {
            std::cerr << "[Server] Unexpected host API response (HTTP " << httpStatus << "): " << respBody << std::endl;
            return false;
        }
    } catch (const std::exception& e) {
        std::cerr << "[Server] Failed to parse host API JSON (HTTP " << httpStatus << "): " << e.what()
                  << "\nBody: " << respBody.substr(0, 300) << std::endl;
        return false;
    }
}

bool HaxballServer::start(const ServerConfig& cfg) {
    stop();

    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        config = cfg;
        config.maxPlayers = std::clamp(config.maxPlayers, 2, 30);
        if (config.roomName.empty()) config.roomName = "C++ Native HaxBall Server";
        if (config.roomName.size() > 40) config.roomName.resize(40);
        if (config.flag.empty()) config.flag = "nl";
        if (config.flag.size() > 3) config.flag.resize(3);

        auto st = config.stadium ? config.stadium : Stadium::createClassic();
        world = World(st);
        world.roomName = config.roomName;
        world.scoreLimit = 3;
        world.timeLimit = 3;
        world.stopGame(); // Start in lobby so joining player can pick team & start (or auto-start)

        world.onGoal = [this](int scoringTeam) {
            if (onGoal) onGoal(scoringTeam);
        };
        world.onPlayerBallKick = [this](const BallKickEvent& ev) {
            if (onPlayerBallKick) onPlayerBallKick(ev);
        };

        currentFrame = 0;
        totalActionsProcessed = 0;
        actionsAtCurrentFrame = 0;
        lastFrameSyncSent = 0;
        nextPlayerId = 1;
        futureActions.clear();
        roomId.clear();
        reconnectToken.clear();

        auto now = std::chrono::steady_clock::now();
        hostStartTime = now;
        lastKeepAliveTime = now;
        lastRoomInfoTime = now;
        lastPingBroadcastTime = now;
        roomInfoDirty = config.publicRoom;
    }

    if (config.token.empty()) {
        std::cerr << "[Server] No headless token provided!" << std::endl;
        std::cerr << "[Server] Get one at https://www.haxball.com/headlesstoken and pass --token <token>" << std::endl;
        return false;
    }

    std::cout << "[Server] Registering room with HaxBall signaling API..." << std::endl;
    std::string wsUrl, wsToken;
    if (!requestHostEndpoint(config.token, wsUrl, wsToken)) {
        return false;
    }

    running = true;
    openSignalingWebSocket(wsUrl, wsToken);
    return true;
}

void HaxballServer::openSignalingWebSocket(const std::string& rawWsUrl, const std::string& wsToken) {
    std::string wsUrl = rawWsUrl;
    if (wsUrl.size() < 4 || wsUrl.substr(wsUrl.size() - 4) != "host") {
        if (!wsUrl.empty() && wsUrl.back() != '/') wsUrl += '/';
        wsUrl += "host";
    }
    std::string fullUrl;
    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        signalingWsUrl = wsUrl;
        wsNeedsReconnect = false;
        if (!roomId.empty() && !reconnectToken.empty() && wsToken == reconnectToken) {
            fullUrl = wsUrl + "?id=" + urlEncode(roomId) + "&token=" + urlEncode(wsToken);
        } else {
            fullUrl = wsUrl + "?token=" + urlEncode(wsToken);
        }
    }

    rtc::WebSocket::Configuration wsConfig;
    if (std::ifstream("/etc/ssl/cert.pem").good()) {
        wsConfig.caCertificatePemFile = "/etc/ssl/cert.pem";
    }

    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    ws = std::make_shared<rtc::WebSocket>(wsConfig);

    ws->onOpen([this]() {
        std::lock_guard<std::recursive_mutex> lk(serverMutex);
        std::cout << "[Signaling] Host WebSocket connected!" << std::endl;
        wsNeedsReconnect = false;
        auto now = std::chrono::steady_clock::now();
        lastKeepAliveTime = now;
        lastRoomInfoTime = now;
        if (config.publicRoom) {
            sendRoomInfoLocked();
        }
    });

    ws->onClosed([this]() {
        std::lock_guard<std::recursive_mutex> lk(serverMutex);
        if (!running.load()) return;
        std::cerr << "[Signaling] Host WebSocket closed." << std::endl;
        if (!reconnectToken.empty() && !signalingWsUrl.empty()) {
            wsNeedsReconnect = true;
            wsClosedAt = std::chrono::steady_clock::now();
            std::cout << "[Signaling] Scheduling automatic reconnect in 2s..." << std::endl;
        }
    });

    ws->onError([this](std::string err) {
        std::cerr << "[Signaling] Host WebSocket error: " << err << std::endl;
    });

    ws->onMessage([this](rtc::message_variant data) {
        if (!std::holds_alternative<rtc::binary>(data)) return;
        const auto& raw = std::get<rtc::binary>(data);
        if (raw.empty()) return;
        handleSignalingMessage(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
    });

    rtc::WebSocket::Headers headers;
    headers["Origin"] = "https://www.haxball.com";
    headers["Cache-Control"] = "no-cache";
    headers["Pragma"] = "no-cache";
    headers["User-Agent"] = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/133.0.0.0 Safari/537.36";

    if (config.verbose) {
        std::cout << "[Signaling] Opening " << wsUrl << "?token=..." << std::endl;
    }
    ws->open(fullUrl, headers);
}

void HaxballServer::stop() {
    running = false;
    std::lock_guard<std::recursive_mutex> lock(serverMutex);

    for (auto& kv : peersByConn) {
        auto& peer = kv.second;
        for (int i = 0; i < 3; ++i) {
            if (peer->dcs[i]) { try { peer->dcs[i]->close(); } catch (...) {} peer->dcs[i].reset(); }
        }
        if (peer->pc) { try { peer->pc->close(); } catch (...) {} peer->pc.reset(); }
    }
    peersByConn.clear();
    peersByPlayerId.clear();

    for (auto& kv : pendingOffers) {
        auto& pend = kv.second;
        for (int i = 0; i < 3; ++i) {
            if (pend->dcs[i]) { try { pend->dcs[i]->close(); } catch (...) {} pend->dcs[i].reset(); }
        }
        if (pend->pc) { try { pend->pc->close(); } catch (...) {} pend->pc.reset(); }
    }
    pendingOffers.clear();

    if (ws) {
        try { ws->close(); } catch (...) {}
        ws.reset();
    }
}

void HaxballServer::sendRoomInfoLocked() {
    if (!ws || !ws->isOpen() || !config.publicRoom) return;

    // RoomInfo binary layout (little-endian for u16 & f32, exact mirror of HaxBall RoomInfo)
    BufferWriter info;
    info.writeU16LE(9); // Protocol version 9
    std::string nm = world.roomName.substr(0, 40);
    info.writeU8(static_cast<uint8_t>(nm.size()));
    info.writeBytes(reinterpret_cast<const uint8_t*>(nm.data()), nm.size());

    std::string fl = config.flag.substr(0, 3);
    info.writeU8(static_cast<uint8_t>(fl.size()));
    info.writeBytes(reinterpret_cast<const uint8_t*>(fl.data()), fl.size());

    info.writeF32LE(config.lat);
    info.writeF32LE(config.lon);
    info.writeU8(config.password.empty() ? 0 : 1);
    info.writeU8(static_cast<uint8_t>(config.maxPlayers));
    info.writeU8(static_cast<uint8_t>(std::min<size_t>(world.players.size(), 255)));

    BufferWriter pkt;
    pkt.writeU8(7);
    pkt.writeBytes(info.buf.data(), info.buf.size());
    try {
        ws->send(reinterpret_cast<const std::byte*>(pkt.buf.data()), pkt.buf.size());
    } catch (...) {}

    roomInfoDirty = false;
    lastRoomInfoTime = std::chrono::steady_clock::now();
}

void HaxballServer::sendKeepAliveLocked() {
    if (!ws || !ws->isOpen()) return;
    uint8_t b = 8;
    try {
        ws->send(reinterpret_cast<const std::byte*>(&b), 1);
    } catch (...) {}
    lastKeepAliveTime = std::chrono::steady_clock::now();
}

void HaxballServer::sendSignalingReject(uint32_t connId, uint16_t reasonCode) {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    if (!ws || !ws->isOpen()) return;
    BufferWriter bw;
    bw.writeU8(0);
    bw.writeU32BE(connId);
    bw.writeU16BE(reasonCode);
    try {
        ws->send(reinterpret_cast<const std::byte*>(bw.buf.data()), bw.buf.size());
    } catch (...) {}
}

void HaxballServer::sendSignalingPacket(uint8_t opcode, uint32_t connId, const uint8_t* uncompressed, size_t len) {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    if (!ws || !ws->isOpen()) return;
    BufferWriter bw;
    bw.writeU8(opcode);
    bw.writeU32BE(connId);
    if (uncompressed && len > 0) {
        auto comp = raw_deflate(uncompressed, len);
        bw.writeBytes(comp.data(), comp.size());
    }
    try {
        ws->send(reinterpret_cast<const std::byte*>(bw.buf.data()), bw.buf.size());
    } catch (...) {}
}

void HaxballServer::handleSignalingMessage(const uint8_t* data, size_t size) {
    try {
        BufferReader r(data, size);
        uint8_t opcode = r.readU8();
        switch (opcode) {
            case 1:
                handleIncomingOffer(r);
                break;
            case 4:
                handleIncomingCandidate(r);
                break;
            case 5: { // Room ID assigned
                uint8_t len = r.readU8();
                auto bytes = r.readBytes(len);
                std::string id(bytes.begin(), bytes.end());
                {
                    std::lock_guard<std::recursive_mutex> lock(serverMutex);
                    roomId = id;
                }
                std::cout << "\n============================================================" << std::endl;
                std::cout << "  C++ HaxBall Server ONLINE!" << std::endl;
                std::cout << "  Room Name : " << config.roomName << std::endl;
                std::cout << "  Room Link : https://www.haxball.com/play?c=" << id << std::endl;
                std::cout << "  Room ID   : " << id << std::endl;
                std::cout << "  Visibility: " << (config.publicRoom ? "Public (Room List)" : "Private (Link Only)") << std::endl;
                std::cout << "============================================================\n" << std::endl;
                break;
            }
            case 6: { // Reconnect token refresh
                auto rem = r.readBytes(r.remaining());
                std::lock_guard<std::recursive_mutex> lock(serverMutex);
                reconnectToken.assign(rem.begin(), rem.end());
                break;
            }
            case 8: { // Keepalive ping from signaling server -> respond with pong (0x08)
                std::lock_guard<std::recursive_mutex> lock(serverMutex);
                sendKeepAliveLocked();
                break;
            }
            case 111: {
                // Optional peer identity metadata from HaxBall signaling server
                break;
            }
            default:
                if (config.verbose) {
                    std::cout << "[Signaling] Unhandled opcode: " << (int)opcode << std::endl;
                }
                break;
        }
    } catch (const std::exception& e) {
        std::cerr << "[Signaling] Message parse error: " << e.what() << std::endl;
    }
}

void HaxballServer::handleIncomingOffer(BufferReader& r) {
    uint32_t connId = r.readU32BE();
    uint8_t ipLen = r.readU8();
    auto ipBytes = r.readBytes(ipLen);
    std::string ipHash = toHexHash(ipBytes);

    std::string offerSdp;
    std::string candJsonStr;
    uint16_t protoVer = 0;
    std::optional<std::string> clientPass;
    try {
        auto inflated = raw_inflate(r.data + r.pos, r.remaining());
        BufferReader dr(inflated.data(), inflated.size());
        (void)dr.readU8(); // flag
        offerSdp = dr.readStr();
        candJsonStr = dr.readStr();
        protoVer = dr.readU16BE();
        clientPass = dr.readOptStr();
    } catch (const std::exception& e) {
        std::cerr << "[Signaling] Failed to decode offer from conn " << connId << ": " << e.what() << std::endl;
        sendSignalingReject(connId, 0);
        return;
    }

    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        if (pendingOffers.size() >= 16) {
            sendSignalingReject(connId, 4104); // Too many pending connections
            return;
        }
        if ((int)peersByPlayerId.size() >= config.maxPlayers) {
            sendSignalingReject(connId, 4100); // Room full
            return;
        }
        if (protoVer != 9) {
            sendSignalingReject(connId, 4103); // Incompatible version
            return;
        }
        if (!config.password.empty() && clientPass.value_or("") != config.password) {
            sendSignalingReject(connId, 4101); // Wrong password
            return;
        }
    }

    if (config.verbose) {
        std::cout << "[Signaling] Incoming WebRTC offer connId=" << connId << " ipHash=" << ipHash.substr(0, 12) << "..." << std::endl;
    }

    auto pending = std::make_shared<PendingOffer>();
    pending->connId = connId;
    pending->ipHash = ipHash;

    rtc::Configuration rtcCfg;
    rtcCfg.iceServers.emplace_back("stun:stun.l.google.com:19302");
    rtcCfg.iceServers.emplace_back("stun:stun1.l.google.com:19302");
    auto pc = std::make_shared<rtc::PeerConnection>(rtcCfg);
    pending->pc = pc;

    std::weak_ptr<PendingOffer> weakPend = pending;

    pc->onLocalDescription([this, weakPend](rtc::Description desc) {
        if (desc.type() != rtc::Description::Type::Answer) return;
        auto p = weakPend.lock();
        if (!p) return;
        std::string sdpStr = std::string(desc);
        std::string candsJson;
        {
            std::lock_guard<std::recursive_mutex> lock(serverMutex);
            if (p->signalingClosed || p->answerSent) return;
            p->answerSent = true;
            candsJson = json(p->localCandidates).dump();
        }
        BufferWriter payload;
        payload.writeStr(sdpStr);
        payload.writeStr(candsJson);
        sendSignalingPacket(1, p->connId, payload.buf.data(), payload.buf.size());
        if (config.verbose) {
            std::cout << "[Signaling] Sent SDP Answer to connId=" << p->connId << std::endl;
        }
    });

    pc->onLocalCandidate([this, weakPend](rtc::Candidate cand) {
        auto p = weakPend.lock();
        if (!p) return;
        json cj;
        cj["candidate"] = cand.candidate();
        cj["sdpMid"] = cand.mid();
        cj["sdpMLineIndex"] = 0;

        bool shouldTrickle = false;
        {
            std::lock_guard<std::recursive_mutex> lock(serverMutex);
            if (p->signalingClosed) return;
            p->localCandidates.push_back(cj);
            shouldTrickle = p->answerSent;
        }
        if (shouldTrickle) {
            BufferWriter payload;
            payload.writeStr(cj.dump());
            sendSignalingPacket(4, p->connId, payload.buf.data(), payload.buf.size());
        }
    });

    pc->onStateChange([this, weakPend](rtc::PeerConnection::State state) {
        if (state == rtc::PeerConnection::State::Failed || state == rtc::PeerConnection::State::Closed) {
            auto p = weakPend.lock();
            if (!p) return;
            std::shared_ptr<PeerSession> activePeer;
            {
                std::lock_guard<std::recursive_mutex> lock(serverMutex);
                if (pendingOffers.erase(p->connId) > 0 && !p->signalingClosed) {
                    p->signalingClosed = true;
                    sendSignalingPacket(0, p->connId, nullptr, 0);
                }
                auto it = peersByConn.find(p->connId);
                if (it != peersByConn.end()) activePeer = it->second;
            }
            if (activePeer) {
                handlePeerDisconnect(activePeer);
            }
        }
    });

    auto setupPendingChannel = [this, weakPend](int idx, std::shared_ptr<rtc::DataChannel> dc) {
        auto p = weakPend.lock();
        if (!p) return;
        p->dcs[idx] = dc;
        dc->onOpen([this, weakPend, idx]() {
            auto pend = weakPend.lock();
            if (!pend) return;
            int cnt = ++pend->channelsOpen;
            if (config.verbose) {
                std::cout << "[WebRTC] connId=" << pend->connId << " DataChannel #" << idx << " opened (" << cnt << "/3)" << std::endl;
            }
            if (cnt == 3) {
                std::lock_guard<std::recursive_mutex> lock(serverMutex);
                if (pendingOffers.count(pend->connId)) {
                    promotePendingToPeerLocked(pend);
                }
            }
        });
    };

    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        pendingOffers[connId] = pending;
    }

    try {
        // Set remote offer FIRST so libdatachannel acts as Answerer (not Offerer!)
        pc->setRemoteDescription(rtc::Description(offerSdp, "offer"));

        // Create HaxBall's 3 negotiated SCTP DataChannels (exact match to browser client!)
        rtc::DataChannelInit init0;
        init0.id = 0;
        init0.negotiated = true;
        init0.reliability.unordered = false;
        setupPendingChannel(0, pc->createDataChannel("c1", init0));

        rtc::DataChannelInit init1;
        init1.id = 1;
        init1.negotiated = true;
        init1.reliability.unordered = true;
        setupPendingChannel(1, pc->createDataChannel("c2", init1));

        rtc::DataChannelInit init2;
        init2.id = 2;
        init2.negotiated = true;
        init2.reliability.unordered = true;
        init2.reliability.maxRetransmits = 0;
        setupPendingChannel(2, pc->createDataChannel("c3", init2));

        auto cands = json::parse(candJsonStr);
        if (cands.is_array()) {
            for (const auto& item : cands) {
                std::string c = item.value("candidate", "");
                std::string mid = item.value("sdpMid", "0");
                if (!c.empty()) {
                    try { pc->addRemoteCandidate(rtc::Candidate(c, mid)); } catch (...) {}
                }
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "[WebRTC] Offer negotiation failed for connId=" << connId << ": " << e.what() << std::endl;
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        pendingOffers.erase(connId);
        sendSignalingReject(connId, 0);
    }
}

void HaxballServer::handleIncomingCandidate(BufferReader& r) {
    uint32_t connId = r.readU32BE();
    std::string candJsonStr;
    try {
        auto inflated = raw_inflate(r.data + r.pos, r.remaining());
        BufferReader dr(inflated.data(), inflated.size());
        candJsonStr = dr.readStr();
    } catch (...) {
        return;
    }

    std::shared_ptr<rtc::PeerConnection> pc;
    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        auto it = pendingOffers.find(connId);
        if (it != pendingOffers.end()) pc = it->second->pc;
    }
    if (!pc) return;

    try {
        auto item = json::parse(candJsonStr);
        std::string c = item.value("candidate", "");
        std::string mid = item.value("sdpMid", "0");
        if (!c.empty()) {
            pc->addRemoteCandidate(rtc::Candidate(c, mid));
        }
    } catch (...) {}
}

void HaxballServer::promotePendingToPeerLocked(const std::shared_ptr<PendingOffer>& pending) {
    pendingOffers.erase(pending->connId);
    if (!pending->signalingClosed) {
        pending->signalingClosed = true;
        sendSignalingPacket(0, pending->connId, nullptr, 0);
    }

    auto peer = std::make_shared<PeerSession>();
    peer->connId = pending->connId;
    peer->ipHash = pending->ipHash;
    peer->pc = pending->pc;
    for (int i = 0; i < 3; ++i) peer->dcs[i] = pending->dcs[i];
    peer->challenge.resize(8);
    RAND_bytes(peer->challenge.data(), 8);

    peersByConn[peer->connId] = peer;

    std::weak_ptr<PeerSession> weakPeer = peer;
    for (int i = 0; i < 3; ++i) {
        auto dc = peer->dcs[i];
        if (!dc) continue;
        dc->onMessage([this, weakPeer, i](rtc::message_variant data) {
            auto sp = weakPeer.lock();
            if (!sp || !std::holds_alternative<rtc::binary>(data)) return;
            const auto& raw = std::get<rtc::binary>(data);
            handlePeerMessage(sp, i, reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
        });
        dc->onClosed([this, weakPeer]() {
            auto sp = weakPeer.lock();
            if (sp) handlePeerDisconnect(sp);
        });
    }

    // Send Auth Challenge (type 0) on c1
    BufferWriter bw;
    bw.writeU8(0);
    bw.writeVarInt(static_cast<uint32_t>(peer->challenge.size()));
    bw.writeBytes(peer->challenge.data(), peer->challenge.size());
    sendRawToPeer(peer, 0, bw.buf);

    if (config.verbose) {
        std::cout << "[Server] Peer connId=" << peer->connId << " channels ready, sent auth challenge." << std::endl;
    }
}

void HaxballServer::sendRawToPeer(const std::shared_ptr<PeerSession>& peer, int channelIdx, const std::vector<uint8_t>& bytes) {
    if (!peer || channelIdx < 0 || channelIdx > 2) return;
    auto dc = peer->dcs[channelIdx];
    if (!dc || !dc->isOpen()) return;
    try {
        dc->send(reinterpret_cast<const std::byte*>(bytes.data()), bytes.size());
    } catch (...) {}
}

void HaxballServer::broadcastRawLocked(int channelIdx, const std::vector<uint8_t>& bytes) {
    for (const auto& kv : peersByPlayerId) {
        if (kv.second && kv.second->authenticated) {
            sendRawToPeer(kv.second, channelIdx, bytes);
        }
    }
}

void HaxballServer::handlePeerMessage(const std::shared_ptr<PeerSession>& peer, int channelIdx, const uint8_t* data, size_t size) {
    if (size == 0) return;
    try {
        BufferReader r(data, size);
        uint8_t type = r.readU8();
        if (!peer->authenticated) {
            if (type == 0) {
                handlePeerAuth(peer, r);
            }
            return;
        }
        switch (type) {
            case 1: handlePeerAction(peer, r); break;
            case 2: handlePeerPing(peer, r); break;
            default: break;
        }
    } catch (const std::exception& e) {
        std::cerr << "[Server] Peer #" << peer->playerId << " ch#" << channelIdx << " error: " << e.what() << std::endl;
    }
}

void HaxballServer::handlePeerAuth(const std::shared_ptr<PeerSession>& peer, BufferReader& r) {
    uint32_t sigLen = r.readVarInt();
    (void)r.readBytes(sigLen); // Client's signed auth challenge (ECDSA P-256 JWK + sig)

    uint32_t metaLen = r.readVarInt();
    auto metaBytes = r.readBytes(metaLen);
    BufferReader mr(metaBytes.data(), metaBytes.size());

    std::string pName = mr.readStr();
    std::string pFlag = mr.readStr();
    std::string pAvatar = mr.readOptStr().value_or("");

    if (pName.empty()) pName = "Player";
    if (pName.size() > 25) pName.resize(25);
    if (pFlag.empty()) pFlag = "nl";
    if (pFlag.size() > 3) pFlag.resize(3);

    Player joinedCopy;
    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        if (peer->disconnected) return;

        uint32_t pid = nextPlayerId++;
        peer->playerId = pid;
        peersByPlayerId[pid] = peer;

        // 1. Broadcast JoinRoom (eventType = 5) to existing peers AND apply to authoritative World
        BufferWriter joinPay;
        joinPay.writeI32BE(static_cast<int32_t>(pid));
        joinPay.writeOptStr(&pName);
        joinPay.writeOptStr(&pFlag);
        joinPay.writeOptStr(pAvatar.empty() ? nullptr : &pAvatar);
        emitServerActionLocked(5, joinPay.buf, 0, 0, false);

        // 2. If autoAdminFirst and nobody has admin yet, grant admin to this player!
        ensureAdminPresentLocked();

        // 3. Mark authenticated and send full GameState snapshot (type 1 on c1)
        peer->authenticated = true;
        sendGameStateLocked(peer);

        // 4. Send initial FrameSync immediately so browser starts smoothly
        broadcastFrameSyncLocked();

        if (const auto* pl = world.getPlayer(pid)) {
            joinedCopy = *pl;
        }
        roomInfoDirty = true;
    }

    std::cout << "[Room] + Player joined: #" << joinedCopy.id << " '" << joinedCopy.name
              << "' [" << joinedCopy.flag << "] (total: " << world.players.size() << ")" << std::endl;

    sendAnnouncement("Welcome to " + config.roomName + "! (Native C++ Server)", 0x38BDF8, 1, 1, joinedCopy.id);

    if (onPlayerJoin) {
        onPlayerJoin(joinedCopy);
    }
}

void HaxballServer::sendGameStateLocked(const std::shared_ptr<PeerSession>& peer) {
    BufferWriter sw;
    sw.writeU16BE(static_cast<uint16_t>(peer->playerId));
    sw.writeU32BE(currentFrame);
    sw.writeU32BE(totalActionsProcessed);
    sw.writeVarInt(actionsAtCurrentFrame);
    world.serialize(sw);

    for (const auto& act : futureActions) {
        writeBroadcastActionPayload(sw, act);
    }

    auto compressed = raw_deflate(sw.buf.data(), sw.buf.size());
    BufferWriter pkt;
    pkt.writeU8(1); // GameState packet
    pkt.writeBytes(compressed.data(), compressed.size());
    sendRawToPeer(peer, 0, pkt.buf);
}

void HaxballServer::writeBroadcastActionPayload(BufferWriter& bw, const QueuedAction& act) const {
    bw.writeU32BE(act.frame);
    bw.writeVarInt(act.order);
    bw.writeU16BE(act.senderId);
    bw.writeU32BE(act.clientSeq);
    bw.writeU8(act.eventType);
    if (!act.payload.empty()) {
        bw.writeBytes(act.payload.data(), act.payload.size());
    }
}

void HaxballServer::broadcastActionLocked(const QueuedAction& act) {
    BufferWriter pkt;
    pkt.writeU8(2); // BroadcastAction
    writeBroadcastActionPayload(pkt, act);
    broadcastRawLocked(1, pkt.buf); // c2 (reliable unordered)
}

void HaxballServer::broadcastFrameSyncLocked() {
    if (peersByPlayerId.empty()) return;
    BufferWriter pkt;
    pkt.writeU8(3); // FrameSync
    pkt.writeU32BE(currentFrame);
    pkt.writeU32BE(totalActionsProcessed);
    broadcastRawLocked(2, pkt.buf); // c3 (unreliable unordered)
    lastFrameSyncSent = currentFrame;
}

void HaxballServer::broadcastPingsLocked() {
    if (world.players.empty() || peersByPlayerId.empty()) return;
    BufferWriter pay;
    pay.writeVarInt(static_cast<uint32_t>(world.players.size()));
    for (const auto& pl : world.players) {
        int32_t p = 0;
        auto it = peersByPlayerId.find(pl.id);
        if (it != peersByPlayerId.end() && it->second) {
            p = std::max(0, it->second->ping);
        }
        pay.writeVarInt(static_cast<uint32_t>(p));
    }
    emitServerActionLocked(17, pay.buf, 0, 0, false);
}

double HaxballServer::getHostFrameFloatLocked() const {
    auto now = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(now - hostStartTime).count();
    return ms * 0.06;
}

void HaxballServer::handlePeerPing(const std::shared_ptr<PeerSession>& peer, BufferReader& r) {
    double clientTs = r.readF64BE();
    uint32_t reportedPing = r.readVarInt();

    double hostFrame = 0.0;
    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        peer->ping = static_cast<int32_t>(reportedPing);
        hostFrame = getHostFrameFloatLocked() + 4.0;
    }

    BufferWriter reply;
    reply.writeU8(4); // PingReply
    reply.writeF64BE(hostFrame);
    reply.writeF64BE(clientTs);
    sendRawToPeer(peer, 2, reply.buf); // c3
}

void HaxballServer::handlePeerAction(const std::shared_ptr<PeerSession>& peer, BufferReader& r) {
    uint32_t reqFrame = r.readU32BE();
    uint32_t clientSeq = r.readU32BE();
    uint8_t etype = r.readU8();
    auto rawPay = r.readBytes(r.remaining());

    bool shouldCallChatHook = false;
    std::string chatText;
    Player senderCopy;

    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        const Player* sender = world.getPlayer(peer->playerId);
        if (!sender) return;

        bool isAdmin = sender->admin;
        bool allowed = false;
        bool isTimed = false;

        switch (etype) {
            case 1: // SendChatIndicator
            case 3: // SendInput
            case 4: // SendChat
            case 16: // SetPlayerSync
            case 18: // SetAvatar
                allowed = true;
                isTimed = (etype == 3);
                break;
            case 12: { // SetPlayerTeam
                if (isAdmin) {
                    allowed = true;
                } else if (!world.teamsLocked && !world.hasMatch) {
                    try {
                        BufferReader pr(rawPay.data(), rawPay.size());
                        int32_t targetId = pr.readI32BE();
                        if (static_cast<uint32_t>(targetId) == peer->playerId) allowed = true;
                    } catch (...) {}
                }
                break;
            }
            case 6:  // KickBanPlayer
            case 7:  // StartGame
            case 8:  // StopGame
            case 9:  // PauseResumeGame
            case 10: // SetGamePlayLimit
            case 11: // SetStadium
            case 13: // SetTeamsLock
            case 14: // SetPlayerAdmin
            case 15: // AutoTeams
            case 20: // ReorderPlayers
                allowed = isAdmin;
                break;
            default:
                allowed = false;
                break;
        }

        if (!allowed) return;

        // Special handling for chat hook (can suppress broadcast or run server commands!)
        if (etype == 4) {
            try {
                BufferReader pr(rawPay.data(), rawPay.size());
                chatText = pr.readStr();
                senderCopy = *sender;
                shouldCallChatHook = true;
            } catch (...) {
                return;
            }
        }

        if (!shouldCallChatHook) {
            std::optional<uint32_t> targetFrame;
            if (isTimed) {
                uint32_t clamped = std::clamp(reqFrame, currentFrame, currentFrame + 20u);
                if (clamped < peer->lastTimedFrame) clamped = peer->lastTimedFrame;
                peer->lastTimedFrame = clamped;
                targetFrame = clamped;
            }
            emitServerActionLocked(etype, rawPay, static_cast<uint16_t>(peer->playerId), clientSeq, isTimed, targetFrame);
        }
    }

    if (shouldCallChatHook) {
        std::cout << "[Chat] " << senderCopy.name << ": " << chatText << std::endl;
        bool broadcastChat = true;
        if (onPlayerChat) {
            broadcastChat = onPlayerChat(senderCopy, chatText);
        }
        if (broadcastChat) {
            std::lock_guard<std::recursive_mutex> lock(serverMutex);
            emitServerActionLocked(4, rawPay, static_cast<uint16_t>(peer->playerId), clientSeq, false);
        }
    }
}

void HaxballServer::handlePeerDisconnect(const std::shared_ptr<PeerSession>& peer) {
    uint32_t leftId = 0;
    std::string leftName;
    bool wasAuth = false;

    {
        std::lock_guard<std::recursive_mutex> lock(serverMutex);
        if (peer->disconnected) return;
        peer->disconnected = true;
        wasAuth = peer->authenticated;
        leftId = peer->playerId;

        peersByConn.erase(peer->connId);
        if (leftId != 0) {
            peersByPlayerId.erase(leftId);
        }

        if (wasAuth && leftId != 0) {
            if (const auto* pl = world.getPlayer(leftId)) {
                leftName = pl->name;
            }
            BufferWriter leavePay;
            leavePay.writeI32BE(static_cast<int32_t>(leftId));
            leavePay.writeOptStr(nullptr); // no kick reason (voluntary leave)
            leavePay.writeU8(0);           // not ban
            emitServerActionLocked(6, leavePay.buf, 0, 0, false);
            ensureAdminPresentLocked();
            roomInfoDirty = true;
        }
    }

    if (wasAuth && leftId != 0) {
        std::cout << "[Room] - Player left: #" << leftId << " '" << leftName << "'" << std::endl;
        if (onPlayerLeave) onPlayerLeave(leftId, leftName);
    }
}

void HaxballServer::ensureAdminPresentLocked() {
    if (!config.autoAdminFirst || world.players.empty()) return;
    for (const auto& pl : world.players) {
        if (pl.admin) return;
    }
    uint32_t firstId = world.players.front().id;
    BufferWriter pay;
    pay.writeI32BE(static_cast<int32_t>(firstId));
    pay.writeU8(1);
    emitServerActionLocked(14, pay.buf, 0, 0, false);
}

void HaxballServer::emitServerActionLocked(uint8_t eventType, const std::vector<uint8_t>& payload,
                                           uint16_t senderId, uint32_t clientSeq,
                                           bool isTimed, std::optional<uint32_t> explicitFrame) {
    QueuedAction act;
    act.eventType = eventType;
    act.payload = payload;
    act.senderId = senderId;
    act.clientSeq = clientSeq;

    uint32_t frame = explicitFrame.value_or(isTimed ? (currentFrame + 4u) : currentFrame);
    if (frame < currentFrame) frame = currentFrame;
    act.frame = frame;

    if (act.frame == currentFrame) {
        act.order = actionsAtCurrentFrame++;
        applyActionPayloadLocked(act.eventType, act.senderId, act.payload);
        broadcastActionLocked(act);
        broadcastFrameSyncLocked();
    } else {
        // Queue for future frame with monotonically increasing order within that frame
        uint32_t maxOrder = 0;
        bool foundSame = false;
        for (const auto& q : futureActions) {
            if (q.frame == act.frame) {
                if (!foundSame || q.order >= maxOrder) {
                    maxOrder = q.order + 1;
                    foundSame = true;
                }
            }
        }
        act.order = maxOrder;
        auto it = std::upper_bound(futureActions.begin(), futureActions.end(), act,
            [](const QueuedAction& a, const QueuedAction& b) {
                if (a.frame != b.frame) return a.frame < b.frame;
                return a.order < b.order;
            });
        futureActions.insert(it, act);
        broadcastActionLocked(act);
    }
}

bool HaxballServer::applyActionPayloadLocked(uint8_t eventType, uint16_t senderId, const std::vector<uint8_t>& payload) {
    try {
        BufferReader r(payload.data(), payload.size());
        switch (eventType) {
            case 0: // SendAnnouncement (UI only)
            case 4: // SendChat (UI only)
                return true;
            case 1: { // SendChatIndicator
                uint8_t val = r.readU8();
                if (auto* p = world.getPlayer(senderId)) p->chatIndicator = (val == 0);
                return true;
            }
            case 3: { // SendInput
                uint32_t mask = r.readU32BE();
                world.setPlayerInput(senderId, mask);
                return true;
            }
            case 5: { // JoinRoom
                int32_t pid = r.readI32BE();
                auto name = r.readOptStr();
                auto flag = r.readOptStr();
                auto avatar = r.readOptStr();
                world.addPlayer(static_cast<uint32_t>(pid), name.value_or("Player"), flag.value_or("nl"), avatar.value_or(""));
                return true;
            }
            case 6: { // KickBanPlayer / Leave
                int32_t pid = r.readI32BE();
                auto reason = r.readOptStr();
                bool isBan = r.readU8() != 0;
                world.removePlayer(static_cast<uint32_t>(pid));
                // If kicked by an admin, also close that peer's socket
                auto it = peersByPlayerId.find(static_cast<uint32_t>(pid));
                if (it != peersByPlayerId.end() && it->second && !it->second->disconnected) {
                    auto kickedPeer = it->second;
                    BufferWriter disc;
                    disc.writeU8(5);
                    disc.writeU8(isBan ? 1 : 0);
                    disc.writeStr(reason.value_or(""));
                    sendRawToPeer(kickedPeer, 0, disc.buf);
                    kickedPeer->disconnected = true;
                    peersByPlayerId.erase(it);
                    peersByConn.erase(kickedPeer->connId);
                    if (kickedPeer->pc) { try { kickedPeer->pc->close(); } catch (...) {} }
                }
                return true;
            }
            case 7: // StartGame
                world.startGame();
                if (onGameStart) onGameStart();
                return true;
            case 8: // StopGame
                world.stopGame();
                if (onGameStop) onGameStop();
                return true;
            case 9: { // PauseResumeGame
                bool pause = r.readU8() != 0;
                world.pauseResumeGame(pause);
                return true;
            }
            case 10: { // SetGamePlayLimit
                int32_t which = r.readI32BE();
                int32_t val = r.readI32BE();
                if (which == 0) world.scoreLimit = std::clamp(val, 0, 99);
                else world.timeLimit = std::clamp(val, 0, 99);
                return true;
            }
            case 11: { // SetStadium
                uint32_t compLen = r.readVarInt();
                auto comp = r.readBytes(compLen);
                auto inflated = raw_inflate(comp.data(), comp.size());
                BufferReader sr(inflated.data(), inflated.size());
                auto st = Stadium::deserialize(sr);
                if (st) {
                    world.stopGame();
                    world.stadium = st;
                }
                return true;
            }
            case 12: { // SetPlayerTeam
                int32_t pid = r.readI32BE();
                int8_t team = r.readI8();
                world.setPlayerTeam(static_cast<uint32_t>(pid), team);
                return true;
            }
            case 13: { // SetTeamsLock
                world.teamsLocked = r.readU8() != 0;
                return true;
            }
            case 14: { // SetPlayerAdmin
                int32_t pid = r.readI32BE();
                bool adm = r.readU8() != 0;
                if (auto* p = world.getPlayer(static_cast<uint32_t>(pid))) p->admin = adm;
                return true;
            }
            case 15: // AutoTeams
                world.autoTeams();
                return true;
            case 16: { // SetPlayerSync
                bool des = r.readU8() != 0;
                if (auto* p = world.getPlayer(senderId)) p->desynced = des;
                return true;
            }
            case 17: { // Ping
                uint32_t count = r.readVarInt();
                for (uint32_t i = 0; i < count && i < world.players.size(); ++i) {
                    world.players[i].ping = static_cast<int32_t>(r.readVarInt());
                }
                return true;
            }
            case 18: { // SetAvatar
                auto av = r.readOptStr();
                if (auto* p = world.getPlayer(senderId)) p->avatar = av.value_or("");
                return true;
            }
            case 19: { // SetTeamColors
                int8_t team = r.readI8();
                TeamColors tc;
                tc.deserialize(r);
                if (team == 1 || team == 2) world.teamColors[team] = tc;
                return true;
            }
            case 20: { // ReorderPlayers
                bool moveToTop = r.readU8() != 0;
                uint8_t n = r.readU8();
                std::vector<int32_t> ids;
                ids.reserve(n);
                for (uint8_t i = 0; i < n; ++i) ids.push_back(r.readI32BE());
                world.reorderPlayers(ids, moveToTop);
                return true;
            }
            case 21: { // SetKickRateLimit
                int32_t mn = r.readI32BE();
                int32_t rt = r.readI32BE();
                int32_t br = r.readI32BE();
                world.setKickRateLimit(mn, rt, br);
                return true;
            }
            case 22: { // SetHeadlessAvatar
                auto av = r.readOptStr();
                int32_t pid = r.readI32BE();
                if (auto* p = world.getPlayer(static_cast<uint32_t>(pid))) {
                    p->headlessAvatar = av;
                }
                return true;
            }
            case 23: { // SetDiscProperties
                int32_t id = r.readI32BE();
                bool isPlayer = r.readU8() != 0;
                uint16_t flags = r.readU16BE();
                std::optional<float> fp[10];
                std::optional<int32_t> ip[3];
                for (int i = 0; i < 10; ++i) if (flags & (1 << i)) fp[i] = r.readF32BE();
                for (int i = 0; i < 3; ++i) if (flags & (1 << (10 + i))) ip[i] = r.readI32BE();
                world.setDiscProperties(id, isPlayer, fp, ip);
                return true;
            }
            default:
                return false;
        }
    } catch (...) {
        return false;
    }
}

void HaxballServer::stepOneTickLocked() {
    // 1. Apply any queued actions scheduled for currentFrame
    size_t consumed = 0;
    while (consumed < futureActions.size() && futureActions[consumed].frame <= currentFrame) {
        const auto& act = futureActions[consumed];
        applyActionPayloadLocked(act.eventType, act.senderId, act.payload);
        actionsAtCurrentFrame++;
        consumed++;
    }
    if (consumed > 0) {
        futureActions.erase(futureActions.begin(), futureActions.begin() + consumed);
    }

    // 2. Advance authoritative 60Hz HaxBall physics
    world.step(1.0);
    totalActionsProcessed += actionsAtCurrentFrame;
    actionsAtCurrentFrame = 0;
    currentFrame++;
    world.currentTick = currentFrame;

    // 3. Custom server-side tick hook (future 2.5D Real Soccer physics plugs right in here!)
    if (onTick) {
        onTick(world, currentFrame);
    }

    // 4. Broadcast FrameSync every 7 ticks (exact HaxBall host cadence)
    if (currentFrame - lastFrameSyncSent >= 7) {
        broadcastFrameSyncLocked();
    }
}

void HaxballServer::runBlocking() {
    using clock = std::chrono::steady_clock;
    constexpr double kTickSec = 1.0 / 60.0;
    auto nextTick = clock::now();

    while (running.load()) {
        auto now = clock::now();
        {
            std::lock_guard<std::recursive_mutex> lock(serverMutex);
            int targetFrame = static_cast<int>(getHostFrameFloatLocked());
            int catchup = 0;
            while (static_cast<int>(currentFrame) < targetFrame && catchup < 6) {
                stepOneTickLocked();
                catchup++;
            }

            // 40s WebSocket keepalive
            if (std::chrono::duration<double>(now - lastKeepAliveTime).count() >= 40.0) {
                sendKeepAliveLocked();
            }

            // Automatic signaling WebSocket reconnect using reconnectToken
            if (wsNeedsReconnect && std::chrono::duration<double>(now - wsClosedAt).count() >= 2.0) {
                wsNeedsReconnect = false;
                std::string url = signalingWsUrl;
                std::string tok = reconnectToken;
                if (!url.empty() && !tok.empty()) {
                    std::cout << "[Signaling] Reconnecting WebSocket for room " << roomId << "..." << std::endl;
                    openSignalingWebSocket(url, tok);
                }
            }

            // RoomInfo update (throttled to every 10s when dirty)
            if (roomInfoDirty && std::chrono::duration<double>(now - lastRoomInfoTime).count() >= 10.0) {
                sendRoomInfoLocked();
            }

            // Ping broadcast every 3s
            if (std::chrono::duration<double>(now - lastPingBroadcastTime).count() >= 3.0) {
                broadcastPingsLocked();
                lastPingBroadcastTime = now;
            }
        }

        nextTick += std::chrono::microseconds(16667);
        auto after = clock::now();
        if (nextTick < after) {
            nextTick = after + std::chrono::microseconds(16667);
        }
        std::this_thread::sleep_until(nextTick);
    }
}

// ============================================================================
// Server-Side Room Control & Scripting Helpers
// ============================================================================

void HaxballServer::sendAnnouncement(const std::string& msg, uint32_t color, uint8_t style, uint8_t sound, std::optional<uint32_t> targetPlayerId) {
    if (onLocalAnnouncement) {
        onLocalAnnouncement(msg, color, style, sound);
    }
    BufferWriter pay;
    pay.writeStr(msg);
    pay.writeI32BE(static_cast<int32_t>(color));
    pay.writeU8(style);
    pay.writeU8(sound);

    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    if (targetPlayerId.has_value()) {
        auto it = peersByPlayerId.find(*targetPlayerId);
        if (it != peersByPlayerId.end() && it->second && it->second->authenticated) {
            // Immediate targeted action (packet type 6 on c1)
            BufferWriter pkt;
            pkt.writeU8(6);
            pkt.writeU8(0); // eventType = 0 (SendAnnouncement)
            pkt.writeBytes(pay.buf.data(), pay.buf.size());
            sendRawToPeer(it->second, 0, pkt.buf);
        }
        return;
    }
    emitServerActionLocked(0, pay.buf, 0, 0, false);
}

void HaxballServer::setStadium(std::shared_ptr<Stadium> st) {
    if (!st) return;
    BufferWriter rawSt;
    st->serialize(rawSt);
    auto comp = raw_deflate(rawSt.buf.data(), rawSt.buf.size());

    BufferWriter pay;
    pay.writeVarInt(static_cast<uint32_t>(comp.size()));
    pay.writeBytes(comp.data(), comp.size());

    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(11, pay.buf, 0, 0, false);
}

void HaxballServer::setPlayerAdmin(uint32_t playerId, bool isAdmin) {
    BufferWriter pay;
    pay.writeI32BE(static_cast<int32_t>(playerId));
    pay.writeU8(isAdmin ? 1 : 0);
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(14, pay.buf, 0, 0, false);
}

void HaxballServer::setPlayerTeam(uint32_t playerId, int team) {
    BufferWriter pay;
    pay.writeI32BE(static_cast<int32_t>(playerId));
    pay.writeI8(static_cast<int8_t>(std::clamp(team, 0, 2)));
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(12, pay.buf, 0, 0, false);
}

void HaxballServer::setHeadlessAvatar(uint32_t playerId, const std::optional<std::string>& avatar) {
    BufferWriter pay;
    pay.writeOptionalStr(avatar);
    pay.writeI32BE(static_cast<int32_t>(playerId));
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(22, pay.buf, 0, 0, false);
}

void HaxballServer::setDiscProperties(int32_t id, bool isPlayer, const std::optional<float> fProps[10], const std::optional<int32_t> iProps[3]) {
    uint16_t mask = 0;
    for (int i = 0; i < 10; ++i) if (fProps[i].has_value()) mask |= static_cast<uint16_t>(1u << i);
    for (int i = 0; i < 3; ++i) if (iProps[i].has_value()) mask |= static_cast<uint16_t>(1u << (10 + i));

    BufferWriter pay;
    pay.writeI32BE(id);
    pay.writeU8(isPlayer ? 1 : 0);
    pay.writeU16BE(mask);
    for (int i = 0; i < 10; ++i) if (fProps[i].has_value()) pay.writeF32BE(*fProps[i]);
    for (int i = 0; i < 3; ++i) if (iProps[i].has_value()) pay.writeI32BE(*iProps[i]);

    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(23, pay.buf, 0, 0, false);
}

namespace {
void serializeDiscPropUpdatePayload(BufferWriter& pay, int32_t id, bool isPlayer, const DiscPropUpdate& props) {
    const std::optional<float>* fp[10] = {
        &props.x, &props.y, &props.xspeed, &props.yspeed, &props.xgravity,
        &props.ygravity, &props.radius, &props.bCoef, &props.invMass, &props.damping
    };
    const std::optional<int32_t>* ip[3] = {
        &props.color, &props.cMask, &props.cGroup
    };
    uint16_t mask = 0;
    for (int i = 0; i < 10; ++i) if (fp[i]->has_value()) mask |= static_cast<uint16_t>(1u << i);
    for (int i = 0; i < 3; ++i) if (ip[i]->has_value()) mask |= static_cast<uint16_t>(1u << (10 + i));

    pay.writeI32BE(id);
    pay.writeU8(isPlayer ? 1 : 0);
    pay.writeU16BE(mask);
    for (int i = 0; i < 10; ++i) if (fp[i]->has_value()) pay.writeF32BE(**fp[i]);
    for (int i = 0; i < 3; ++i) if (ip[i]->has_value()) pay.writeI32BE(**ip[i]);
}
} // namespace

void HaxballServer::setDiscProperties(int32_t id, bool isPlayer, const DiscPropUpdate& props) {
    if (props.empty()) return;
    BufferWriter pay;
    serializeDiscPropUpdatePayload(pay, id, isPlayer, props);
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(23, pay.buf, 0, 0, false);
}

void HaxballServer::sendDiscPropertiesToPlayer(uint32_t targetPlayerId, int32_t discId, bool isPlayer, const DiscPropUpdate& props) {
    if (props.empty()) return;
    if (onLocalTargetedDiscUpdate) {
        onLocalTargetedDiscUpdate(targetPlayerId, discId, isPlayer, props);
    }
    BufferWriter pay;
    serializeDiscPropUpdatePayload(pay, discId, isPlayer, props);

    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    auto it = peersByPlayerId.find(targetPlayerId);
    if (it == peersByPlayerId.end() || !it->second || !it->second->authenticated) return;

    BufferWriter pkt;
    pkt.writeU8(6);  // ImmediateAction
    pkt.writeU8(23); // SetDiscProperties
    pkt.writeBytes(pay.buf.data(), pay.buf.size());
    sendRawToPeer(it->second, 0, pkt.buf);
}

void HaxballServer::sendHeadlessAvatarToPlayer(uint32_t targetPlayerId, uint32_t avatarPlayerId, const std::optional<std::string>& avatar) {
    BufferWriter pay;
    pay.writeOptionalStr(avatar);
    pay.writeI32BE(static_cast<int32_t>(avatarPlayerId));

    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    auto it = peersByPlayerId.find(targetPlayerId);
    if (it == peersByPlayerId.end() || !it->second || !it->second->authenticated) return;

    BufferWriter pkt;
    pkt.writeU8(6);  // ImmediateAction
    pkt.writeU8(22); // SetHeadlessAvatar
    pkt.writeBytes(pay.buf.data(), pay.buf.size());
    sendRawToPeer(it->second, 0, pkt.buf);
}

void HaxballServer::setScoreLimit(int limit) {
    BufferWriter pay;
    pay.writeI32BE(0);
    pay.writeI32BE(std::clamp(limit, 0, 99));
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(10, pay.buf, 0, 0, false);
}

void HaxballServer::setTimeLimit(int minutes) {
    BufferWriter pay;
    pay.writeI32BE(1);
    pay.writeI32BE(std::clamp(minutes, 0, 99));
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(10, pay.buf, 0, 0, false);
}

void HaxballServer::setTeamsLock(bool locked) {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(13, {static_cast<uint8_t>(locked ? 1 : 0)}, 0, 0, false);
}

void HaxballServer::startGame() {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(7, {}, 0, 0, false);
}

void HaxballServer::stopGame() {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(8, {}, 0, 0, false);
}

void HaxballServer::pauseGame(bool pause) {
    std::lock_guard<std::recursive_mutex> lock(serverMutex);
    emitServerActionLocked(9, {static_cast<uint8_t>(pause ? 1 : 0)}, 0, 0, false);
}

} // namespace haxball
