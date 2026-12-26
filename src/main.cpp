#include "app.hpp"
#include <iostream>
#include <string>

int main(int argc, char* argv[]) {
    std::cout << "========================================" << std::endl;
    std::cout << " Starting Haxball C++ Client            " << std::endl;
    std::cout << " Zero JavaScript - 100% Native WebRTC   " << std::endl;
    std::cout << "========================================" << std::endl;

    std::string autoRoom;
    bool autoSandbox = false;
    bool autoLocal25D = false;
    bool autoBot5v5 = false;
    bool autoWatch5v5 = false;
    std::string autoWatchDrill;
    bool testMode = false;
    bool verbose = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--sandbox" || arg == "-s") {
            autoSandbox = true;
        } else if (arg == "--local-25d" || arg == "--25d") {
            autoLocal25D = true;
        } else if (arg == "--5v5") {
            autoBot5v5 = true;
        } else if (arg == "--watch") {
            autoWatch5v5 = true;
        } else if (arg == "--watch-drill" && i + 1 < argc) {
            autoWatchDrill = argv[++i];
        } else if (arg == "--test" || arg == "-t") {
            testMode = true;
        } else if (arg == "--verbose" || arg == "-v") {
            verbose = true;
        } else if (arg == "--room" || arg == "-r") {
            if (i + 1 < argc) autoRoom = argv[++i];
        } else if (arg.rfind("-", 0) != 0) {
            autoRoom = arg;
        }
    }

    if (verbose) {
        std::cout << "[Info] Verbose WebRTC connection telemetry enabled." << std::endl;
    }

    haxball::App app;
    if (!app.init(autoRoom, autoSandbox, testMode, verbose, autoLocal25D, autoBot5v5, autoWatch5v5, autoWatchDrill)) {
        std::cerr << "Failed to initialize application." << std::endl;
        return 1;
    }

    app.run();
    return 0;
}
