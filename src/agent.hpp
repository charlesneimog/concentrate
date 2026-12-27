#pragma once

#include "tools.hpp"
#include "embedded.hpp"

using Events = std::function<void(const nlohmann::json &)>;

struct Session {
    Registry registry;
    std::string system;
    std::vector<std::string> warnings;
    int context;
    bool webTurn = false;
};

class AgentRuntime {
  public:
    static std::string TemporalContext();
    static Session MakeSession(const nlohmann::json &agent, int context, Registry registry,
                               std::vector<std::string> warnings = {});
    static void RunTurn(nlohmann::json &history, const std::string &prompt, const Chat &chat,
                        const Session &session, const Output &output, const Events &events,
                        const Approve &approve = {}, const nlohmann::json &initial = nullptr);
};
