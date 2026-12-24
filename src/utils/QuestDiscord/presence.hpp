#pragma once

#include "nlohmann/json.hpp"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <set>
#include <sstream>
#include <vector>

namespace {
    // Discord's Quest RPC service currently renders the registered asset key
    // "quest" as a question-mark placeholder even though that key exists for
    // this application. The same service already accepts HTTPS cover artwork,
    // so address the registered asset by its stable Discord CDN URL instead.
    constexpr const char* kQuestBadgeUrl =
        "https://cdn.discordapp.com/app-assets/1028340906740420711/1502435641714278550.png";
    struct PresenceState {
        std::string phase = "MainMenu";
        nlohmann::json song = nlohmann::json::object();
        nlohmann::json stats = nlohmann::json::object();
        int playerCount = 0;
        int maxPlayerCount = 0;
        std::string lobbyCode;
        std::string partyId;
        std::time_t songStart = 0;
        std::time_t songEnd = 0;
        double songLength = 0;
        double speed = 1;
        std::time_t pauseStart = 0;
    };
    std::string JsonString(const nlohmann::json& object, const char* key) {
        // Presence text fields have a strict string contract. Reject malformed
        // values without operator[] insertion or a throwing conversion.
        if (!object.is_object()) return {};
        const auto value = object.find(key);
        if (value == object.end() || !value->is_string()) return {};
        return value->get_ref<const std::string&>();
    }

    int JsonInt(const nlohmann::json& object, const char* key, int fallback = 0) {
        // Parse and clamp explicitly. std::stoi and json::get conversions throw
        // on malformed/oversized input, which previously relied on a blanket
        // catch inside a frequently called gameplay path.
        if (!object.is_object()) return fallback;
        const auto value = object.find(key);
        if (value == object.end() || value->is_null()) return fallback;
        // nlohmann reports unsigned values as integers too, so test unsigned
        // first to avoid converting a large uint64_t through signed int64_t.
        if (value->is_number_unsigned()) {
            const uint64_t parsed = value->get<uint64_t>();
            return parsed > static_cast<uint64_t>(std::numeric_limits<int>::max())
                ? std::numeric_limits<int>::max()
                : static_cast<int>(parsed);
        }
        if (value->is_number_integer()) {
            const int64_t parsed = value->get<int64_t>();
            return static_cast<int>(std::clamp<int64_t>(
                parsed, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
        }
        if (value->is_number_float()) {
            const double parsed = value->get<double>();
            if (!std::isfinite(parsed)) return fallback;
            return static_cast<int>(std::clamp(
                parsed, static_cast<double>(std::numeric_limits<int>::min()),
                static_cast<double>(std::numeric_limits<int>::max())));
        }
        if (value->is_string()) {
            const auto& text = value->get_ref<const std::string&>();
            int parsed = fallback;
            const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == text.data() + text.size()) return parsed;
        }
        return fallback;
    }

    double JsonDouble(const nlohmann::json& object, const char* key, double fallback = 0.0) {
        // strtod exposes malformed/range failures through return state, avoiding
        // exceptions in the ten-second stat-update path.
        if (!object.is_object()) return fallback;
        const auto value = object.find(key);
        if (value == object.end() || value->is_null()) return fallback;
        if (value->is_number()) {
            const double parsed = value->get<double>();
            return std::isfinite(parsed) ? parsed : fallback;
        }
        if (value->is_string()) {
            const auto& text = value->get_ref<const std::string&>();
            if (text.empty()) return fallback;
            char* end = nullptr;
            errno = 0;
            const double parsed = std::strtod(text.c_str(), &end);
            if (errno == 0 && end == text.c_str() + text.size() && std::isfinite(parsed)) return parsed;
        }
        return fallback;
    }

    std::string Join(const std::vector<std::string>& parts, const std::string& separator) {
        std::ostringstream result;
        bool first = true;
        for (const auto& part : parts) {
            if (part.empty()) continue;
            if (!first) result << separator;
            result << part;
            first = false;
        }
        return result.str();
    }

    std::string JoinMappers(const nlohmann::json& song) {
        if (!song.contains("mappers") || !song["mappers"].is_array()) return {};
        std::set<std::string> unique;
        for (const auto& mapper : song["mappers"]) {
            if (mapper.is_string() && !mapper.get<std::string>().empty()) unique.insert(mapper.get<std::string>());
        }
        return Join(std::vector<std::string>(unique.begin(), unique.end()), ", ");
    }

    std::string SongDetails(const PresenceState& state) {
        std::vector<std::string> songParts;
        if (getConfig().QuestShowSongAuthor.GetValue()) songParts.push_back(JsonString(state.song, "author"));
        if (getConfig().QuestShowSongTitle.GetValue()) songParts.push_back(JsonString(state.song, "title"));
        std::string details = Join(songParts, " - ");
        if (getConfig().QuestShowMappers.GetValue()) {
            const std::string mappers = JoinMappers(state.song);
            if (!mappers.empty()) {
                if (!details.empty()) details += " | ";
                details += "Mapped by " + mappers;
            }
        }
        return details;
    }

    std::string GameplayState(const PresenceState& state) {
        std::vector<std::string> parts;
        const bool multiplayer = state.phase == "MultiplayerPlaying";
        const bool spectating = state.phase == "Spectating";
        if (getConfig().QuestShowStatus.GetValue() && !spectating) parts.emplace_back("Status: Playing");
        if (getConfig().QuestShowStatus.GetValue() && spectating && getConfig().QuestShowMultiplayer.GetValue()) parts.emplace_back("Status: Spectating");
        if (getConfig().QuestShowDifficulty.GetValue()) parts.push_back(JsonString(state.song, "difficulty"));
        if (getConfig().QuestShowStatus.GetValue() && multiplayer && getConfig().QuestShowMultiplayer.GetValue()) parts.emplace_back("Multiplayer");
        if (multiplayer || spectating) return Join(parts, " | ");
        if (getConfig().QuestShowScore.GetValue()) parts.push_back("🎯 " + std::to_string(JsonInt(state.stats, "score")));
        if (getConfig().QuestShowCombo.GetValue()) {
            // Combo is supplied only by the Quest-mode stat sampler. Spell out
            // the label and omit an "x" suffix: Beat Saber uses 1x/2x/4x/8x for
            // its score multiplier, so displaying "8x" here incorrectly makes
            // the successful-cut streak look like that separate value.
            parts.push_back("🔥 Combo: " + std::to_string(JsonInt(state.stats, "combo")));
        }
        if (getConfig().QuestShowMisses.GetValue()) parts.push_back("❌ " + std::to_string(JsonInt(state.stats, "notesMissed")));
        if (getConfig().QuestShowBadCuts.GetValue()) parts.push_back("💥 " + std::to_string(JsonInt(state.stats, "notesBadCut")));
        if (getConfig().QuestShowBombs.GetValue()) parts.push_back("💣 " + std::to_string(JsonInt(state.stats, "bombsHit")));
        return Join(parts, " | ");
    }

    // Keep Discord's text fields within the RPC limit without cutting UTF-8.
    std::string ActivityText(std::string text) {
        constexpr size_t limit = 128;
        if (text.size() > limit) {
            size_t end = limit - 3;
            while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
            text.resize(end);
            text += "...";
        }
        return text;
    }

    nlohmann::json BuildActivity(const PresenceState& state) {
        nlohmann::json activity;
        activity["name"] = "Beat Saber";
        activity["type"] = 0;

        std::string stateText;
        std::string details;
        if (state.phase == "MainMenu") {
            if (getConfig().QuestShowStatus.GetValue()) stateText = "Status: Main Menu";
        } else if (state.phase == "LevelSelect") {
            if (getConfig().QuestShowStatus.GetValue()) stateText = "Status: Level Selection Menu";
        } else if (state.phase == "Playing" || state.phase == "MultiplayerPlaying" || state.phase == "Spectating") {
            stateText = GameplayState(state);
            details = SongDetails(state);
        } else if (state.phase == "Paused") {
            if (getConfig().QuestShowStatus.GetValue()) stateText = "Level Paused";
            details = SongDetails(state);
        } else if (state.phase == "Cleared" || state.phase == "Failed") {
            std::vector<std::string> parts;
            if (getConfig().QuestShowStatus.GetValue()) {
                parts.push_back(state.phase == "Cleared" ? "Status: Cleared" : "Status: Failed");
            }
            if (getConfig().QuestShowDifficulty.GetValue()) parts.push_back(JsonString(state.song, "difficulty"));
            stateText = Join(parts, " | ");
            details = SongDetails(state);
        } else if (state.phase == "Lobby") {
            if (getConfig().QuestShowStatus.GetValue() && getConfig().QuestShowMultiplayer.GetValue()) details = "Status: Multiplayer Lobby";
            if (getConfig().QuestShowMultiplayer.GetValue()) {
                stateText = std::to_string(state.playerCount) + " players waiting...";
            }
        }

        if (!stateText.empty()) activity["state"] = ActivityText(stateText);
        if (!details.empty()) activity["details"] = ActivityText(details);

        const bool timedPhase = state.phase == "Playing" || state.phase == "MultiplayerPlaying" || state.phase == "Spectating";
        if (timedPhase && getConfig().QuestShowTimer.GetValue() && state.songStart > 0 && state.songEnd > state.songStart) {
            activity["timestamps"] = {{"start", state.songStart}, {"end", state.songEnd}};
        }

        nlohmann::json assets;
        const bool coverPhase = state.phase == "Playing" || state.phase == "MultiplayerPlaying" ||
            state.phase == "Spectating" || state.phase == "Paused" || state.phase == "Failed" || state.phase == "Cleared";
        if (coverPhase && getConfig().QuestShowCoverArt.GetValue()) {
            const std::string cover = JsonString(state.song, "coverURL");
            if (!cover.empty() && cover != "null") assets["large_image"] = cover;
        }
        if (getConfig().QuestShowPlatform.GetValue()) {
            assets["small_image"] = kQuestBadgeUrl;
            assets["small_text"] = "Meta Quest";
        }
        if (!assets.empty()) activity["assets"] = assets;

        if (state.phase == "Lobby" && getConfig().QuestShowMultiplayer.GetValue()) {
            const bool hasValidParty = !state.partyId.empty() && state.maxPlayerCount > 0;
            if (hasValidParty) {
                activity["party"] = {
                    {"id", state.partyId},
                    {"size", {state.playerCount, state.maxPlayerCount}}
                };
                // Discord validates join secrets as part of a party. Emitting a
                // secret by itself causes SET_ACTIVITY to be rejected, so keep
                // both fields governed by the same validity condition.
                if (!state.lobbyCode.empty()) {
                    activity["secrets"] = {{"join", "bsrpc://BeatTogether/" + state.lobbyCode}};
                }
            }
        }
        return activity;
    }

    void SyncTimer(PresenceState& state, double current, double speed, std::time_t now) {
        state.speed = speed > 0.01 && speed <= 100 ? speed : state.speed;
        const double elapsed = std::clamp(current, 0.0, state.songLength);
        state.songStart = now - std::llround(elapsed / state.speed);
        state.songEnd = now + std::llround((state.songLength - elapsed) / state.speed);
    }

    void StartSong(PresenceState& state, const nlohmann::json& event, const std::string& phase, std::time_t now) {
        state.phase = phase;
        state.song = event;
        state.stats = nlohmann::json::object();
        state.songLength = std::clamp(JsonDouble(event, "duration"), 0.0, 86400.0);
        state.speed = 1;
        SyncTimer(state, JsonDouble(event, "offset"), JsonDouble(event, "speed", 1), now);
        state.pauseStart = 0;
    }

    bool ApplyEvent(PresenceState& state, const nlohmann::json& event, std::time_t now) {
        const auto type = JsonString(event, "type");
        const bool multiplayer = state.phase == "MultiplayerPlaying" || state.phase == "Spectating";
        if (type == "MainMenuInitialized" || type == "LobbyLocalPlayerOnDisconnect") {
            state = PresenceState{};
        } else if (type == "LevelCollectionActivated" || type == "LevelSelectionMenuInitialized") {
            // Beat Saber may reactivate the list behind the results screen.
            // Continue and quitting from pause explicitly enter level selection.
            if (type == "LevelCollectionActivated" &&
                (state.phase == "Failed" || state.phase == "Cleared")) return false;
            state = PresenceState{};
            state.phase = "LevelSelect";
        } else if (type == "BeatmapInitialized") {
            state = PresenceState{};
            StartSong(state, event, "Playing", now);
        } else if (type == "MultiplayerBeatmapInitialized" || type == "SpectateInitialized") {
            StartSong(state, event, type == "SpectateInitialized" ? "Spectating" : "MultiplayerPlaying", now);
        } else if (type == "BeganSpectating") {
            if (!multiplayer) return false;
            state.phase = "Spectating";
        } else if (type == "BeatmapStatUpdate") {
            if (state.phase != "Playing" && !multiplayer) return false;
            state.stats = event;
            const double current = JsonDouble(event, "currentTime", -1);
            if (current >= 0) SyncTimer(state, current, JsonDouble(event, "speed", state.speed), now);
        } else if (type == "BeatmapPaused") {
            if (state.phase != "Playing") return false;
            state.phase = "Paused";
            state.pauseStart = now;
        } else if (type == "BeatmapResumed") {
            if (state.phase != "Paused") return false;
            state.songStart += now - state.pauseStart;
            state.songEnd += now - state.pauseStart;
            state.pauseStart = 0;
            state.phase = "Playing";
        } else if (type == "BeatmapCleared" || type == "BeatmapFailed") {
            state.song = event;
            state.phase = type == "BeatmapFailed" ? "Failed" : "Cleared";
        } else if (type == "LobbyUpdated") {
            state.playerCount = JsonInt(event, "playerCount");
            state.maxPlayerCount = JsonInt(event, "maxPlayerCount");
            // The lobby coordinator can be absent while the gameplay scene is active.
            auto code = JsonString(event, "lobbyCode");
            if (!code.empty() || state.partyId.empty()) state.lobbyCode = code;
            if (state.partyId.empty()) state.partyId = "party_" + std::to_string(now);
            if (multiplayer) return false; // Save counts without interrupting gameplay.
            state.phase = "Lobby";
        } else if (type == "MultiplayerBeatmapFinished") {
            if (!multiplayer) return false;
            state.phase = "Lobby";
            state.song = state.stats = nlohmann::json::object();
        } else {
            return false;
        }
        return true;
    }
}
