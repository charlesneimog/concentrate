#pragma once
#include "tools.hpp"

namespace AttachedTools {
nlohmann::json List();
nlohmann::json Call(const nlohmann::json &request);
void Local(Registry &registry, bool plugins, bool files);
void Research(Registry &registry, bool searxng);
} // namespace AttachedTools
