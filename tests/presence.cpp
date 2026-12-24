#include <cassert>

// Keep Android, JNI and IL2CPP out of the host-side activity tests.
struct Toggle {
    bool enabled = true;
    bool GetValue() const { return enabled; }
};
struct Settings {
    Toggle QuestShowStatus, QuestShowSongTitle, QuestShowSongAuthor, QuestShowMappers;
    Toggle QuestShowDifficulty, QuestShowScore, QuestShowCombo, QuestShowMisses;
    Toggle QuestShowBadCuts, QuestShowBombs, QuestShowTimer, QuestShowCoverArt;
    Toggle QuestShowPlatform, QuestShowMultiplayer;
};
Settings& getConfig() {
    static Settings settings;
    return settings;
}

#include "utils/QuestDiscord/presence.hpp"

int main() {
    using nlohmann::json;
    PresenceState state;
    json lobby = {{"type", "LobbyUpdated"}, {"playerCount", 3},
                  {"maxPlayerCount", 5}, {"lobbyCode", "ABC"}};
    assert(ApplyEvent(state, lobby, 1000));
    const auto party = BuildActivity(state).at("party");
    getConfig().QuestShowMultiplayer.enabled = false;
    auto hidden = BuildActivity(state);
    for (auto key : {"state", "details", "party", "secrets"}) assert(!hidden.contains(key));

    json song = {{"type", "MultiplayerBeatmapInitialized"}, {"duration", 180},
                 {"title", "Test"}, {"coverURL", "https://example.org/cover.jpg"}};
    ApplyEvent(state, song, 1010);
    assert(BuildActivity(state).dump().find("Multiplayer") == std::string::npos);
    lobby["playerCount"] = 2;
    lobby["lobbyCode"] = "";
    assert(!ApplyEvent(state, lobby, 1020));
    assert(state.phase == "MultiplayerPlaying");
    ApplyEvent(state, {{"type", "BeganSpectating"}}, 1040);
    assert(state.songStart == 1010 && state.songEnd == 1190);
    assert(BuildActivity(state).dump().find("Spectating") == std::string::npos);
    getConfig().QuestShowMultiplayer.enabled = true;
    ApplyEvent(state, {{"type", "MultiplayerBeatmapFinished"}}, 1190);
    auto activity = BuildActivity(state);
    assert(activity["party"]["id"] == party["id"]);
    assert(activity["party"]["size"] == json::array({2, 5}));
    assert(activity["secrets"]["join"] == "bsrpc://BeatTogether/ABC");
    ApplyEvent(state, song, 1200);
    ApplyEvent(state, {{"type", "LobbyLocalPlayerOnDisconnect"}}, 1220);
    assert(state.phase == "MainMenu" && state.partyId.empty() && state.song.empty());
    assert(!ApplyEvent(state, {{"type", "MultiplayerBeatmapFinished"}}, 1221));

    song["type"] = "BeatmapInitialized";
    song["speed"] = 1.5;
    song["offset"] = 30;
    ApplyEvent(state, song, 2000);
    assert(BuildActivity(state)["state"].get<std::string>().starts_with("Status: Playing"));
    getConfig().QuestShowStatus.enabled = false;
    assert(BuildActivity(state)["state"].get<std::string>().find("Playing") == std::string::npos);
    getConfig().QuestShowStatus.enabled = true;
    state.song["title"] = std::string(124, 'a') + "🎵 Long title";
    assert(BuildActivity(state)["details"] == std::string(124, 'a') + "...");
    assert(state.songStart == 1980 && state.songEnd == 2100);
    ApplyEvent(state, {{"type", "BeatmapPaused"}}, 2010);
    ApplyEvent(state, {{"type", "BeatmapResumed"}}, 2020);
    assert(state.songEnd == 2110);
    ApplyEvent(state, {{"type", "BeatmapStatUpdate"}, {"speed", 0.5},
                       {"currentTime", 60}, {"score", 123}}, 2030);
    assert(state.songStart == 1910 && state.songEnd == 2270);
    ApplyEvent(state, song, 2040);
    assert(state.stats.empty() && state.songEnd == 2140);
    const json listActivated = {{"type", "LevelCollectionActivated"}};
    const json continued = {{"type", "LevelSelectionMenuInitialized"}};
    const auto playing = song;
    song["type"] = "BeatmapFailed";
    assert(ApplyEvent(state, song, 2050));
    const auto failed = BuildActivity(state);
    assert(failed["state"] == "Status: Failed" && failed["details"] == "Test");
    assert(!ApplyEvent(state, listActivated, 2051));
    assert(!ApplyEvent(state, listActivated, 2080));
    assert(BuildActivity(state) == failed);
    assert(ApplyEvent(state, continued, 2081));
    assert(state.phase == "LevelSelect" && state.song.empty());
    assert(ApplyEvent(state, playing, 2082));
    assert(ApplyEvent(state, listActivated, 2090));
    assert(ApplyEvent(state, song, 2091));
    assert(BuildActivity(state) == failed);
    assert(ApplyEvent(state, playing, 2092));
    assert(state.phase == "Playing");
    song["type"] = "BeatmapCleared";
    ApplyEvent(state, song, 2140);
    assert(!ApplyEvent(state, listActivated, 2141));
    assert(state.phase == "Cleared");
    assert(BuildActivity(state)["assets"]["large_image"] == song["coverURL"]);
    getConfig().QuestShowCoverArt.enabled = false;
    assert(!BuildActivity(state)["assets"].contains("large_image"));
    ApplyEvent(state, continued, 2141);
    assert(!ApplyEvent(state, {{"type", "BeatmapPaused"}}, 2142));
    assert(!ApplyEvent(state, {{"type", "BeatmapResumed"}}, 2143));
    assert(state.song.empty() && state.songStart == 0 && !BuildActivity(state).contains("details"));
}
