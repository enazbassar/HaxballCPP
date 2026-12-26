#include "replay_analyzer.hpp"
#include "../net/buffer.hpp"
#include "../net/compression.hpp"

#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace haxball {

namespace {

std::string formatTime(uint32_t tick) {
    int totalSec = static_cast<int>(tick / 60u);
    int mm = totalSec / 60;
    int ss = totalSec % 60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", mm, ss);
    return buf;
}

void skipReplayActionPayload(uint8_t type, BufferReader& r) {
    switch (type) {
        case 0: (void)r.readStr(); (void)r.readI32BE(); (void)r.readU8(); (void)r.readU8(); break;
        case 1: (void)r.readU8(); break;
        case 2: { size_t n = r.readVarInt(); (void)r.readBytes(n); break; }
        case 3: (void)r.readU32BE(); break;
        case 4: (void)r.readStr(); break;
        case 5: (void)r.readI32BE(); (void)r.readOptStr(); (void)r.readOptStr(); (void)r.readOptStr(); break;
        case 6: (void)r.readI32BE(); (void)r.readOptStr(); (void)r.readU8(); break;
        case 7: break;
        case 8: break;
        case 9: (void)r.readU8(); break;
        case 10: (void)r.readI32BE(); (void)r.readI32BE(); break;
        case 11: { uint16_t cl = r.readU16BE(); (void)r.readBytes(cl); break; }
        case 12: (void)r.readI32BE(); (void)r.readI8(); break;
        case 13: (void)r.readU8(); break;
        case 14: (void)r.readI32BE(); (void)r.readU8(); break;
        case 15: break;
        case 16: (void)r.readU8(); break;
        case 17: { uint32_t n = r.readVarInt(); for (uint32_t i = 0; i < n; ++i) (void)r.readVarInt(); break; }
        case 18: (void)r.readOptStr(); break;
        case 19: { (void)r.readI8(); TeamColors tc; tc.deserialize(r); break; }
        case 20: { (void)r.readU8(); uint8_t n = r.readU8(); for (int i = 0; i < n; ++i) (void)r.readI32BE(); break; }
        case 21: (void)r.readI32BE(); (void)r.readI32BE(); (void)r.readI32BE(); break;
        case 22: (void)r.readOptStr(); (void)r.readI32BE(); break;
        case 23: {
            (void)r.readI32BE(); (void)r.readU8(); uint16_t fl = r.readU16BE();
            for (int i = 0; i < 10; ++i) if (fl & (1 << i)) (void)r.readF32BE();
            for (int i = 0; i < 3; ++i) if (fl & (1 << (10 + i))) (void)r.readI32BE();
            break;
        }
        case 24: (void)r.readU32BE(); (void)r.readStr(); break;
        case 25: { uint32_t n = r.readU32BE(); (void)r.readBytes(n); break; }
        case 26: (void)r.readI32BE(); (void)r.readStr(); break;
        default: throw std::runtime_error("unknown action type");
    }
}

} // namespace

void ReplayAnalyzer::refreshFileList() {
    replayFiles.clear();
    auto scanDir = [&](const fs::path& dir) {
        std::error_code ec;
        if (!fs::exists(dir, ec)) return;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == ".hbr2") {
                replayFiles.push_back(entry.path().string());
            }
        }
    };
    scanDir(".");
    scanDir("replays");
    std::sort(replayFiles.begin(), replayFiles.end());
}

void ReplayAnalyzer::unload() {
    loaded = false;
    loadedPath.clear();
    inflatedData.clear();
    events.clear();
    goals.clear();
    world.reset();
    totalTicks = 0;
    currentTick = 0;
    nextEventIdx = 0;
    playing = false;
}

bool ReplayAnalyzer::loadReplay(const std::string& path) {
    unload();
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        statusMsg = "Failed to open: " + path;
        return false;
    }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(ifs)), {});
    if (raw.size() < 16 || raw[0] != 'H' || raw[1] != 'B' || raw[2] != 'R' || raw[3] != '2') {
        statusMsg = "Invalid HBR2 file: " + path;
        return false;
    }
    totalTicks = (static_cast<uint32_t>(raw[8]) << 24) |
                 (static_cast<uint32_t>(raw[9]) << 16) |
                 (static_cast<uint32_t>(raw[10]) << 8) |
                 static_cast<uint32_t>(raw[11]);

    try {
        inflatedData = raw_inflate(raw.data() + 12, raw.size() - 12);
        BufferReader r(inflatedData.data(), inflatedData.size());
        uint16_t msgCount = r.readU16BE();
        for (uint16_t i = 0; i < msgCount; ++i) {
            (void)r.readVarInt();
            (void)r.readU8();
        }
        worldStartOffset = inflatedData.size() - r.remaining();

        world = std::make_shared<World>();
        world->deserialize(r);

        // Index all events in a single fast pass
        uint32_t curF = 0;
        while (r.hasRemaining() && curF <= totalTicks) {
            uint32_t delta = r.readVarInt();
            curF += delta;
            if (!r.hasRemaining()) break;
            ReplayEvent ev{};
            ev.tick = curF;
            ev.sender = r.readU16BE();
            ev.type = r.readU8();
            ev.byteOffset = inflatedData.size() - r.remaining();
            skipReplayActionPayload(ev.type, r);
            events.push_back(ev);
        }
    } catch (const std::exception& e) {
        statusMsg = std::string("Parse note: ") + e.what();
    }

    if (!world) {
        statusMsg = "Failed to deserialize world.";
        return false;
    }

    loaded = true;
    loadedPath = path;
    currentTick = 0;
    nextEventIdx = 0;
    clipInTick = 0;
    clipOutTick = std::min<uint32_t>(totalTicks, 600u);
    playing = true;
    tickAccum = 0.0f;
    statusMsg = "Loaded " + fs::path(path).filename().string() + " (" + formatTime(totalTicks) + ")";
    return true;
}

void ReplayAnalyzer::applyActionAt(const ReplayEvent& ev) {
    if (!world || ev.byteOffset > inflatedData.size()) return;
    BufferReader r(inflatedData.data() + ev.byteOffset, inflatedData.size() - ev.byteOffset);
    World& w = *world;
    switch (ev.type) {
        case 3: w.setPlayerInput(ev.sender, r.readU32BE()); break;
        case 5: {
            int32_t pid = r.readI32BE();
            auto nm = r.readOptStr(); auto fl = r.readOptStr(); auto av = r.readOptStr();
            w.addPlayer((uint32_t)pid, nm.value_or("P"), fl.value_or(""), av.value_or(""));
            break;
        }
        case 6: {
            int32_t pid = r.readI32BE(); (void)r.readOptStr(); (void)r.readU8();
            w.removePlayer((uint32_t)pid);
            break;
        }
        case 7: w.startGame(); break;
        case 8: w.stopGame(); break;
        case 9: w.pauseResumeGame(r.readU8() != 0); break;
        case 10: { int32_t wh = r.readI32BE(); int32_t v = r.readI32BE(); if (wh == 0) w.scoreLimit = v; else w.timeLimit = v; break; }
        case 11: {
            uint16_t cl = r.readU16BE(); auto comp = r.readBytes(cl);
            auto inf = raw_inflate(comp.data(), comp.size());
            BufferReader sr(inf.data(), inf.size());
            auto st = Stadium::deserialize(sr);
            if (st) { w.stopGame(); w.stadium = st; }
            break;
        }
        case 12: { int32_t pid = r.readI32BE(); int8_t tm = r.readI8(); w.setPlayerTeam((uint32_t)pid, tm); break; }
        case 13: w.teamsLocked = (r.readU8() != 0); break;
        case 14: { int32_t pid = r.readI32BE(); bool a = r.readU8() != 0; if (auto* p = w.getPlayer(pid)) p->admin = a; break; }
        case 15: w.autoTeams(); break;
        case 19: { int8_t tm = r.readI8(); TeamColors tc; tc.deserialize(r); if (tm == 1 || tm == 2) w.teamColors[tm] = tc; break; }
        case 20: { bool mt = r.readU8() != 0; uint8_t n = r.readU8(); std::vector<int32_t> ids; for (int i = 0; i < n; ++i) ids.push_back(r.readI32BE()); w.reorderPlayers(ids, mt); break; }
        case 21: { int32_t a = r.readI32BE(), b = r.readI32BE(), c = r.readI32BE(); w.setKickRateLimit(a, b, c); break; }
        case 22: { auto av = r.readOptStr(); int32_t pid = r.readI32BE(); if (auto* p = w.getPlayer(pid)) p->headlessAvatar = av; break; }
        case 23: {
            int32_t id = r.readI32BE(); bool isP = r.readU8() != 0; uint16_t fl = r.readU16BE();
            std::optional<float> fp[10]; std::optional<int32_t> ip[3];
            for (int i = 0; i < 10; ++i) if (fl & (1 << i)) fp[i] = r.readF32BE();
            for (int i = 0; i < 3; ++i) if (fl & (1 << (10 + i))) ip[i] = r.readI32BE();
            w.setDiscProperties(id, isP, fp, ip);
            break;
        }
        default: break;
    }
}

void ReplayAnalyzer::stepOneTick() {
    if (!loaded || !world || currentTick >= totalTicks) return;
    while (nextEventIdx < events.size() && events[nextEventIdx].tick <= currentTick) {
        applyActionAt(events[nextEventIdx++]);
    }
    world->step(1.0);
    currentTick++;
}

void ReplayAnalyzer::seekToTick(uint32_t targetTick) {
    if (!loaded || inflatedData.empty()) return;
    targetTick = std::min(targetTick, totalTicks);
    if (targetTick < currentTick) {
        BufferReader r(inflatedData.data() + worldStartOffset, inflatedData.size() - worldStartOffset);
        world = std::make_shared<World>();
        world->deserialize(r);
        currentTick = 0;
        nextEventIdx = 0;
    }
    while (currentTick < targetTick) {
        stepOneTick();
    }
}

void ReplayAnalyzer::update(float dt) {
    if (!loaded || !playing || exporting) return;
    tickAccum += dt * 60.0f * speed;
    int steps = static_cast<int>(tickAccum);
    if (steps > 8) steps = 8;
    tickAccum -= static_cast<float>(steps);
    for (int i = 0; i < steps; ++i) {
        if (currentTick >= totalTicks) {
            playing = false;
            break;
        }
        stepOneTick();
    }
}

void ReplayAnalyzer::startExportMp4(SDL_Renderer* renderer, GameRenderer& gameRenderer, int screenW, int screenH, uint32_t fromTick, uint32_t toTick) {
    if (!loaded || !world || toTick <= fromTick) {
        statusMsg = "Set To > From before exporting.";
        return;
    }
    exporting = true;
    playing = false;

    std::error_code ec;
    fs::create_directories("clips", ec);
    std::string stem = fs::path(loadedPath).stem().string();
    std::string outFile = "clips/" + stem + "_" + std::to_string(fromTick) + "_" + std::to_string(toTick) + ".mp4";

    int wEven = screenW & ~1;
    int hEven = screenH & ~1;
#ifdef _WIN32
    std::string cmd = "ffmpeg -y -f rawvideo -pix_fmt rgb24 -s " +
                      std::to_string(wEven) + "x" + std::to_string(hEven) +
                      " -r 60 -i - -c:v libx264 -preset fast -crf 18 -pix_fmt yuv420p \"" +
                      outFile + "\" >NUL 2>&1";
    FILE* pipe = _popen(cmd.c_str(), "wb");
#else
    std::string cmd = "ffmpeg -y -f rawvideo -pix_fmt rgb24 -s " +
                      std::to_string(wEven) + "x" + std::to_string(hEven) +
                      " -r 60 -i - -c:v libx264 -preset fast -crf 18 -pix_fmt yuv420p \"" +
                      outFile + "\" >/dev/null 2>&1";
    FILE* pipe = popen(cmd.c_str(), "w");
#endif
    if (!pipe) {
        statusMsg = "Failed to launch ffmpeg!";
        exporting = false;
        return;
    }

    seekToTick(fromTick);
    gameRenderer.clearBanner();
    std::vector<uint8_t> rgbBuf(static_cast<size_t>(wEven) * static_cast<size_t>(hEven) * 3u);
    SDL_Rect capRect{0, 0, wEven, hEven};
    uint32_t span = toTick - fromTick;

    for (uint32_t f = 0; f <= span; ++f) {
        SDL_SetRenderDrawColor(renderer, 14, 18, 26, 255);
        SDL_RenderClear(renderer);
        gameRenderer.clearBanner();
        gameRenderer.renderWorld(renderer, *world, 0u, 0, 0, 60, 1.0 / 60.0, true, world.get());
        SDL_RenderReadPixels(renderer, &capRect, SDL_PIXELFORMAT_RGB24, rgbBuf.data(), wEven * 3);
        fwrite(rgbBuf.data(), 1, rgbBuf.size(), pipe);
        exportProgress = static_cast<float>(f) / static_cast<float>(std::max<uint32_t>(1u, span));
        if (currentTick < toTick) stepOneTick();
    }

#ifdef _WIN32
    int rc = _pclose(pipe);
#else
    int rc = pclose(pipe);
#endif
    exporting = false;
    if (rc == 0) {
        lastExportPath = outFile;
        statusMsg = "Exported MP4 -> " + outFile;
    } else {
        statusMsg = "ffmpeg failed (exit=" + std::to_string(rc) + ")";
    }
}

bool ReplayAnalyzer::renderAndDrawUI(SDL_Renderer* renderer, GameRenderer& gameRenderer, int screenW, int screenH) {
    bool backToMenu = false;

    // 1. Render the HaxBall pitch behind the studio UI (suppress stuck goal banner in replay mode)
    if (loaded && world) {
        gameRenderer.clearBanner();
        gameRenderer.renderWorld(renderer, *world, 0u, 0, 0, 60, 1.0 / 60.0, true, world.get());
    } else {
        SDL_SetRenderDrawColor(renderer, 12, 16, 24, 255);
        SDL_RenderClear(renderer);
    }

    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.13f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.22f, 0.34f, 0.54f, 0.80f));

    // 2. Collapsible Replay Picker Sidebar (top-left)
    if (showSidebar) {
        ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(290.0f, std::max(260.0f, screenH - 165.0f)), ImGuiCond_Always);
        if (ImGui::Begin("HBR2 Replay Studio", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse)) {
            if (ImGui::Button("← Menu")) backToMenu = true;
            ImGui::SameLine();
            if (ImGui::Button("Refresh")) refreshFileList();
            ImGui::SameLine();
            if (ImGui::Button("Hide")) showSidebar = false;
            ImGui::Separator();

            if (replayFiles.empty()) {
                ImGui::TextDisabled("No .hbr2 files found in ./ or replays/");
            } else {
                ImGui::BeginChild("##rep_list", ImVec2(0, 0), false);
                for (const auto& fp : replayFiles) {
                    std::string label = fs::path(fp).filename().string();
                    bool sel = (fp == loadedPath);
                    if (ImGui::Selectable(label.c_str(), sel)) {
                        loadReplay(fp);
                    }
                }
                ImGui::EndChild();
            }
        }
        ImGui::End();
    }

    // 3. Bottom Translucent Playback + Clip & MP4 Export Dock
    float dockW = std::min(920.0f, static_cast<float>(screenW) - 28.0f);
    float dockH = 128.0f;
    ImGui::SetNextWindowPos(ImVec2((screenW - dockW) * 0.5f, screenH - dockH - 14.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(dockW, dockH), ImGuiCond_Always);

    if (ImGui::Begin("##ReplayDock", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse)) {
        if (!showSidebar) {
            if (ImGui::Button("Files")) showSidebar = true;
            ImGui::SameLine();
            if (ImGui::Button("← Menu")) backToMenu = true;
            ImGui::SameLine();
        }

        if (ImGui::Button(playing ? "❚❚ Pause" : "▶ Play", ImVec2(82, 0))) {
            if (loaded) playing = !playing;
        }
        ImGui::SameLine();
        if (ImGui::Button("-1s")) { if (loaded) seekToTick(currentTick > 60 ? currentTick - 60 : 0); }
        ImGui::SameLine();
        if (ImGui::Button("+1s")) { if (loaded) seekToTick(std::min(totalTicks, currentTick + 60)); }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(78.0f);
        const char* speeds[] = {"0.25x", "0.5x", "1.0x", "2.0x", "4.0x"};
        const float speedVals[] = {0.25f, 0.5f, 1.0f, 2.0f, 4.0f};
        int curSpIdx = 2;
        for (int i = 0; i < 5; ++i) if (std::abs(speed - speedVals[i]) < 0.05f) curSpIdx = i;
        if (ImGui::Combo("##spd", &curSpIdx, speeds, 5)) speed = speedVals[curSpIdx];

        ImGui::SameLine();
        ImGui::Text("  %s / %s", formatTime(currentTick).c_str(), formatTime(totalTicks).c_str());

        if (!statusMsg.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "  |  %s", statusMsg.c_str());
        }

        // Timeline Scrubber with highlighted [From .. To] clip range bar
        int tInt = static_cast<int>(currentTick);
        int maxT = static_cast<int>(std::max<uint32_t>(1u, totalTicks));
        ImVec2 barPos = ImGui::GetCursorScreenPos();
        float barW = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##timeline", &tInt, 0, maxT, "")) {
            if (loaded) {
                playing = false;
                seekToTick(static_cast<uint32_t>(tInt));
            }
        }
        if (loaded && totalTicks > 0 && clipOutTick > clipInTick) {
            float f0 = static_cast<float>(clipInTick) / static_cast<float>(totalTicks);
            float f1 = static_cast<float>(clipOutTick) / static_cast<float>(totalTicks);
            float bh = ImGui::GetItemRectSize().y;
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(barPos.x + barW * f0, barPos.y + bh - 5.0f),
                ImVec2(barPos.x + barW * f1, barPos.y + bh),
                IM_COL32(244, 63, 94, 220), 2.0f);
        }

        // Clip From / To + Export Clip / Export Full
        int inSec = static_cast<int>(clipInTick / 60u);
        int outSec = static_cast<int>(clipOutTick / 60u);
        int maxSec = static_cast<int>(totalTicks / 60u);
        if (ImGui::Button("From [")) {
            clipInTick = currentTick;
            if (clipOutTick <= clipInTick) clipOutTick = std::min(totalTicks, clipInTick + 300u);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::DragInt("##inS", &inSec, 1.0f, 0, maxSec, "%ds")) {
            clipInTick = static_cast<uint32_t>(std::clamp(inSec, 0, maxSec)) * 60u;
            if (clipOutTick <= clipInTick) clipOutTick = std::min(totalTicks, clipInTick + 60u);
        }
        ImGui::SameLine();
        if (ImGui::Button("To ]")) {
            clipOutTick = currentTick;
            if (clipInTick >= clipOutTick) clipInTick = (clipOutTick > 300u) ? (clipOutTick - 300u) : 0u;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::DragInt("##outS", &outSec, 1.0f, 0, maxSec, "%ds")) {
            clipOutTick = static_cast<uint32_t>(std::clamp(outSec, 0, maxSec)) * 60u;
            if (clipInTick >= clipOutTick) clipInTick = (clipOutTick > 60u) ? (clipOutTick - 60u) : 0u;
        }
        ImGui::SameLine();
        uint32_t clipDur = (clipOutTick > clipInTick) ? (clipOutTick - clipInTick) : 0u;
        ImGui::Text(" [%s - %s] (%.0fs)", formatTime(clipInTick).c_str(), formatTime(clipOutTick).c_str(), clipDur / 60.0f);

        ImGui::SameLine(dockW - 252.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.82f, 0.18f, 0.36f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.24f, 0.44f, 1.0f));
        if (ImGui::Button("● Export Clip", ImVec2(114.0f, 0.0f))) {
            startExportMp4(renderer, gameRenderer, screenW, screenH, clipInTick, clipOutTick);
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.45f, 0.82f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.56f, 0.95f, 1.0f));
        if (ImGui::Button("Export Full", ImVec2(114.0f, 0.0f))) {
            startExportMp4(renderer, gameRenderer, screenW, screenH, 0u, totalTicks);
        }
        ImGui::PopStyleColor(2);
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImGui::Render();
    ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
    return backToMenu;
}

} // namespace haxball
