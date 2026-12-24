// Include our main header file, containing the logger
#include "main.hpp"
#include "nlohmann/json.hpp"
#include "config.hpp"
#include "UI/ui.hpp"
#include "utils/QuestDiscord/quest_discord.hpp"

#include "config.h"

#include "GlobalNamespace/GameplayModifiers.hpp"
#include <algorithm>
#include <cctype>
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/Helpers/getters.hpp"

#include <codecvt>
#include <exception>
#include <vector>
// Include dependency headers
#include "scotland2/shared/modloader.h"
#include "beatsaber-hook/shared/utils/typedefs.h"
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "beatsaber-hook/shared/utils/utils.h"
#include "GlobalNamespace/MainFlowCoordinator.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-utils.hpp"
#include "beatsaber-hook/shared/config/config-utils.hpp"
#include "beatsaber-hook/shared/utils/hooking.hpp"
#include "System/Action_1.hpp"
#include <string>
#include <string_view>
#include "GlobalNamespace/UnifiedNetworkPlayerModel.hpp"
#include "GlobalNamespace/IUnifiedNetworkPlayerModel.hpp"

#include "GlobalNamespace/PauseMenuManager.hpp"
#include "GlobalNamespace/LevelCompletionResults.hpp"
#include "GlobalNamespace/IConnectedPlayer.hpp"
#include "GlobalNamespace/MultiplayerSessionManager.hpp"
#include "GlobalNamespace/IMultiplayerSessionManager.hpp"
#include "GlobalNamespace/ConnectionFailedReason.hpp"
#include "GlobalNamespace/DisconnectedReason.hpp"
#include "GlobalNamespace/UpdateConnectionStateReason.hpp"
#include "GlobalNamespace/MultiplayerLevelScenesTransitionSetupDataSO.hpp"
#include "GlobalNamespace/PracticeSettings.hpp"
#include "GlobalNamespace/StandardLevelScenesTransitionSetupDataSO.hpp"
#include "GlobalNamespace/BeatmapLevel.hpp"
#include "GlobalNamespace/MultiplayerLocalActivePlayerGameplayAnimator.hpp"
#include "GlobalNamespace/AudioTimeSyncController.hpp"
#include "GlobalNamespace/PauseController.hpp"
#include "GlobalNamespace/MenuTransitionsHelper.hpp"
#include "GlobalNamespace/BeatmapDifficulty.hpp"
#include "System/Collections/Generic/IReadOnlyDictionary_2.hpp"

#include "GlobalNamespace/MultiplayerModeSelectionFlowCoordinator.hpp"
#include "GlobalNamespace/SongStartSyncController.hpp"
#include "GlobalNamespace/MultiplayerResultsViewController.hpp"
#include "GlobalNamespace/GameServerLobbyFlowCoordinator.hpp"
#include "GlobalNamespace/LevelCollectionViewController.hpp"
#include "GlobalNamespace/ResultsViewController.hpp"
#include "GlobalNamespace/ConnectedPlayerManager.hpp"

#include "Zenject/DiContainer.hpp"

#include "metacore/shared/unity.hpp"
#include "metacore/shared/songs.hpp"

#include "utils/Schedulers/Beatmap/beatmap.hpp"

using namespace GlobalNamespace;

bool inMultiplayerGameplay = false;
bool inSingleplayerGameplay = false;

std::string difficultyToString(GlobalNamespace::BeatmapDifficulty difficulty);

namespace {
// Only copy managed metadata while the transition still owns the level.
nlohmann::json currentBeatmap = nlohmann::json::object();
bool multiplayerSession = false;
bool awaitingSoloPlayback = false;

// Beat Saber strings are managed IL2CPP objects. Their implicit conversion to
// std::string assumes the managed pointer is non-null and can throw the
// non-standard std::codecvt_base::result enum for malformed UTF-16. Presence
// metadata is optional, so substitute an empty string and record the exact field
// rather than allowing malformed custom-song data to unwind through a game hook.
std::string SafeString(StringW value, std::string_view fieldName) noexcept {
    if (!value) {
        logger.warn("Presence metadata field '{}' was null; using an empty string", fieldName);
        return {};
    }

    try {
        return static_cast<std::string>(value);
    } catch (std::codecvt_base::result result) {
        logger.error("Presence metadata field '{}' contained invalid UTF-16 (conversion result {})",
                     fieldName, static_cast<int>(result));
    } catch (const std::exception& error) {
        logger.error("SafeString failed for presence field '{}': {}", fieldName, error.what());
    } catch (...) {
        logger.error("SafeString failed for presence field '{}' with a non-standard exception", fieldName);
    }
    return {};
}

// ArrayW::size()/begin() dereference the managed array pointer. Check it first,
// then convert each mapper independently so one bad entry cannot discard the
// rest of an otherwise valid song snapshot.
std::vector<std::string> SafeStringArray(ArrayW<StringW> values,
                                         std::string_view fieldName) noexcept {
    std::vector<std::string> result;
    if (!values) {
        logger.warn("Presence metadata array '{}' was null; using an empty list", fieldName);
        return result;
    }

    try {
        result.reserve(values.size());
        for (size_t index = 0; index < values.size(); ++index) {
            result.push_back(SafeString(
                values[index], std::string(fieldName) + "[" + std::to_string(index) + "]"));
        }
    } catch (const std::exception& error) {
        logger.error("SafeStringArray failed for presence field '{}': {}", fieldName, error.what());
    } catch (...) {
        logger.error("SafeStringArray failed for presence field '{}' with a non-standard exception", fieldName);
    }
    return result;
}

// Copy every field while the level passed by Beat Saber is known to be alive.
// Returning false lets the presence feature fail closed without interrupting
// the game's original transition when a nonstandard scene supplies no level.
bool TrySnapshotBeatmap(BeatmapLevel* level, BeatmapDifficulty difficulty,
                        nlohmann::json& snapshot) noexcept {
    if (!level) {
        logger.warn("Presence update skipped because Beat Saber supplied no beatmap level");
        return false;
    }

    try {
        snapshot = nlohmann::json::object();
        snapshot["title"] = SafeString(level->songName, "songName");
        snapshot["author"] = SafeString(level->songAuthorName, "songAuthorName");
        snapshot["duration"] = level->songDuration;
        snapshot["mappers"] = SafeStringArray(level->allMappers, "allMappers");
        snapshot["difficulty"] = difficultyToString(difficulty);
        auto hash = MetaCore::Songs::GetHash(SafeString(level->levelID, "levelID"));
        if (hash.size() == 40 && hash.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
            std::transform(hash.begin(), hash.end(), hash.begin(), [](unsigned char c) { return std::tolower(c); });
            snapshot["coverURL"] = "https://cfcdn.beatsaver.com/" + hash + ".jpg";
        }
        return true;
    } catch (const std::exception& error) {
        // Contain it because this helper is called before Beat Saber's original
        // scene-transition method and must never prevent the map from starting.
        logger.error("TrySnapshotBeatmap failed while copying optional presence metadata: {}", error.what());
    } catch (...) {
        logger.error("TrySnapshotBeatmap failed with a non-standard exception");
    }
    return false;
}

// Stop scheduled stat reads as soon as gameplay ends. MetaCore reads live scene
// objects, so leaving either flag set after a quit/result transition can make
// the next timer tick access objects from an unloaded scene.
void LeaveGameplay() {
    inSingleplayerGameplay = false;
    inMultiplayerGameplay = false;
}

void ResetBeatmapSession() {
    LeaveGameplay();
    currentBeatmap = nlohmann::json::object();
    multiplayerSession = false;
    awaitingSoloPlayback = false;
}

void PrepareSong(BeatmapLevel* level, BeatmapDifficulty difficulty, PracticeSettings* practice,
                 GameplayModifiers* modifiers, bool multiplayer) noexcept {
    ResetBeatmapSession();
    try {
        nlohmann::json snapshot;
        if (!TrySnapshotBeatmap(level, difficulty, snapshot)) return;
        snapshot["speed"] = practice ? practice->songSpeedMul : (modifiers ? modifiers->songSpeedMul : 1.0f);
        snapshot["offset"] = practice ? practice->startSongTime : 0.0f;
        currentBeatmap = std::move(snapshot);
        multiplayerSession = multiplayer;
        awaitingSoloPlayback = !multiplayer;
    } catch (...) {
        logger.warn("Could not prepare presence for this level");
    }
}

// Multiplayer menus are not present in every flow. Walk their optional object
// graph one step at a time rather than relying on one unchecked pointer chain.
std::string GetLobbyCodeIfAvailable() noexcept {
    try {
        auto* mainFlow = BSML::Helpers::GetMainFlowCoordinator();
        if (!mainFlow || !mainFlow->_multiplayerModeSelectionFlowCoordinator) return {};

        auto lobbyFlow = mainFlow->_multiplayerModeSelectionFlowCoordinator->_gameServerLobbyFlowCoordinator;
        if (!lobbyFlow || !lobbyFlow->____unifiedNetworkPlayerModel) return {};
        return SafeString(lobbyFlow->____unifiedNetworkPlayerModel->get_code(), "lobbyCode");
    } catch (const std::exception& error) {
        logger.error("GetLobbyCodeIfAvailable failed safely: {}", error.what());
    } catch (...) {
        logger.error("GetLobbyCodeIfAvailable failed with a non-standard exception");
    }
    return {};
}

void UpdateLobby(auto* session) {
    if (!session || !session->get_isConnectingOrConnected()) return;
    QuestDiscord::HandleEvent({{"type", "LobbyUpdated"},
        {"playerCount", session->get_connectedPlayerCount()},
        {"maxPlayerCount", session->get_maxPlayerCount()},
        {"lobbyCode", GetLobbyCodeIfAvailable()}});
}

void DisconnectLobby() {
    ResetBeatmapSession();
    QuestDiscord::HandleEvent({{"type", "LobbyLocalPlayerOnDisconnect"}});
}
}


std::string difficultyToString(GlobalNamespace::BeatmapDifficulty difficulty)
{
    switch (difficulty)
    {
    case GlobalNamespace::BeatmapDifficulty::Easy:
        return "Easy";
    case GlobalNamespace::BeatmapDifficulty::Normal:
        return "Normal";
    case GlobalNamespace::BeatmapDifficulty::Hard:
        return "Hard";
    case GlobalNamespace::BeatmapDifficulty::Expert:
        return "Expert";
    case GlobalNamespace::BeatmapDifficulty::ExpertPlus:
        return "Expert+";
    default:
        return "Unknown";
    }
}


MAKE_HOOK_MATCH(MultiplayerSessionManager_HandlePlayerConnected, &MultiplayerSessionManager::HandlePlayerConnected, void, GlobalNamespace::MultiplayerSessionManager* self, GlobalNamespace::IConnectedPlayer* player) {
    MultiplayerSessionManager_HandlePlayerConnected(self, player);

    if (self && self->_connectedPlayerManager) UpdateLobby(self);
}

MAKE_HOOK_MATCH(MultiplayerSessionManager_HandlePlayerDisconnected, &MultiplayerSessionManager::HandlePlayerDisconnected, void, GlobalNamespace::MultiplayerSessionManager* self, GlobalNamespace::IConnectedPlayer* player) {
    const bool local = self && self->_connectedPlayerManager && player && player == self->get_localPlayer();
    MultiplayerSessionManager_HandlePlayerDisconnected(self, player);
    if (local) DisconnectLobby();
    else if (self && self->_connectedPlayerManager) UpdateLobby(self);
}

MAKE_HOOK_MATCH(MultiplayerSessionManager_UpdateConnectionState, &MultiplayerSessionManager::UpdateConnectionState,
                void, MultiplayerSessionManager* self, UpdateConnectionStateReason reason,
                DisconnectedReason disconnected, ConnectionFailedReason failed) {
    if (reason == UpdateConnectionStateReason::ManualDisconnect ||
        reason == UpdateConnectionStateReason::RemoteDisconnect ||
        reason == UpdateConnectionStateReason::ConnectionFailed ||
        (reason == UpdateConnectionStateReason::OnDestroy && multiplayerSession)) {
        DisconnectLobby();
    }
    MultiplayerSessionManager_UpdateConnectionState(self, reason, disconnected, failed);
}

MAKE_HOOK_MATCH(LevelCollectionViewController_DidActivate, &GlobalNamespace::LevelCollectionViewController::DidActivate, void, GlobalNamespace::LevelCollectionViewController* self, bool firstActivation, bool addedToHierarchy, bool screenSystemEnabling) {
    LevelCollectionViewController_DidActivate(self, firstActivation, addedToHierarchy, screenSystemEnabling);

    if (self && self->get_isActiveAndEnabled()) {
        ResetBeatmapSession();
        QuestDiscord::HandleEvent({{"type", "LevelCollectionActivated"}});
    }
}

MAKE_HOOK_MATCH(MainFlowCoordinator_DidActivate, &GlobalNamespace::MainFlowCoordinator::DidActivate, void, GlobalNamespace::MainFlowCoordinator* self, bool firstActivation, bool addedToHierarchy, bool screenSystemEnabling) {
    MainFlowCoordinator_DidActivate(self, firstActivation, addedToHierarchy, screenSystemEnabling);

    // A return to the main flow is another authoritative gameplay-exit signal;
    // clear the flags before the recurring stats callback can run again.
    ResetBeatmapSession();
    nlohmann::json data;
    data["type"] = "MainMenuInitialized";

    QuestDiscord::HandleEvent(data);
}

MAKE_HOOK_MATCH(MenuTransitionsHelper_StartStandardLevel,
                static_cast<void (MenuTransitionsHelper::*)(
                    ::StringW,
                    ByRef<BeatmapKey>,
                    BeatmapLevel*,
                    OverrideEnvironmentSettings*,
                    ColorScheme*,
                    bool,
                    ColorScheme*,
                    GameplayModifiers*,
                    PlayerSpecificSettings*,
                    PracticeSettings*,
                    EnvironmentsListModel*,
                    ::StringW,
                    bool,
                    bool,
                    System::Action*,
                    System::Action_1<::Zenject::DiContainer*>*,
                    System::Action_2<::UnityW<StandardLevelScenesTransitionSetupDataSO>,
                                     LevelCompletionResults*>*,
                    System::Action_2<::UnityW<StandardLevelScenesTransitionSetupDataSO>,
                                     LevelCompletionResults*>*,
                    System::Nullable_1<RecordingToolManager_SetupData>
                )>(&MenuTransitionsHelper::StartStandardLevel),
                void,
                MenuTransitionsHelper *self,
                ::StringW gameMode,
                ByRef<BeatmapKey> beatmapKey,
                BeatmapLevel* beatmapLevel,
                OverrideEnvironmentSettings* overrideEnvironmentSettings,
                ColorScheme* overrideColorScheme,
                bool playerOverrideLightshowColors,
                ColorScheme* beatmapOverrideColorScheme,
                GameplayModifiers* gameplayModifiers,
                PlayerSpecificSettings* playerSpecificSettings,
                PracticeSettings* practiceSettings,
                EnvironmentsListModel* environmentsListModel,
                ::StringW backButtonText,
                bool useTestNoteCutSoundEffects,
                bool startPaused,
                ::System::Action* beforeSceneSwitchToGameplayCallback,
                ::System::Action_1<::Zenject::DiContainer*>* afterSceneSwitchToGameplayCallback,
                ::System::Action_2<::UnityW<StandardLevelScenesTransitionSetupDataSO>, LevelCompletionResults*>* levelFinishedCallback,
                ::System::Action_2<::UnityW<StandardLevelScenesTransitionSetupDataSO>, LevelCompletionResults*>* levelRestartedCallback,
                ::System::Nullable_1<RecordingToolManager_SetupData> recordingToolData)
{
    PrepareSong(beatmapLevel, beatmapKey->difficulty, practiceSettings, gameplayModifiers, false);
    MenuTransitionsHelper_StartStandardLevel(
        self,
        gameMode,
        beatmapKey,
        beatmapLevel,
        overrideEnvironmentSettings,
        overrideColorScheme,
        playerOverrideLightshowColors,
        beatmapOverrideColorScheme,
        gameplayModifiers,
        playerSpecificSettings,
        practiceSettings,
        environmentsListModel,
        backButtonText,
        useTestNoteCutSoundEffects,
        startPaused,
        beforeSceneSwitchToGameplayCallback,
        afterSceneSwitchToGameplayCallback,
        levelFinishedCallback,
        levelRestartedCallback,
        recordingToolData
    );
}

MAKE_HOOK_MATCH(AudioTimeSyncController_StartSong, &AudioTimeSyncController::StartSong,
                void, AudioTimeSyncController* self, float_t startTimeOffset) {
    AudioTimeSyncController_StartSong(self, startTimeOffset);

    // The restart button may run while the old scene is still unloading.
    // Only playback in the new scene can enable the periodic stat reader.
    if (!awaitingSoloPlayback || currentBeatmap.empty()) return;
    awaitingSoloPlayback = false;
    inSingleplayerGameplay = true;
    auto data = currentBeatmap;
    data["type"] = "BeatmapInitialized";
    QuestDiscord::HandleEvent(data);
}

MAKE_HOOK_MATCH(SongStartSyncController_StartSong, &SongStartSyncController::StartSong, void, SongStartSyncController *self, PlayersSpecificSettingsAtGameStartModel* playersSpecificSettingsAtGameStartModel, ::StringW sessionGameId) {
    SongStartSyncController_StartSong(self, playersSpecificSettingsAtGameStartModel, sessionGameId);

    // Multiplayer scene setup can be cancelled after its transition starts.
    // Do not dereference either the controller graph or stale level metadata if
    // that happened; Discord presence must remain optional.
    if (!multiplayerSession || !self || !self->_multiplayerSessionManager || currentBeatmap.empty()) {
        logger.warn("Multiplayer start presence skipped because its scene state is incomplete");
        ResetBeatmapSession();
        return;
    }

    auto* sessionManager = self->_multiplayerSessionManager;
    UpdateLobby(sessionManager);
    inMultiplayerGameplay = true;
    inSingleplayerGameplay = false;

    nlohmann::json data = currentBeatmap;

    if (sessionManager->isSpectating) {
        data["type"] = "SpectateInitialized";
    } else {
        data["type"] = "MultiplayerBeatmapInitialized";
    }

    QuestDiscord::HandleEvent(data);
}

MAKE_HOOK_MATCH(MenuTransitionsHelper_StartMultiplayerLevel, static_cast<
                    void (MenuTransitionsHelper::*)
                    (
                        ::StringW,
                        ByRef<BeatmapKey>,
                        BeatmapLevel*,
                        IBeatmapLevelData*,
                        ColorScheme*,
                        GameplayModifiers*,
                        PlayerSpecificSettings*,
                        PracticeSettings*,
                        ::StringW,
                        bool,
                        ::System::Action*,
                        ::System::Action_1<::Zenject::DiContainer*>*,
                        ::System::Action_2<::UnityW<MultiplayerLevelScenesTransitionSetupDataSO>, MultiplayerResultsData*>*,
                        ::System::Action_1<DisconnectedReason>*
                    )
                >(&MenuTransitionsHelper::StartMultiplayerLevel), void,
                MenuTransitionsHelper *self,
                ::StringW gameMode,
                ByRef<BeatmapKey> beatmapKey,
                BeatmapLevel* beatmapLevel,
                IBeatmapLevelData* beatmapLevelData,
                ColorScheme* overrideColorScheme,
                GameplayModifiers* gameplayModifiers,
                PlayerSpecificSettings* playerSpecificSettings,
                PracticeSettings* practiceSettings,
                ::StringW backButtonText,
                bool useTestNoteCutSoundEffects,
                ::System::Action* beforeSceneSwitchCallback,
                ::System::Action_1<::Zenject::DiContainer*>* afterSceneSwitchCallback,
                ::System::Action_2<::UnityW<MultiplayerLevelScenesTransitionSetupDataSO>, MultiplayerResultsData*>* levelFinishedCallback,
                ::System::Action_1<DisconnectedReason>* didDisconnectCallback)
{
    PrepareSong(beatmapLevel, beatmapKey->difficulty, practiceSettings, gameplayModifiers, true);
    MenuTransitionsHelper_StartMultiplayerLevel(
        self,
        gameMode,
        beatmapKey,
        beatmapLevel,
        beatmapLevelData,
        overrideColorScheme,
        gameplayModifiers,
        playerSpecificSettings,
        practiceSettings,
        backButtonText,
        useTestNoteCutSoundEffects,
        beforeSceneSwitchCallback,
        afterSceneSwitchCallback,
        levelFinishedCallback,
        didDisconnectCallback);
}

MAKE_HOOK_MATCH(PauseController_Pause, &PauseController::Pause, void, PauseController *self) {
    PauseController_Pause(self);

    if (!inSingleplayerGameplay) return;
    LeaveGameplay();
    QuestDiscord::HandleEvent({{"type", "BeatmapPaused"}});
}

MAKE_HOOK_MATCH(PauseController_HandlePauseMenuManagerDidPressContinueButton, &PauseController::HandlePauseMenuManagerDidPressContinueButton, void, PauseController *self) {
    PauseController_HandlePauseMenuManagerDidPressContinueButton(self);

    if (multiplayerSession || awaitingSoloPlayback || currentBeatmap.empty()) return;
    inSingleplayerGameplay = true;
    QuestDiscord::HandleEvent({{"type", "BeatmapResumed"}});
}

MAKE_HOOK_MATCH(PauseController_HandlePauseMenuManagerDidPressRestartButton, &PauseController::HandlePauseMenuManagerDidPressRestartButton, void, PauseController *self) {
    LeaveGameplay();
    awaitingSoloPlayback = !multiplayerSession && !currentBeatmap.empty();
    PauseController_HandlePauseMenuManagerDidPressRestartButton(self);
}

MAKE_HOOK_MATCH(PauseMenuManager_MenuButtonPressed, &PauseMenuManager::MenuButtonPressed, void, PauseMenuManager *self) {
    PauseMenuManager_MenuButtonPressed(self);
    ResetBeatmapSession();
    QuestDiscord::HandleEvent({{"type", "LevelSelectionMenuInitialized"}});
}

MAKE_HOOK_MATCH(MultiplayerLocalActivePlayerGameplayAnimator_TransitionIntoFailedState, &MultiplayerLocalActivePlayerGameplayAnimator::TransitionIntoFailedState, void, MultiplayerLocalActivePlayerGameplayAnimator *self) {
    MultiplayerLocalActivePlayerGameplayAnimator_TransitionIntoFailedState(self);

    if (inMultiplayerGameplay) QuestDiscord::HandleEvent({{"type", "BeganSpectating"}});
}

MAKE_HOOK_MATCH(MultiplayerResultsViewController_DidActivate, &MultiplayerResultsViewController::DidActivate, void, MultiplayerResultsViewController *self, bool firstActivation, bool addedToHierarchy, bool screenSystemEnabling) {
    MultiplayerResultsViewController_DidActivate(self, firstActivation, addedToHierarchy, screenSystemEnabling);

    // Results are an authoritative end to multiplayer gameplay, so stop live
    // stats immediately before sending the final state.
    ResetBeatmapSession();
    QuestDiscord::HandleEvent({{"type", "MultiplayerBeatmapFinished"}});
}

MAKE_HOOK_MATCH(ResultsViewController_DidActivate, &ResultsViewController::DidActivate, void, ResultsViewController *self, bool firstActivation, bool addedToHierarchy, bool screenSystemEnabling) {
    ResultsViewController_DidActivate(self, firstActivation, addedToHierarchy, screenSystemEnabling);

    // ResultsViewController can briefly activate without populated result data
    // in cancelled or modded flows. The old code dereferenced results before its
    // null check, producing a direct native crash.
    if (!self || !self->_levelCompletionResults) {
        logger.warn("Results presence skipped because completion results are unavailable");
        ResetBeatmapSession();
        return;
    }

    auto* results = self->_levelCompletionResults;
    LeaveGameplay();

    using EndState = LevelCompletionResults::LevelEndStateType;
    const bool failed = results->levelEndStateType == EndState::Failed;
    if (failed || results->levelEndStateType == EndState::Cleared) {
        // The list may also activate before results and clear the gameplay copy.
        // Recover metadata from the live results controller in that case.
        auto data = currentBeatmap;
        if (data.empty() && self->____beatmapLevel) {
            TrySnapshotBeatmap(self->____beatmapLevel, self->____beatmapKey.difficulty, data);
        }
        data["type"] = failed ? "BeatmapFailed" : "BeatmapCleared";
        QuestDiscord::HandleEvent(data);
    }

    ResetBeatmapSession();
}

MAKE_HOOK_MATCH(ResultsViewController_ContinueButtonPressed, &ResultsViewController::ContinueButtonPressed, void, ResultsViewController* self) {
    ResultsViewController_ContinueButtonPressed(self);

    ResetBeatmapSession();
    nlohmann::json data;
    data["type"] = "LevelSelectionMenuInitialized";

    QuestDiscord::HandleEvent(data);
}

// Store the mod ID and version, so it can be sent to the modloader at startup
static modloader::ModInfo modInfo{MOD_ID, VERSION, 0};

// Called in the early stages of game loading
// (see https://github.com/sc2ad/scotland2?tab=readme-ov-file#installationusage)
// Often used to initialize and load configs, in addition to its contents here
extern "C" EXPORT void setup(CModInfo* info) noexcept {
    // Scotland2 normally guarantees this pointer, but setup is a C ABI boundary;
    // reject invalid loader input rather than dereferencing address zero.
    if (!info) return;
    *info = modInfo.to_c();

    // Register our logger so that all its messages are stored in a file
    Paper::Logger::RegisterFileContextId(MOD_ID);
    BSML::Init();

    getConfig().Init(modInfo);
    const bool settingsRegistered = BSML::Register::RegisterSettingsMenu(
        "Discord Presence", DidActivate, true);
    logger.info("Discord Rich Presence settings menu registration: {}",
        settingsRegistered ? "success" : "already registered");

    BSML::Register::RegisterMainMenuViewControllerMethod(
        "Discord Rich Presence",
        "Discord Presence",
        "Configure Discord on Quest and choose what to share",
        DidActivate);
    logger.info("Registered Discord Presence button in the Mods menu");


    logger.info("Completed setup!");
}

// Called later on in the game loading, after all mods have been opened
// Often used to install hooks and use the APIs of other mods or libraries
extern "C" EXPORT void late_load() noexcept {
    il2cpp_functions::Init();
    // Quest IPC is optional startup work. Contain class-loader/thread failures
    // at this noexcept modloader boundary so the remaining hooks still load.
    try {
        if (!QuestDiscord::Initialize()) {
            logger.warn("Quest Discord will retry its RPC connection on the next presence update");
        }
    } catch (const std::exception& error) {
        logger.error("late_load Quest Discord initialization failed safely: {}", error.what());
    } catch (...) {
        logger.error("late_load Quest Discord initialization failed with a non-standard exception");
    }
    logger.info("Installing hooks");
    INSTALL_HOOK(logger, AudioTimeSyncController_StartSong);
    INSTALL_HOOK(logger, SongStartSyncController_StartSong);
    INSTALL_HOOK(logger, PauseMenuManager_MenuButtonPressed);
    INSTALL_HOOK(logger, LevelCollectionViewController_DidActivate);
    INSTALL_HOOK(logger, MultiplayerSessionManager_HandlePlayerConnected);
    INSTALL_HOOK(logger, MultiplayerLocalActivePlayerGameplayAnimator_TransitionIntoFailedState);
    INSTALL_HOOK(logger, MultiplayerResultsViewController_DidActivate);
    INSTALL_HOOK(logger, MultiplayerSessionManager_HandlePlayerDisconnected);
    INSTALL_HOOK(logger, MultiplayerSessionManager_UpdateConnectionState);
    INSTALL_HOOK(logger, MenuTransitionsHelper_StartStandardLevel);
    INSTALL_HOOK(logger, MenuTransitionsHelper_StartMultiplayerLevel);
    INSTALL_HOOK(logger, PauseController_Pause);
    INSTALL_HOOK(logger, PauseController_HandlePauseMenuManagerDidPressContinueButton);
    INSTALL_HOOK(logger, PauseController_HandlePauseMenuManagerDidPressRestartButton);
    INSTALL_HOOK(logger, MainFlowCoordinator_DidActivate);
    INSTALL_HOOK(logger, ResultsViewController_DidActivate);
    INSTALL_HOOK(logger, ResultsViewController_ContinueButtonPressed);
    MetaCore::Engine::ScheduleMainThread(StatUpdate);
    logger.info("Completed load!");
}
