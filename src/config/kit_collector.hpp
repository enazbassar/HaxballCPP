#pragma once

#include "../physics/world.hpp"
#include "../net/haxball_client.hpp"
#include <nlohmann/json.hpp>

#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace haxball {

struct SavedKit {
    std::string name;
    std::string category; // "CLUBS" or "COUNTRIES"
    uint8_t angle = 0;
    uint32_t textColor = 0xFFFFFF;
    std::vector<int32_t> colors;
};

class KitCollector {
public:
    KitCollector() {
        initCatalog();
        loadFromFile();
    }

    bool isRunning() const { return active; }
    int totalCount() const { return static_cast<int>(catalog.size()); }
    int savedCount() const { return static_cast<int>(savedKits.size()); }
    const std::string& currentKitName() const { return currentName; }
    const std::string& statusText() const { return status; }

    std::vector<SavedKit> getSavedKitsOrdered() const {
        std::vector<SavedKit> out;
        out.reserve(savedKits.size());
        for (const auto& entry : catalog) {
            auto it = savedKits.find(entry.first);
            if (it != savedKits.end()) out.push_back(it->second);
        }
        return out;
    }

    void start() {
        loadFromFile();
        active = true;
        currentIdx = 0;
        waitingForCapture = false;
        timer = 0.0;
        advanceToNextUnsaved();
        if (!active) {
            status = "All " + std::to_string(catalog.size()) + " kits already saved in kits_db.json!";
        } else {
            status = "Starting kit collection (" + std::to_string(savedKits.size()) + "/" + std::to_string(catalog.size()) + ")...";
        }
    }

    void stop() {
        active = false;
        waitingForCapture = false;
        currentName.clear();
        status = "Stopped (" + std::to_string(savedKits.size()) + "/" + std::to_string(catalog.size()) + " saved)";
    }

    void update(double dt, HaxballClient& client, const World* world) {
        if (!active || !world) return;

        uint32_t myId = client.getPlayerId();
        const Player* me = world->getPlayer(myId);
        if (!me || (me->team != 1 && me->team != 2)) {
            status = "Join Red or Blue as captain to collect kits!";
            return;
        }
        int myTeam = me->team;

        timer += dt;
        if (!waitingForCapture) {
            // Send next !kits <NAME> command (1.6s spacing to stay safely under chat rate limits)
            if (timer >= 0.85) {
                if (currentIdx >= catalog.size()) {
                    stop();
                    status = "Done! Saved " + std::to_string(savedKits.size()) + " kits to kits_db.json";
                    return;
                }
                const auto& entry = catalog[currentIdx];
                currentName = entry.first;
                prevColors = world->teamColors[myTeam];
                client.sendChat("!kits " + currentName);
                waitingForCapture = true;
                timer = 0.0;
                status = "Requesting " + currentName + " (" + std::to_string(savedKits.size()) + "/" + std::to_string(catalog.size()) + ")";
            }
        } else {
            // Capture as soon as teamColors updates (after 0.25s) OR after 0.90s fallback
            const auto& cur = world->teamColors[myTeam];
            bool changed = (cur.angle != prevColors.angle ||
                            cur.textColor != prevColors.textColor ||
                            cur.colors != prevColors.colors);
            if ((changed && timer >= 0.25) || timer >= 0.95) {
                const auto& entry = catalog[currentIdx];
                SavedKit sk;
                sk.name = entry.first;
                sk.category = entry.second;
                sk.angle = cur.angle;
                sk.textColor = cur.textColor;
                sk.colors = cur.colors;
                savedKits[sk.name] = sk;
                saveToFile();

                waitingForCapture = false;
                timer = 0.0;
                currentIdx++;
                advanceToNextUnsaved();
                if (!active) {
                    status = "Done! Saved " + std::to_string(savedKits.size()) + " kits to kits_db.json";
                }
            }
        }
    }

    void loadFromFile(const std::string& path = "kits_db.json") {
        std::ifstream ifs(path);
        if (!ifs.is_open()) return;
        try {
            nlohmann::json j;
            ifs >> j;
            if (j.contains("kits") && j["kits"].is_array()) {
                for (const auto& kj : j["kits"]) {
                    SavedKit sk;
                    sk.name = kj.value("name", "");
                    sk.category = kj.value("category", "CLUBS");
                    sk.angle = static_cast<uint8_t>(kj.value("angle", 0));
                    sk.textColor = kj.value("textColor", 0xFFFFFFu);
                    if (kj.contains("colors") && kj["colors"].is_array()) {
                        for (const auto& c : kj["colors"]) sk.colors.push_back(c.get<int32_t>());
                    }
                    if (!sk.name.empty()) savedKits[sk.name] = std::move(sk);
                }
            }
        } catch (...) {}
    }

    void saveToFile(const std::string& path = "kits_db.json") const {
        nlohmann::json j;
        j["kits"] = nlohmann::json::array();
        for (const auto& entry : catalog) {
            auto it = savedKits.find(entry.first);
            if (it == savedKits.end()) continue;
            const auto& sk = it->second;
            nlohmann::json kj;
            kj["name"] = sk.name;
            kj["category"] = sk.category;
            kj["angle"] = sk.angle;
            kj["textColor"] = sk.textColor;
            kj["colors"] = sk.colors;
            j["kits"].push_back(kj);
        }
        std::ofstream ofs(path, std::ios::trunc);
        if (ofs.is_open()) {
            ofs << j.dump(2) << "\n";
        }
    }

private:
    void advanceToNextUnsaved() {
        while (currentIdx < catalog.size() && savedKits.count(catalog[currentIdx].first)) {
            currentIdx++;
        }
        if (currentIdx >= catalog.size()) {
            active = false;
            currentName.clear();
        }
    }

    void initCatalog() {
        static const char* kClubs[] = {
            "REALMADRID", "MANCITY", "BAYERN", "LIVERPOOL", "PSG", "CHELSEA", "DORTMUND",
            "INTER", "BARCELONA", "LEVERKUSEN", "MANUNITED", "ATLETICO", "BENFICA", "ARSENAL",
            "ACMILAN", "JUVENTUS", "TOTTENHAM", "ANDERLECHT", "VILLARREAL", "CELTIC",
            "ASTONVILLA", "RANGERS", "SHAKHTAR", "DYNAMOKYIV", "SPORTING", "CLUBAMERICA",
            "EINTRACHT", "NICE", "MONACO", "BOCAJUNIORS", "RIVERPLATE", "INTERMIAMI",
            "STPAULI", "FLAMENGO", "VENEZIA", "NEWCASTLE", "SEVILLA", "REALSOCIEDAD",
            "BETIS", "WESTHAM", "ATHLETIC", "NAPOLI", "ROMA", "LAZIO", "MONCHENGLADBACH",
            "MARSEILLE", "LYON", "BRUGGE", "REDSTAR", "PARTIZAN", "ALLSTARS", "LAMASIA"
        };
        static const char* kCountries[] = {
            "FRANCE", "GERMANY", "SPAIN", "ENGLAND", "SERBIA", "SCOTLAND", "EGYPT",
            "MOROCCO", "ALGERIA", "POLAND", "PORTUGAL", "ITALY", "ROMANIA", "HOLLAND",
            "BELGIUM", "TURKEY", "TUNISIA", "WALES", "BRAZIL", "ARGENTINA", "URUGUAY",
            "COLOMBIA", "NIGERIA", "CANADA", "GHANA", "MEXICO", "CAMEROON", "USA",
            "SAUDI", "SENEGAL", "UKRAINE", "PALESTINE", "CHILE"
        };
        for (const char* c : kClubs) catalog.emplace_back(c, "CLUBS");
        for (const char* c : kCountries) catalog.emplace_back(c, "COUNTRIES");
    }

    std::vector<std::pair<std::string, std::string>> catalog;
    std::unordered_map<std::string, SavedKit> savedKits;
    bool active = false;
    bool waitingForCapture = false;
    size_t currentIdx = 0;
    double timer = 0.0;
    std::string currentName;
    std::string status = "Idle";
    TeamColors prevColors;
};

} // namespace haxball
