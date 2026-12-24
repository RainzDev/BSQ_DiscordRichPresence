#pragma once

#include <string>
#include "config-utils/shared/config-utils.hpp"


DECLARE_CONFIG(Config) {
    CONFIG_VALUE(QuestUpdateIntervalSeconds, int, "Quest Discord Update Interval Seconds", 10);

    // Each value controls one independently optional Discord activity field so
    // disabled data is omitted instead of replaced with misleading zero text.
    CONFIG_VALUE(QuestShowStatus, bool, "Show Activity Status", true);
    CONFIG_VALUE(QuestShowSongTitle, bool, "Show Song Title", true);
    CONFIG_VALUE(QuestShowSongAuthor, bool, "Show Song Author", true);
    CONFIG_VALUE(QuestShowMappers, bool, "Show Mappers", true);
    CONFIG_VALUE(QuestShowDifficulty, bool, "Show Difficulty", true);
    CONFIG_VALUE(QuestShowScore, bool, "Show Score", true);
    CONFIG_VALUE(QuestShowCombo, bool, "Show Current Combo", true);
    CONFIG_VALUE(QuestShowMisses, bool, "Show Missed Notes", true);
    CONFIG_VALUE(QuestShowBadCuts, bool, "Show Bad Cuts", true);
    CONFIG_VALUE(QuestShowBombs, bool, "Show Bombs Hit", true);
    CONFIG_VALUE(QuestShowTimer, bool, "Show Song Timer", true);
    CONFIG_VALUE(QuestShowCoverArt, bool, "Show Cover Art", true);
    CONFIG_VALUE(QuestShowPlatform, bool, "Show Meta Quest Badge", true);
    CONFIG_VALUE(QuestShowMultiplayer, bool, "Show Multiplayer Details", true);
};

// Treat hand-edited or obsolete config values as the established ten-second
// default. Keeping validation in one helper ensures the UI and scheduler cannot
// disagree about which native Quest update intervals are supported.
inline int GetQuestDiscordUpdateIntervalSeconds() {
    const int configured = getConfig().QuestUpdateIntervalSeconds.GetValue();
    return configured == 5 || configured == 15 ? configured : 10;
}
