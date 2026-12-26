#pragma once

#include <SDL2/SDL.h>
#include "../physics/world.hpp"
#include "../render/renderer.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace haxball {

struct ReplayEvent {
    uint32_t tick = 0;
    uint16_t sender = 0;
    uint8_t type = 0;
    std::vector<uint8_t> payload; // raw slice? We re-parse from inflated buffer using byte offset!
    size_t byteOffset = 0;
};

struct ReplayGoalMarker {
    uint32_t tick = 0;
    int team = 0;
};

class ReplayAnalyzer {
public:
    void refreshFileList();
    bool loadReplay(const std::string& path);
    void unload();

    void update(float dt);
    void seekToTick(uint32_t targetTick);

    // Renders the replay world + cool ImGui studio dock. Returns true if user clicked "Back to Menu".
    bool renderAndDrawUI(SDL_Renderer* renderer, GameRenderer& gameRenderer, int screenW, int screenH);

    bool isExporting() const { return exporting; }
    bool isLoaded() const { return loaded; }

private:
    void stepOneTick();
    void applyActionAt(const ReplayEvent& ev);
    void startExportMp4(SDL_Renderer* renderer, GameRenderer& gameRenderer, int screenW, int screenH, uint32_t fromTick, uint32_t toTick);

    std::vector<std::string> replayFiles;
    std::string loadedPath;
    std::string statusMsg;
    bool loaded = false;

    std::vector<uint8_t> inflatedData;
    size_t worldStartOffset = 0;
    uint32_t totalTicks = 0;
    uint32_t currentTick = 0;

    std::vector<ReplayEvent> events;
    size_t nextEventIdx = 0;
    std::vector<ReplayGoalMarker> goals;

    std::shared_ptr<World> world;

    // Playback state
    bool playing = true;
    float speed = 1.0f;
    float tickAccum = 0.0f;
    bool showSidebar = true;

    // Clipping & MP4 export state
    uint32_t clipInTick = 0;
    uint32_t clipOutTick = 300;
    bool exporting = false;
    float exportProgress = 0.0f;
    std::string lastExportPath;
};

} // namespace haxball
