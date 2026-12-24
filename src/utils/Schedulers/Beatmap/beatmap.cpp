#include "bsml/shared/BSML/MainThreadScheduler.hpp"

#include "main.hpp"
#include "config.hpp"
#include "utils/QuestDiscord/quest_discord.hpp"

#include "metacore/shared/stats.hpp"

namespace {
// Binding is asynchronous. A menu event can arrive before Discord's READY
// callback, and a player may stay in that menu without generating more events.
void CheckDiscordConnection() {
    static bool publishedWhenReady = false;
    float nextCheck = 10.0f;
    try {
        const auto status = QuestDiscord::GetConnectionStatus();
        if (status.starts_with("READY")) {
            if (!publishedWhenReady) QuestDiscord::Refresh();
            publishedWhenReady = true;
        } else if (status == "BINDING" || status.starts_with("CONNECTED")) {
            publishedWhenReady = false;
            nextCheck = 2.0f;
        } else if (status != "Sending") {
            publishedWhenReady = false;
            if (QuestDiscord::Initialize()) {
                QuestDiscord::Refresh();
                nextCheck = 2.0f;
            } else {
                nextCheck = 30.0f;
            }
        }
    } catch (...) {
        logger.warn("Discord connection check failed; will retry");
    }
    BSML::MainThreadScheduler::ScheduleAfterTime(nextCheck, CheckDiscordConnection);
}

void StatUpdateTick() {
    // MetaCore reads live IL2CPP/Unity gameplay state. Accessing that state from
    // the old detached std::thread could race scene construction and leave
    // UnityMain spinning during the transition into both OST and custom maps.
    // Keep the entire read on Unity's main thread and schedule the next sample
    // only after this one has completed.
    if (inSingleplayerGameplay || inMultiplayerGameplay) {
        nlohmann::json data;
        data["type"] = "BeatmapStatUpdate";
        data["score"] = MetaCore::Stats::GetScore(2);
        data["notesMissed"] = MetaCore::Stats::GetNotesMissed(2);
        data["notesBadCut"] = MetaCore::Stats::GetNotesBadCut(2);
        data["bombsHit"] = MetaCore::Stats::GetBombsHit(2);
        data["currentTime"] = MetaCore::Stats::GetSongTime();
        data["speed"] = MetaCore::Stats::GetSongSpeed();
        data["combo"] = MetaCore::Stats::GetCombo(2);
        QuestDiscord::HandleEvent(data);
    }

    // Resolve the interval after each update so an in-menu change takes effect
    // on the next scheduling cycle without spawning another recurring worker.
    BSML::MainThreadScheduler::ScheduleAfterTime(
        GetQuestDiscordUpdateIntervalSeconds(), StatUpdateTick);
}
}

void StatUpdate() {
    BSML::MainThreadScheduler::ScheduleAfterTime(1.0f, CheckDiscordConnection);
    BSML::MainThreadScheduler::ScheduleAfterTime(
        GetQuestDiscordUpdateIntervalSeconds(), StatUpdateTick);
}
