#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <deque>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>

namespace haxball {

class AutoGambleBot {
public:
    enum class State {
        Idle,
        Cooldown,       // Waiting delaySec before sending next !gamble command
        WaitingResult   // Command sent, waiting for server win/loss message
    };

    enum class GameType {
        Roulette,   // !gamble <red|black> <amount> (min 200)
        Spin        // !spin <amount> (min 1000)
    };

    enum class Strategy {
        Optimal,            // Profit-Skim Paroli (1x -> 2x -> 3x break-even shield -> 1.5x profit-lock)
        ReverseMartingale,  // Classic Paroli: multiply bet on win, reset to base on loss or at cap
        Martingale          // Classic Martingale: multiply bet on loss, reset to base on win
    };

    static constexpr int kMinBet = 200;
    static constexpr int kSpinMinBet = 1000;
    static constexpr int kServerMaxBet = 10000;

    // Configuration (defaults tuned from server log backtest)
    bool enabled = false;
    GameType gameType = GameType::Roulette;
    Strategy strategy = Strategy::Optimal;
    int baseBet = kMinBet;          // 200 .. 10000
    int maxBet = kServerMaxBet;     // Server max limit is 10000
    float lossMultiplier = 1.5f;    // 1.5x skim multiplier locks in profit on every 3+ win streak
    std::string color = "auto";     // "auto" (momentum/streak follower), "red", or "black"
    float delaySec = 3.2f;          // Wait between spins (server requires 3s)
    float resultTimeoutSec = 12.0f;
    int takeProfit = 0;             // 0 = disabled, >0 = auto-stop when netProfit >= takeProfit
    int stopLoss = 0;               // 0 = disabled, >0 = auto-stop when netProfit <= -stopLoss

    // Live wheel history for AUTO color selection
    std::deque<std::string> recentWheelColors;
    std::string lastWheelColor = "red";
    int wheelColorStreak = 0;

    // Live runtime state
    State state = State::Idle;
    int64_t currentBet = kMinBet;
    float timerSec = 0.0f;
    int consecutiveTimeouts = 0;

    // Session statistics
    int wins = 0;
    int losses = 0;
    int totalSpins = 0;
    int winStreak = 0;
    int maxWinStreak = 0;
    int lossStreak = 0;
    int maxLossStreak = 0;
    int64_t netProfit = 0;
    int64_t biggestBet = 0;

    // Pending local notice for UI/chat (drained by App)
    std::string pendingNotice;
    uint32_t pendingNoticeColor = 0xFACC15;

    // CSV Logging
    bool loggingEnabled = true;
    std::string logFilePath = "gamble_log.csv";
    int loggedSpins = 0;

    static std::string toLower(const std::string& s) {
        std::string out = s;
        for (char& c : out) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return out;
    }

    static std::string toUpper(const std::string& s) {
        std::string out = s;
        for (char& c : out) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        return out;
    }

    static int64_t parseFirstIntAfter(const std::string& s, size_t startPos) {
        if (startPos >= s.size()) return -1;
        size_t i = startPos;
        while (i < s.size() && !std::isdigit(static_cast<unsigned char>(s[i]))) {
            ++i;
        }
        if (i >= s.size()) return -1;
        int64_t val = 0;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            val = val * 10 + (s[i] - '0');
            if (val > 1000000000000LL) break;
            ++i;
        }
        return val;
    }

    int getMinBet() const {
        return (gameType == GameType::Spin) ? kSpinMinBet : kMinBet;
    }

    int getEffectiveMaxBet() const {
        int minB = getMinBet();
        if (maxBet <= 0) return kServerMaxBet;
        return std::clamp(maxBet, std::max(minB, baseBet), kServerMaxBet);
    }

    const char* getGameName() const {
        return (gameType == GameType::Spin) ? "Spin" : "Roulette";
    }

    void setGameType(GameType g) {
        gameType = g;
        int minB = getMinBet();
        if (baseBet < minB) baseBet = minB;
        if (!enabled || (state != State::WaitingResult && lossStreak == 0 && winStreak == 0)) {
            currentBet = baseBet;
        }
    }

    const char* getStrategyName() const {
        switch (strategy) {
            case Strategy::Optimal:           return "Optimal";
            case Strategy::ReverseMartingale: return "Reverse";
            case Strategy::Martingale:        return "Martingale";
        }
        return "Optimal";
    }

    void setStrategy(Strategy s) {
        strategy = s;
    }

    void setBaseBet(int bet) {
        baseBet = std::clamp(bet, getMinBet(), kServerMaxBet);
        if (!enabled || (state != State::WaitingResult && lossStreak == 0 && winStreak == 0)) {
            currentBet = baseBet;
        }
    }

    void setColor(const std::string& c) {
        std::string lc = toLower(c);
        if (lc == "auto" || lc == "a" || lc == "smart") color = "auto";
        else if (lc == "red" || lc == "r") color = "red";
        else if (lc == "black" || lc == "b") color = "black";
    }

    std::string getActiveBetColor() const {
        if (color == "red" || color == "black") return color;
        // AUTO mode: ride active streaks (>=2 in a row), otherwise pick hot color in last 11 spins
        if (wheelColorStreak >= 2 && (lastWheelColor == "red" || lastWheelColor == "black")) {
            return lastWheelColor;
        }
        if (recentWheelColors.size() >= 5) {
            int rCnt = 0, bCnt = 0;
            size_t startIdx = recentWheelColors.size() > 11 ? (recentWheelColors.size() - 11) : 0;
            for (size_t i = startIdx; i < recentWheelColors.size(); ++i) {
                if (recentWheelColors[i] == "red") rCnt++;
                else if (recentWheelColors[i] == "black") bCnt++;
            }
            return (rCnt >= bCnt) ? "red" : "black";
        }
        return (lastWheelColor == "black") ? "black" : "red";
    }

    void recordWheelColor(const std::string& landedUpper) {
        std::string lc = toLower(landedUpper);
        if (lc != "red" && lc != "black") return;
        if (lc == lastWheelColor) {
            wheelColorStreak++;
        } else {
            lastWheelColor = lc;
            wheelColorStreak = 1;
        }
        recentWheelColors.push_back(lc);
        if (recentWheelColors.size() > 32) {
            recentWheelColors.pop_front();
        }
    }

    void setDelaySec(float sec) {
        delaySec = std::clamp(sec, 1.0f, 30.0f);
    }

    void setMaxBet(int cap) {
        if (cap <= 0) maxBet = kServerMaxBet;
        else maxBet = std::clamp(cap, kMinBet, kServerMaxBet);
    }

    void setLossMultiplier(float mult) {
        lossMultiplier = std::clamp(mult, 1.0f, 5.0f);
    }

    static std::string formatMult(float m) {
        char buf[24];
        if (std::fabs(m * 10.0f - std::round(m * 10.0f)) < 0.01f) {
            std::snprintf(buf, sizeof(buf), "%.1fx", m);
        } else {
            std::snprintf(buf, sizeof(buf), "%.2fx", m);
        }
        return std::string(buf);
    }

    void resetStats() {
        wins = 0;
        losses = 0;
        totalSpins = 0;
        winStreak = 0;
        maxWinStreak = 0;
        lossStreak = 0;
        maxLossStreak = 0;
        netProfit = 0;
        biggestBet = 0;
        currentBet = baseBet;
        consecutiveTimeouts = 0;
    }

    void start() {
        baseBet = std::clamp(baseBet, getMinBet(), kServerMaxBet);
        currentBet = baseBet;
        winStreak = 0;
        lossStreak = 0;
        consecutiveTimeouts = 0;
        enabled = true;
        state = State::Cooldown;
        timerSec = 0.15f; // Fire first spin almost immediately
        if (gameType == GameType::Spin) {
            setNotice(
                std::string("🎰 Auto-Spin ON (") + getStrategyName() + ") | Base: " + std::to_string(baseBet) +
                " | Mult: " + formatMult(lossMultiplier) +
                " | Max: " + std::to_string(getEffectiveMaxBet()) +
                " | Delay: " + formatFloat1(delaySec) + "s",
                0x34D399
            );
        } else {
            setNotice(
                std::string("🎰 Auto-Gamble ON (") + getStrategyName() + ") | Base: " + std::to_string(baseBet) +
                " | Mult: " + formatMult(lossMultiplier) +
                " | Max: " + std::to_string(getEffectiveMaxBet()) +
                " | Color: " + toUpper(color) +
                " | Delay: " + formatFloat1(delaySec) + "s",
                0x34D399
            );
        }
    }

    void stop(const std::string& reason = "") {
        bool wasEnabled = enabled;
        enabled = false;
        state = State::Idle;
        timerSec = 0.0f;
        consecutiveTimeouts = 0;
        if (wasEnabled) {
            std::string msg = reason.empty()
                ? ("🎰 Auto-Gamble OFF | " + formatSummary())
                : ("🎰 Auto-Gamble STOPPED (" + reason + ") | " + formatSummary());
            setNotice(msg, reason.empty() ? 0x94A3B8 : 0xF87171);
        }
    }

    void toggle() {
        if (enabled) stop();
        else start();
    }

    std::string buildCommand() const {
        if (gameType == GameType::Spin) {
            return "!spin " + std::to_string(currentBet);
        }
        return "!gamble " + getActiveBetColor() + " " + std::to_string(currentBet);
    }

    std::string formatSummary() const {
        std::ostringstream oss;
        oss << "W:" << wins << " L:" << losses
            << " | Net: " << (netProfit >= 0 ? "+" : "") << netProfit
            << " | Next: " << currentBet;
        if (maxLossStreak > 0) {
            oss << " | MaxStreak: " << maxLossStreak << "L";
        }
        return oss.str();
    }

    static std::string formatFloat1(float v) {
        char buf[24];
        std::snprintf(buf, sizeof(buf), "%.1f", v);
        return std::string(buf);
    }

    // Called every update tick with dt (seconds).
    // Returns non-empty chat message to send when it's time to bet.
    std::string update(float dt) {
        if (!enabled) return "";

        if (state == State::Cooldown) {
            timerSec -= dt;
            if (timerSec <= 0.0f) {
                int effMax = getEffectiveMaxBet();
                currentBet = std::clamp<int64_t>(currentBet, getMinBet(), effMax);
                state = State::WaitingResult;
                timerSec = resultTimeoutSec;
                if (currentBet > biggestBet) biggestBet = currentBet;
                return buildCommand();
            }
        } else if (state == State::WaitingResult) {
            timerSec -= dt;
            if (timerSec <= 0.0f) {
                consecutiveTimeouts++;
                if (consecutiveTimeouts >= 3) {
                    stop("no server response");
                    return "";
                }
                // Retry same bet without doubling
                state = State::Cooldown;
                timerSec = std::max(delaySec, 3.0f);
                setNotice("🎰 No spin result yet — retrying " + std::to_string(currentBet) + " in " + formatFloat1(timerSec) + "s...", 0xFACC15);
            }
        }
        return "";
    }

    static std::string parseLandedColor(const std::string& lowText) {
        const std::string key = "wheel stops on ";
        size_t pos = lowText.find(key);
        if (pos == std::string::npos) return "UNKNOWN";
        pos += key.size();
        while (pos < lowText.size() && !std::isalpha(static_cast<unsigned char>(lowText[pos]))) {
            ++pos;
        }
        std::string col;
        while (pos < lowText.size() && std::isalpha(static_cast<unsigned char>(lowText[pos]))) {
            col.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(lowText[pos]))));
            ++pos;
        }
        return col.empty() ? "UNKNOWN" : col;
    }

    static std::string csvEscape(const std::string& s) {
        std::string out = "\"";
        for (char c : s) {
            if (c == '\r' || c == '\n') out.push_back(' ');
            else if (c == '"') out += "\"\"";
            else out.push_back(c);
        }
        out.push_back('"');
        return out;
    }

    static std::string currentTimestamp() {
        std::time_t now = std::time(nullptr);
        std::tm tmBuf{};
#if defined(_WIN32)
        localtime_s(&tmBuf, &now);
#else
        localtime_r(&now, &tmBuf);
#endif
        std::ostringstream oss;
        oss << std::put_time(&tmBuf, "%Y-%m-%d %H:%M:%S");
        return oss.str();
    }

    void appendCsvLog(
        bool isMe,
        const std::string& landedColor,
        int64_t betAmt,
        const std::string& outcome,
        int64_t delta,
        const std::string& rawMsg
    ) {
        if (!loggingEnabled || logFilePath.empty()) return;

        bool needHeader = false;
        {
            std::ifstream check(logFilePath);
            needHeader = !check.good() || check.peek() == std::ifstream::traits_type::eof();
        }

        std::ofstream out(logFilePath, std::ios::app);
        if (!out.is_open()) return;

        if (needHeader) {
            out << "timestamp,is_me,strategy,base_bet,mult,bet_color,landed_color,bet_amount,outcome,delta,net_profit,win_streak,loss_streak,raw_message\n";
        }
        out << currentTimestamp() << ","
            << (isMe ? 1 : 0) << ","
            << (isMe ? getStrategyName() : "OTHER") << ","
            << (isMe ? baseBet : 0) << ","
            << (isMe ? formatMult(lossMultiplier) : "") << ","
            << (isMe ? (gameType == GameType::Spin ? "SPIN" : toUpper(getActiveBetColor())) : "") << ","
            << landedColor << ","
            << betAmt << ","
            << outcome << ","
            << delta << ","
            << netProfit << ","
            << winStreak << ","
            << lossStreak << ","
            << csvEscape(rawMsg) << "\n";
        loggedSpins++;
    }

    static std::string parseSlotReels(const std::string& text) {
        size_t lb = text.find('[');
        if (lb == std::string::npos) return "";
        size_t rb = text.find(']', lb + 1);
        if (rb == std::string::npos) return "";
        std::string inside = text.substr(lb + 1, rb - lb - 1);
        if (inside.find('|') == std::string::npos) return "";
        // Trim leading/trailing spaces
        size_t a = 0;
        while (a < inside.size() && inside[a] == ' ') ++a;
        size_t b = inside.size();
        while (b > a && inside[b - 1] == ' ') --b;
        return inside.substr(a, b - a);
    }

    static int64_t parseSignedPlusInt(const std::string& text, size_t startPos) {
        size_t plusPos = text.find('+', startPos);
        if (plusPos == std::string::npos) return -1;
        return parseFirstIntAfter(text, plusPos + 1);
    }

    // Apply win/loss/push progression for both Roulette and Spin modes
    void applyRoundOutcome(
        int64_t betPlaced,
        int64_t delta,
        const std::string& outcomeLabel,
        const std::string& landedTag,
        const std::string& rawMsg,
        bool isSandbox
    ) {
        netProfit += delta;
        totalSpins++;
        consecutiveTimeouts = 0;

        bool isWin = (delta > 0);
        bool isLoss = (delta < 0);

        if (isWin) {
            wins++;
            winStreak++;
            if (winStreak > maxWinStreak) maxWinStreak = winStreak;
            lossStreak = 0;
        } else if (isLoss) {
            losses++;
            lossStreak++;
            if (lossStreak > maxLossStreak) maxLossStreak = lossStreak;
            winStreak = 0;
        }

        if (!isSandbox) {
            appendCsvLog(true, landedTag, betPlaced, outcomeLabel, delta, rawMsg);
        }

        if (isWin && takeProfit > 0 && netProfit >= takeProfit) {
            currentBet = baseBet;
            stop("Take-Profit target +" + std::to_string(takeProfit) + " reached!");
            return;
        }
        if (isLoss && stopLoss > 0 && netProfit <= -stopLoss) {
            currentBet = baseBet;
            stop("Stop-Loss limit -" + std::to_string(stopLoss) + " reached");
            return;
        }

        int minB = getMinBet();
        int effMax = getEffectiveMaxBet();
        auto computeScaledBet = [&]() -> int64_t {
            int64_t scaled = static_cast<int64_t>(
                std::llround(static_cast<double>(currentBet) * static_cast<double>(lossMultiplier))
            );
            if (lossMultiplier > 1.0f && scaled <= currentBet) {
                scaled = currentBet + 1;
            }
            return std::max<int64_t>(minB, scaled);
        };

        if (isWin) {
            if (strategy == Strategy::Optimal) {
                if (currentBet >= effMax) {
                    currentBet = baseBet;
                    winStreak = 0;
                    setNotice("🎰 Optimal ladder hit max cap (" + std::to_string(effMax) + ")! Banking win & resetting to " + std::to_string(baseBet), 0x34D399);
                } else if (winStreak == 1) {
                    currentBet = std::min<int64_t>(static_cast<int64_t>(baseBet) * 2, effMax);
                } else if (winStreak == 2) {
                    currentBet = std::min<int64_t>(static_cast<int64_t>(baseBet) * 3, effMax);
                } else {
                    float skimMult = (lossMultiplier > 1.05f) ? lossMultiplier : 1.5f;
                    int64_t nextBet = static_cast<int64_t>(std::llround(static_cast<double>(currentBet) * static_cast<double>(skimMult)));
                    if (nextBet <= currentBet) nextBet = currentBet + 1;
                    currentBet = std::clamp<int64_t>(nextBet, minB, effMax);
                }
            } else if (strategy == Strategy::ReverseMartingale) {
                if (currentBet >= effMax) {
                    currentBet = baseBet;
                    setNotice("🎰 Reverse hit max cap (" + std::to_string(effMax) + ")! Banking win & returning to " + std::to_string(baseBet), 0x34D399);
                } else {
                    currentBet = std::min<int64_t>(computeScaledBet(), effMax);
                }
            } else {
                currentBet = baseBet;
            }
        } else if (isLoss) {
            if (strategy == Strategy::Optimal || strategy == Strategy::ReverseMartingale) {
                currentBet = baseBet;
            } else {
                if (currentBet >= effMax) {
                    currentBet = baseBet;
                    setNotice("🎰 Martingale hit max cap (" + std::to_string(effMax) + ") — returning to " + std::to_string(baseBet), 0xFACC15);
                } else {
                    currentBet = std::min<int64_t>(computeScaledBet(), effMax);
                }
            }
        }
        // Push (delta == 0) keeps currentBet unchanged!

        state = State::Cooldown;
        timerSec = delaySec;
    }

    // Feed incoming server announcements & chat messages here.
    void onServerMessage(const std::string& text, const std::string& myPlayerName, bool isSandbox = false) {
        if (text.empty()) return;

        std::string lowText = toLower(text);
        std::string lowName = toLower(myPlayerName);

        bool mentionsMe = !lowName.empty() && (lowText.find(lowName) != std::string::npos);
        bool isWheelStop = (lowText.find("wheel stops on ") != std::string::npos);
        std::string slotReels = parseSlotReels(text);
        bool isSlotResult = !slotReels.empty();

        // Capture bet color BEFORE updating wheel history so CSV logs the exact color that was bet
        std::string betColorBeforeUpdate = toUpper(getActiveBetColor());

        // Passive logging for other players' spins (or manual spins while bot is OFF)
        if (!isSandbox && isWheelStop && (!enabled || !mentionsMe || gameType != GameType::Roulette)) {
            std::string landed = parseLandedColor(lowText);
            std::string outcome = "OTHER";
            int64_t amt = 0;
            int64_t delta = 0;
            size_t winPos = lowText.find(" wins ");
            size_t lostPos = lowText.find(" lost ");
            if (winPos != std::string::npos) {
                outcome = "WIN";
                int64_t wonAmt = parseFirstIntAfter(text, winPos + 6);
                if (wonAmt > 0) {
                    amt = wonAmt / 2;
                    delta = wonAmt - amt;
                }
            } else if (lostPos != std::string::npos) {
                outcome = "LOSS";
                int64_t lostAmt = parseFirstIntAfter(text, lostPos + 6);
                if (lostAmt > 0) {
                    amt = lostAmt;
                    delta = -lostAmt;
                }
            }
            appendCsvLog(mentionsMe, landed, amt, outcome, delta, text);
        } else if (!isSandbox && isSlotResult && (!enabled || !mentionsMe || gameType != GameType::Spin)) {
            int64_t plusAmt = parseSignedPlusInt(text, text.find(']'));
            std::string outcome = (plusAmt > 0) ? "SPIN_PAY" : "SPIN_LOSS";
            appendCsvLog(mentionsMe, "SPIN:" + slotReels, 0, outcome, plusAmt > 0 ? plusAmt : 0, text);
        }

        if (isWheelStop) {
            recordWheelColor(parseLandedColor(lowText));
        }

        if (!enabled) return;

        if (mentionsMe) {
            size_t namePos = lowText.find(lowName);

            // --- SLOT MACHINE (!spin) MODE ---
            if (gameType == GameType::Spin) {
                // 1. Spin confirmation: "█🎰█ Darth Biji inserted 1000 💵... The reels are spinning! 🌀🌀🌀"
                if (lowText.find("reels are spinning") != std::string::npos ||
                    lowText.find("inserted") != std::string::npos) {
                    if (state == State::WaitingResult) {
                        timerSec = resultTimeoutSec;
                        consecutiveTimeouts = 0;
                    }
                    if (!isSlotResult) return;
                }

                // 2. Slot result: "█🥗█ [ 🍒 | 🍇 | 🍋 ] - Darth Biji got a Fruit Salad! Half back. (+500)"
                if (isSlotResult) {
                    size_t afterBracket = text.find(']');
                    if (afterBracket == std::string::npos) afterBracket = namePos;
                    int64_t betPlaced = currentBet;

                    // Look for (+N) payout
                    int64_t returnedAmt = parseSignedPlusInt(text, afterBracket);
                    if (returnedAmt < 0) {
                        // Check if it mentions "won" / "wins" / "jackpot" with an integer
                        size_t wPos = lowText.find("won", afterBracket);
                        if (wPos == std::string::npos) wPos = lowText.find("wins", afterBracket);
                        if (wPos == std::string::npos) wPos = lowText.find("jackpot", afterBracket);
                        if (wPos != std::string::npos) {
                            int64_t v = parseFirstIntAfter(text, wPos);
                            if (v >= 0) returnedAmt = v;
                        }
                    }

                    int64_t delta = 0;
                    std::string outLabel = "LOSS";
                    if (returnedAmt > 0) {
                        delta = returnedAmt - betPlaced;
                        if (delta > 0) outLabel = "WIN";
                        else if (delta == 0) outLabel = "PUSH";
                        else outLabel = "HALF";
                    } else {
                        delta = -betPlaced;
                        outLabel = "LOSS";
                    }

                    applyRoundOutcome(betPlaced, delta, outLabel, "SPIN:" + slotReels, text, isSandbox);
                    return;
                }
            } else {
                // --- ROULETTE (!gamble) MODE ---
                // 1. Spin confirmation: "🎰Darth Biji gambled 🪙300 on RED... Wheel is spinning! 🔴⚫🔴⚫"
                if (lowText.find("wheel is spinning") != std::string::npos ||
                    lowText.find("gambled") != std::string::npos) {
                    if (state == State::WaitingResult) {
                        timerSec = resultTimeoutSec;
                        consecutiveTimeouts = 0;
                    }
                }

                // 2. Win result: "🎉Wheel stops on RED! Darth Biji wins 🪙600!"
                size_t winPos = lowText.find("wins", namePos + lowName.size());
                if (winPos != std::string::npos) {
                    int64_t betPlaced = currentBet;
                    int64_t wonAmt = parseFirstIntAfter(text, winPos + 4);
                    int64_t profit = (wonAmt > betPlaced) ? (wonAmt - betPlaced) : betPlaced;
                    applyRoundOutcome(betPlaced, profit, "WIN", parseLandedColor(lowText), text, isSandbox);
                    return;
                }

                // 3. Loss result: "😢Wheel stops on BLACK... Darth Biji lost 🪙300!"
                size_t lostPos = lowText.find("lost", namePos + lowName.size());
                if (lostPos != std::string::npos) {
                    int64_t lostAmt = parseFirstIntAfter(text, lostPos + 4);
                    if (lostAmt <= 0) lostAmt = currentBet;
                    applyRoundOutcome(lostAmt, -lostAmt, "LOSS", parseLandedColor(lowText), text, isSandbox);
                    return;
                }
            }
        }

        // 4. Error / cooldown notices while waiting for result
        if (state == State::WaitingResult) {
            bool isInsufficient =
                lowText.find("not enough") != std::string::npos ||
                lowText.find("insufficient") != std::string::npos ||
                lowText.find("don't have enough") != std::string::npos ||
                lowText.find("can't afford") != std::string::npos ||
                lowText.find("cant afford") != std::string::npos ||
                lowText.find("enough coins") != std::string::npos ||
                lowText.find("enough money") != std::string::npos;

            if (isInsufficient) {
                stop("not enough coins for " + std::to_string(currentBet));
                return;
            }

            bool isCooldown =
                (lowText.find("wait") != std::string::npos ||
                 lowText.find("cooldown") != std::string::npos ||
                 lowText.find("slow down") != std::string::npos) &&
                lowText.find("wheel") == std::string::npos &&
                lowText.find("reels") == std::string::npos &&
                lowText.find("gambled") == std::string::npos;

            if (isCooldown) {
                state = State::Cooldown;
                timerSec = std::max(delaySec, 3.2f);
                return;
            }
        }
        (void)betColorBeforeUpdate;
    }

    bool consumeNotice(std::string& outText, uint32_t& outColor) {
        if (pendingNotice.empty()) return false;
        outText = std::move(pendingNotice);
        pendingNotice.clear();
        outColor = pendingNoticeColor;
        return true;
    }

private:
    void setNotice(const std::string& msg, uint32_t col) {
        pendingNotice = msg;
        pendingNoticeColor = col;
    }
};

} // namespace haxball
