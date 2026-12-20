#include "anytype.hpp"
#include "tools.hpp"

#include <atomic>
#include <chrono>
#include <map>
#include <thread>

using Json = nlohmann::json;
using namespace std::chrono_literals;

void Check(bool condition, const char *message);

namespace {
void Send(httplib::Response &response, const Json &data, int status = 200) {
    response.status = status;
    response.set_content(data.dump(), "application/json");
}

struct FakeAnytype {
    httplib::Server server;
    int port;
    std::thread thread;
    std::atomic<int> searchCalls{0};
    std::atomic<int> pageCalls{0};
    std::atomic<int> versionHeaders{0};
    std::atomic<bool> invalidPagination{false};
    std::atomic<bool> offline{false};
    std::atomic<bool> expired{false};

    static Json List(Json rows, int offset = 0, bool more = false) {
        return {{"data", std::move(rows)}, {"offset", offset}, {"limit", 200},
                {"has_more", more}, {"total", 1}};
    }

    FakeAnytype() {
        server.set_pre_routing_handler([this](const auto &request, auto &response) {
            if (request.has_header("Anytype-Version")) ++versionHeaders;
            if (offline) {
                Send(response, {{"status", 503}}, 503);
                return httplib::Server::HandlerResponse::Handled;
            }
            if (!request.path.starts_with("/v2/auth/") || request.path.ends_with("whoami")) {
                if (request.get_header_value("Authorization") != "Bearer legacy-key" &&
                    request.get_header_value("Authorization") != "Bearer issued-key") {
                    Send(response, {{"status", 401}}, 401);
                    return httplib::Server::HandlerResponse::Handled;
                }
                if (expired) {
                    Send(response, {{"status", 401}}, 401);
                    return httplib::Server::HandlerResponse::Handled;
                }
            }
            return httplib::Server::HandlerResponse::Unhandled;
        });
        server.Post("/v2/auth/challenges", [](const httplib::Request &request, auto &response) {
            if (request.has_header("Authorization") || Json::parse(request.body) != Json{{"app_name", "Concentrate"}}) {
                Send(response, {}, 400);
                return;
            }
            Send(response, {{"challenge_id", "challenge"}}, 201);
        });
        server.Post("/v2/auth/api_keys", [](const httplib::Request &request, auto &response) {
            const auto body = Json::parse(request.body);
            if (request.has_header("Authorization") || body != Json{{"challenge_id", "challenge"}, {"code", "0123"}}) {
                Send(response, {{"code", "invalid_code"}, {"message", "DO NOT ECHO TEST SECRET"}}, 400);
                return;
            }
            Send(response, {{"api_key", "issued-key"}, {"grant", {{"all_spaces", false},
                {"space_ids", {"spaceabcdef.key"}}, {"permission", "read"}}}}, 201);
        });
        server.Get("/v2/auth/whoami", [](const auto &request, auto &response) {
            const bool restricted = request.get_header_value("Authorization") == "Bearer issued-key";
            Send(response, {{"api", {{"version", "v2"}}}, {"grant", {
                {"restricted", restricted}, {"permission", "read"},
                {"spaces", Json::array({{{"id", "spaceabcdef.key"}, {"permission", "read"}}})}
            }}});
        });
        server.Get("/v2/spaces", [](const auto &request, auto &response) {
            if (request.get_param_value("ids") != "full") {
                Send(response, {}, 400);
                return;
            }
            Send(response, List(Json::array({{{"id", "spaceabcdef.key"}, {"name", "Work"}}})));
        });
        const std::string root = "/v2/spaces/spaceabcdef.key";
        server.Get(root + "/types/task", [](const auto &, auto &response) {
            Send(response, {{"type_settings", {{"property_definitions", Json::array({
                {{"property", "done"}, {"format", "checkbox"}},
                {{"property", "category"}, {"format", "select"}},
                {{"property", "priority"}, {"format", "select"}},
                {{"property", "apps_allowed"}, {"format", "multi_select"}},
                {{"property", "app_title"}, {"format", "multi_select"}},
                {{"property", "project"}, {"format", "text"}}
            })}}}});
        });
        server.Get(root + "/properties/category/options", [](const auto &, auto &response) {
            Send(response, List(Json::array({{{"name", "Research"}, {"color", "blue"}}})));
        });
        server.Get(root + "/properties/priority/options", [](const auto &, auto &response) {
            Send(response, List(Json::array({{{"name", "P1"}, {"color", "red"}}})));
        });
        server.Post(root + "/search", [this](const httplib::Request &request, auto &response) {
            ++searchCalls;
            const auto body = Json::parse(request.body);
            if (request.get_param_value("limit") == "100") {
                if (body.at("fields") != Json::array({"category", "done", "priority", "project"})) {
                    Send(response, {}, 400);
                    return;
                }
                const bool done = body.value("filter", "") == "done = true";
                Send(response, List(Json::array({{{"id", "task1"}, {"name", "Read paper"},
                    {"type", "task"}, {"properties", {{"done", done}, {"project", "Research"}}}}})));
                return;
            }
            const bool searchContract = body.value("type", "") == "task" &&
                body.value("filter", "") == "done = false" &&
                body.at("fields").is_array() && !body.contains("offset") && !body.contains("limit") &&
                request.get_param_value("limit") == "200";
            const auto &fields = body.at("fields");
            if (!searchContract || std::ranges::find(fields, Json("description")) != fields.end()) {
                Send(response, {{"code", "validation_failed"}, {"message", "unknown property keys"}}, 400);
                return;
            }
            const auto offset = request.get_param_value("offset");
            if (invalidPagination) {
                Send(response, List(Json::array(), 0, true));
            } else if (offset == "0") {
                Send(response, List(Json::array({{{"id", "task1"}, {"name", "Read paper"}, {"type", "task"},
                    {"properties", {{"category", {"Research"}}, {"priority", {"P1"}},
                        {"description", "Find the method"}, {"apps_allowed", {"firefox"}}, {"app_title", {"Markov"}}}}}
                }), 0, true));
            } else if (offset == "1") {
                Send(response, List(Json::array({
                    {{"id", "task1"}, {"name", "Read paper"}, {"type", "task"}},
                    {{"id", "task2"}, {"name", "Done"}, {"type", "task"}, {"properties", {{"done", true}}}},
                    {{"id", "note1"}, {"name", "A Note"}, {"type", "note"}, {"properties", {{"done", false}}}},
                    {{"id", "task3"}, {"name", "Summarize"}, {"type", "task"}, {"properties", {{"project", "Research"}}}},
                }), 1));
            } else {
                Send(response, {}, 400);
            }
        });
        server.Get(root + "/objects/task1", [this](const auto &, auto &response) {
            ++pageCalls;
            Send(response, {{"id", "task1"}, {"type", "task"}, {"etag", "abc"},
                {"properties", {{"name", "Read paper"}, {"description", "Find the method"},
                    {"category", {"Research"}}, {"priority", {"P1"}}, {"apps_allowed", {"firefox","zathura"}},
                    {"app_title", {"Markov"}}, {"project", "Research"}}},
                {"blocks", Json::array({
                    {{"id", "b1"}, {"type", "heading_2"}, {"text", "TO-DO"}},
                    {{"id", "b2"}, {"type", "todo"}, {"text", "Read results"}, {"checked", false}},
                    {{"id", "b3"}, {"type", "paragraph"}, {"text", "Compare models"}}
                })}
            });
        });
        port = server.bind_to_any_port("127.0.0.1");
        Check(port > 0, "bind simulated local Anytype");
        thread = std::thread([this] { server.listen_after_bind(); });
        while (!server.is_running()) std::this_thread::sleep_for(1ms);
    }

    ~FakeAnytype() {
        server.stop();
        if (thread.joinable()) thread.join();
    }
};
}

void TestAnytype() {
    FakeAnytype fake;
    std::map<std::string, std::string> secrets{{"api_key", "legacy-key"}, {"default_space_id", "spaceabcdef.key"}};
    Anytype api("http://127.0.0.1:" + std::to_string(fake.port),
        [&](const auto &name) { return secrets[name]; },
        [&](const auto &key, const auto &value) { secrets[key] = value; return true; });
    Check(api.WhoAmI()["grant"]["restricted"] == false, "existing libsecret key works in v2");
    Check(api.LoginChallengeId() == "challenge", "v2 pairing challenge");
    try {
        api.CreateApiKey("challenge", "1111");
        Check(false, "invalid pairing code must fail");
    } catch (const AnytypeError &error) {
        Check(error.Status() == 400 && std::string(error.what()).find("SECRET") == std::string::npos,
              "credential errors are redacted");
    }
    api.CreateApiKey("challenge", "0123");
    Check(secrets["api_key"] == "issued-key" && api.WhoAmI()["grant"]["restricted"] == true,
          "validate, save and enforce key grants");
    Check(api.GetSpaces()["data"][0]["id"] == "spaceabcdef.key", "store full space identifiers");
    try {
        api.SetDefaultSpace("ungranted-space");
        Check(false, "an ungranted space must be refused");
    } catch (const AnytypeError &error) {
        Check(error.Status() == 403, "ungranted space status");
    }
    api.SetDefaultSpace("abcdef");
    const auto tasks = api.GetTasks();
    Check(tasks.size() == 2 && fake.searchCalls == 2 && fake.pageCalls == 0, "paged compact search without N+1 reads");
    Check(tasks[0]["category"]["select"]["color"] == "blue" && tasks[0]["priority"]["name"] == "P1",
          "normalize option names and colors");
    Check(tasks[0]["allowed_titles"][0] == "Markov" && tasks[1]["project"] == "Research", "custom keys");
    Check(api.GetTasks() == tasks && fake.searchCalls == 2, "reuse task cache");
    const auto detail = api.GetPage("task1");
    Check(detail["title"] == "Read paper" && detail["description"] == "Find the method" &&
          detail["markdown"] == "## TO-DO\n- [ ] Read results\nCompare models\n", "read AnyBlock flat document");
    Check(api.GetCategoriesOfTasks()["data"][0]["name"] == "Research", "use category property schema");
    Registry registry;
    api.RegisterTools(registry);
    auto result = registry.Execute("anytype_list_tasks", {{"status", "completed"}});
    Check(result.at("tasks").at(0).at("done") == true, "completed tasks with discovered fields");
    result = registry.Execute("anytype_filter_tasks", {{"project", "Research"}});
    Check(result.at("tasks").at(0).at("done") == false, "filter current project");
    result = registry.Execute("anytype_get_task", {{"id", "task1"}});
    Check(result.at("tasks").at(0).at("content").get<std::string>().contains("Compare models"),
          "read individual task document");
    try {
        api.ExportExchange("spaceabcdef.key", "Chat", "", "Text", "retry");
        Check(false, "must reject read-only export");
    } catch (const AnytypeError &error) {
        Check(error.Status() == 403, "read-only grant");
    }
    fake.invalidPagination = true;
    try {
        api.GetTasks(true);
        Check(false, "inconsistent pagination must fail");
    } catch (const AnytypeError &error) {
        Check(error.Status() == 502, "invalid pagination error");
    }
    fake.offline = true;
    try {
        api.GetPage("task1");
        Check(false, "unavailable API must report failure");
    } catch (const AnytypeError &error) {
        Check(error.Status() == 503, "offline error");
    }
    fake.offline = false;
    fake.expired = true;
    try {
        api.GetPage("task1");
        Check(false, "revoked grant must fail");
    } catch (const AnytypeError &error) {
        Check(error.Status() == 401, "revoked key error");
    }
    Check(fake.versionHeaders == 0, "no obsolete Anytype-Version header");

    httplib::Server old;
    const auto oldPort = old.bind_to_any_port("127.0.0.1");
    Check(oldPort > 0, "bind unsupported API");
    std::jthread listener([&] { old.listen_after_bind(); });
    while (!old.is_running()) std::this_thread::sleep_for(1ms);
    Anytype outdated("http://127.0.0.1:" + std::to_string(oldPort));
    bool unsupported = false;
    try {
        outdated.LoginChallengeId();
    } catch (const AnytypeError &error) {
        unsupported = error.Status() == 501;
    }
    old.stop();
    Check(unsupported, "distinguish unsupported v2 builds");
}
