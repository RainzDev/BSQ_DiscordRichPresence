#include "ui.hpp"
#include "main.hpp"
#include "../config.hpp"
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "utils/QuestDiscord/quest_discord.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/UI/LayoutElement.hpp"
#include "UnityEngine/UI/ContentSizeFitter.hpp"
#include "UnityEngine/UI/VerticalLayoutGroup.hpp"
#include "UnityEngine/TextAnchor.hpp"
#include "bsml/shared/BSML/Components/ExternalComponents.hpp"
#include <array>
#include <string_view>
#include <exception>

namespace {
    // Keep the viewport as the width constraint. BSML's default horizontal
    // fitter otherwise sizes the entire scroll view to the longest text line.
    void CenterSettings(UnityEngine::GameObject* container) {
        using namespace UnityEngine::UI;
        auto* external = container->GetComponent<BSML::ExternalComponents*>();
        if (external) {
            if (auto* scroll = external->Get<UnityEngine::RectTransform*>()) {
                scroll->set_anchoredPosition({0.0f, 6.0f});
            }
        }
        auto content = container->get_transform()->get_parent().cast<UnityEngine::RectTransform>();
        if (auto* fitter = content->GetComponent<ContentSizeFitter*>()) {
            fitter->set_horizontalFit(ContentSizeFitter::FitMode::Unconstrained);
        }
        content->set_sizeDelta({0.0f, content->get_sizeDelta().y});
        content->set_anchoredPosition({0.0f, content->get_anchoredPosition().y});
        if (auto* outer = content->GetComponent<VerticalLayoutGroup*>()) {
            outer->set_childControlWidth(true);
            outer->set_childForceExpandWidth(true);
            outer->set_childAlignment(UnityEngine::TextAnchor::UpperCenter);
        }
        if (auto* rows = container->GetComponent<VerticalLayoutGroup*>()) {
            rows->set_childAlignment(UnityEngine::TextAnchor::UpperCenter);
            rows->set_childControlWidth(true);
            rows->set_childForceExpandWidth(false);
            rows->set_childControlHeight(true);
            rows->set_childForceExpandHeight(false);
        }
    }

    void SizeRow(UnityEngine::Component* component, float height) {
        if (!component) return;
        auto* layout = component->GetComponent<UnityEngine::UI::LayoutElement*>();
        if (!layout) layout = component->get_gameObject()->AddComponent<UnityEngine::UI::LayoutElement*>();
        if (!layout) return;
        layout->set_layoutPriority(2);
        layout->set_minWidth(0.0f);
        layout->set_preferredWidth(86.0f);
        layout->set_flexibleWidth(0.0f);
        layout->set_minHeight(height);
        layout->set_preferredHeight(height);
        layout->set_flexibleHeight(0.0f);
    }

    void FitToggleToSettingsPanel(BSML::ToggleSetting* toggle) {
        if (!toggle || !toggle->get_gameObject()) return;
        auto* object = toggle->get_gameObject().ptr();
        SizeRow(toggle, 8.0f);
        auto root = object->get_transform().cast<UnityEngine::RectTransform>();
        auto switchTransform = root->Find("SwitchView");
        auto* switchRect = switchTransform
            ? switchTransform->get_gameObject()->GetComponent<UnityEngine::RectTransform*>()
            : nullptr;
        constexpr float switchWidth = 10.0f;

        if (auto nameTransform = root->Find("NameText")) {
            auto nameRect = nameTransform.cast<UnityEngine::RectTransform>();
            // The caption owns the row up to the switch. This is deliberately
            // anchor-based so all privacy labels remain separate from their
            // switches as the scroll view lays out or rebuilds its contents.
            nameRect->set_anchorMin({0.0f, 0.0f});
            nameRect->set_anchorMax({1.0f, 1.0f});
            nameRect->set_pivot({0.5f, 0.5f});
            nameRect->set_offsetMin({0.5f, 0.0f});
            nameRect->set_offsetMax({-(switchWidth + 1.5f), 0.0f});
            if (toggle->text) {
                toggle->text->set_alignment(TMPro::TextAlignmentOptions::MidlineLeft);
                toggle->text->set_enableWordWrapping(false);
                toggle->text->set_overflowMode(TMPro::TextOverflowModes::Ellipsis);
                toggle->text->set_fontSize(3.0f);
            }
        }

        if (switchRect) {
            // Pin the native switch to the right edge of its own row. Do not
            // replace it: keeping BSML's switch preserves focus, sound, hover,
            // and controller interaction behavior.
            switchRect->set_anchorMin({1.0f, 0.5f});
            switchRect->set_anchorMax({1.0f, 0.5f});
            switchRect->set_pivot({1.0f, 0.5f});
            switchRect->set_anchoredPosition({-0.5f, 0.0f});
            const auto currentSize = switchRect->get_sizeDelta();
            switchRect->set_sizeDelta({switchWidth, currentSize.y});
        }

    }

    // Use complete display labels as the dropdown choices so BSML owns both
    // the visible setting label and selector layout. This avoids the manually
    // positioned label/control pairs that previously stacked in this menu.
    std::array<std::string_view, 3> QuestUpdateSpeedChoices{
        "5 seconds", "10 seconds", "15 seconds"
    };

    std::string QuestUpdateSpeedLabel() {
        return std::to_string(GetQuestDiscordUpdateIntervalSeconds()) + " seconds";
    }

    int QuestUpdateSpeedValue(StringW label) {
        // Dropdown values are constrained by QuestUpdateSpeedChoices, but use
        // a safe default if a custom BSML build supplies an unexpected string.
        const std::string selected(label);
        if (selected == "5 seconds") return 5;
        if (selected == "15 seconds") return 15;
        return 10;
    }

    void UpdateStatus(UnityW<HMUI::CurvedTextMeshPro> label) {
        if (!label) return;
        if (label->get_isActiveAndEnabled()) {
            label->set_text("Quest Discord status: " + QuestDiscord::GetConnectionStatus());
        }
        BSML::MainThreadScheduler::ScheduleAfterTime(1.0f, [label] { UpdateStatus(label); });
    }
}

void DidActivate(HMUI::ViewController* self, bool firstActivation, bool addedToHierarchy, bool screenSystemEnabling) {
    // BSML can invoke an activation callback while a controller is being
    // replaced. Avoid building UI against a missing transform, and build only
    // once so reactivation cannot stack duplicate controls.
    if (!firstActivation || !self || !self->get_transform()) return;

    auto container = BSML::Lite::CreateScrollableSettingsContainer(self->get_transform());
    if (!container || !container->get_transform()) {
        logger.error("Discord settings UI could not create its scroll container");
        return;
    }

    CenterSettings(container);
    auto* status = BSML::Lite::CreateText(container->get_transform(), "Quest Discord: Connecting…", 3.0f);
    if (status) {
        status->set_enableWordWrapping(true);
        status->set_alignment(TMPro::TextAlignmentOptions::Center);
        SizeRow(status, 13.0f);
        UpdateStatus(UnityW(status));
    }
    auto reconnectButton = BSML::Lite::CreateUIButton(container->get_transform(), "Reconnect Quest Discord", [] {
        try {
            QuestDiscord::Initialize(true);
            QuestDiscord::Refresh();
        } catch (...) {
            logger.error("Could not reconnect Quest Discord");
        }
    });

    auto* layoutButton = reconnectButton->get_gameObject()->GetComponent<UnityEngine::UI::LayoutElement*>();

    layoutButton->set_minWidth(40.0f);
    layoutButton->set_preferredWidth(40.0f);
    layoutButton->set_flexibleWidth(0.0f);


    auto* updateSpeedDropdown = BSML::Lite::CreateDropdown(
        container->get_transform(),
        "Discord Update Speed",
        QuestUpdateSpeedLabel(),
        QuestUpdateSpeedChoices,
        [](StringW value) {
            getConfig().QuestUpdateIntervalSeconds.SetValue(
                QuestUpdateSpeedValue(value));
        });
    if (updateSpeedDropdown) {
        SizeRow(updateSpeedDropdown, 8.0f);
        BSML::Lite::AddHoverHint(
            updateSpeedDropdown,
            "How often gameplay statistics are sent directly to the Discord app on this Quest.");
    }

    // Config entries are process-lifetime objects, so capturing their addresses
    // is safe; each toggle immediately rebuilds the native Quest activity.
    auto addPrivacyToggle = [container](auto& setting) {
        auto* settingPtr = &setting;
        FitToggleToSettingsPanel(BSML::Lite::CreateToggle(
            container->get_transform(),
            setting.GetName(),
            setting.GetValue(),
            [settingPtr](bool enabled) {
                // Config persistence and activity rebuilding are third-party
                // boundaries; contain their errors inside the toggle callback.
                try {
                    settingPtr->SetValue(enabled);
                    QuestDiscord::Refresh();
                } catch (const std::exception& error) {
                    logger.error("CreatePrivacyToggle callback could not apply the Quest privacy setting: {}", error.what());
                } catch (...) {
                    logger.error("CreatePrivacyToggle callback failed with a non-standard exception");
                }
            }));
    };

    addPrivacyToggle(getConfig().QuestShowStatus);
    addPrivacyToggle(getConfig().QuestShowSongTitle);
    addPrivacyToggle(getConfig().QuestShowSongAuthor);
    addPrivacyToggle(getConfig().QuestShowMappers);
    addPrivacyToggle(getConfig().QuestShowDifficulty);
    addPrivacyToggle(getConfig().QuestShowScore);
    addPrivacyToggle(getConfig().QuestShowCombo);
    addPrivacyToggle(getConfig().QuestShowMisses);
    addPrivacyToggle(getConfig().QuestShowBadCuts);
    addPrivacyToggle(getConfig().QuestShowBombs);
    addPrivacyToggle(getConfig().QuestShowTimer);
    addPrivacyToggle(getConfig().QuestShowCoverArt);
    addPrivacyToggle(getConfig().QuestShowPlatform);
    addPrivacyToggle(getConfig().QuestShowMultiplayer);
}
