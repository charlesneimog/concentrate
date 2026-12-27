#include "agent.hpp"
#include "web_turn.hpp"
#include <cassert>

using Json = nlohmann::json;

int main() {
    Registry registry;
    WebTurn turn;
    int searches = 0, reads = 0;
    registry.Add({"web_search", "search", {}, [&](const Json &) {
        ++searches;
        return Json{{"results", Json::array({{{"url", "https://example.org/a"}}})}};
    }, true});
    registry.Add({"web_fetch", "read", Registry::Parameters({{"url", Registry::StringArg()}}, {"url"}),
                  [&](const Json &) { ++reads; return Json{{"text", "evidence"}}; }, true});
    registry.Add({"private", "local", {}, [](const Json &) { return Json{}; }});
    WebTurn::Configure(registry);
    assert(registry.tools.size() == 2 && !registry.Find("private"));
    auto session = AgentRuntime::MakeSession({{"prompt", "Test"}}, 8192, std::move(registry));
    session.webTurn = true;
    Json history = Json::array();
    int step = 0;
    Chat chat = [&](const Json &messages, const Json &defs, const Output &, const std::string &) {
        if (step == 6) {
            assert(defs.empty());
            assert(messages.dump().contains("evidence"));
            return Json{{"role", "assistant"}, {"content", "OK"}};
        }
        assert(defs.size() == 2);
        const bool search = step == 0 || step == 4 || step == 5;
        Json args = search ? Json{{"query", std::to_string(step)}} :
                    Json{{"url", step == 1 ? "https://example.org/b" : "https://example.org/a"}};
        Json fn = {{"name", search ? "web_search" : "web_fetch"}, {"arguments", args}};
        ++step;
        return Json{{"role", "assistant"}, {"tool_calls", Json::array({{{"function", fn}}})}};
    };
    AgentRuntime::RunTurn(history, "test", chat, session, [](auto &) {},
                          [&](const Json &e) { turn.Observe(e); },
                          [&](const std::string &name, const Json &args) { return turn.Allow(name, args); });
    assert(history.back()["content"] == "OK" && searches == 3 && reads == 1);
    assert(!turn.Allow("web_search", {{"query", "fourth"}}));
    WebTurn fresh;
    assert(!fresh.Allow("web_fetch", {{"url", "https://example.org/a"}}));
}
