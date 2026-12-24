#pragma once

#include <string>

#include "nlohmann/json.hpp"

namespace QuestDiscord {
    bool Initialize(bool force = false);
    void HandleEvent(const nlohmann::json& event) noexcept;
    void Refresh();
    std::string GetConnectionStatus();
}
