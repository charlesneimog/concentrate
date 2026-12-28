#include "attached_tools.hpp"
#include "concentrate.hpp"
#include "http.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>

namespace {
using Json = nlohmann::json;

void Reply(httplib::Response &res, const Json &data, int status = 200) {
    res.status = status;
    res.set_content(data.dump(-1, ' ', false, Json::error_handler_t::replace), "application/json");
}

template <class Handler>
auto Api(Handler handle) {
    return [handle = std::move(handle)](const httplib::Request &req, httplib::Response &res) {
        try {
            handle(req, res);
        } catch (const AnytypeError &error) {
            Reply(res, {{"error", error.what()}}, error.Status());
        } catch (const Json::exception &) {
            Reply(res, {{"error", "Invalid request data."}}, 400);
        } catch (const std::invalid_argument &error) {
            Reply(res, {{"error", error.what()}}, 400);
        } catch (const std::exception &error) {
            spdlog::warn("Local API request failed: {}", error.what());
            Reply(res, {{"error", "Concentrate could not complete the request."}}, 500);
        }
    };
}

double Now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void ValidateBrowserActivity(const std::string &domain, const std::string &route) {
    static constexpr std::string_view routes[] = {"unknown","feed","reels","explore","direct",
        "profile","publishing","post","shorts","video","search","subscriptions","home","channel"};
    if (domain.empty() || domain.size()>253 ||
        domain.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != domain.npos ||
        std::ranges::find(routes,route) == std::end(routes))
        throw std::invalid_argument("Expected a domain and normalized browser category.");
}

int QueryNumber(const httplib::Request &request, const char *name, int fallback, int maximum) {
    const auto raw = request.get_param_value(name);
    if (raw.empty()) return fallback;
    int number = 0;
    const auto [end, error] = std::from_chars(raw.data(), raw.data() + raw.size(), number);
    if (error != std::errc{} || end != raw.data() + raw.size())
        throw std::invalid_argument(std::string("Invalid query parameter ") + name + ".");
    return std::clamp(number, 1, maximum);
}
}

bool Concentrate::InitServer() {
    m_Server.set_keep_alive_max_count(1);
    m_Server.set_payload_max_length(64 * 1024);
    m_Server.set_read_timeout(5, 0);
    m_Server.set_write_timeout(5, 0);
    m_Server.set_default_headers({{"Content-Security-Policy", "script-src 'self'; connect-src 'self'; frame-ancestors 'none'; object-src 'none'; base-uri 'none'"},
                                  {"X-Content-Type-Options", "nosniff"},
                                  {"Cross-Origin-Opener-Policy", "same-origin"},
                                  {"Cross-Origin-Embedder-Policy", "require-corp"}});
    // cpp-httplib keeps the provider on its request worker. Leave two workers for regular API use.
    m_Server.new_task_queue = [] { return new httplib::ThreadPool(4 + LiveUpdates::kMaxStreams, 8, 32); };
    m_Server.set_pre_routing_handler([local = "localhost:" + std::to_string(m_Port),
                                     loopback = "127.0.0.1:" + std::to_string(m_Port),
                                     port = m_Port](const auto &req, auto &res) {
        const auto host = req.get_header_value("Host");
        const auto origin = req.get_header_value("Origin");
        const bool extension = (req.path == "/api/v1/special_project" || req.path == "/api/v1/browser") &&
            (origin.starts_with("moz-extension://") || origin.starts_with("chrome-extension://"));
        if ((!host.empty() && host != local && host != loopback &&
             !(port == 80 && (host == "localhost" || host == "127.0.0.1"))) ||
            (!origin.empty() && origin != "http://" + host && !extension)) {
            Reply(res, {{"error", "Concentrate serves local requests only."}}, 403);
            return httplib::Server::HandlerResponse::Handled;
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });

    const auto asset = [&](const std::string &route, const std::filesystem::path &file, const char *type) {
        std::ifstream input(m_Root / file, std::ios::binary);
        if (!input) return;
        std::string body((std::istreambuf_iterator<char>(input)), {});
        const auto tag = "\"" + std::to_string(std::hash<std::string>{}(body)) + "\"";
        m_Server.Get(route, [body = std::move(body), tag, type](const auto &req, auto &res) {
            res.set_header("ETag", tag);
            res.set_header("Cache-Control", "no-cache");
            if (req.get_header_value("If-None-Match") == tag) res.status = 304;
            else res.set_content(body, type);
        });
    };
    asset("/", "index.html", "text/html");
    asset("/favicon.svg", "favicon.svg", "image/svg+xml");
    asset("/searxng.png", "searxng.png", "image/png");
    asset("/style.css", "style.css", "text/css");
    asset("/app.js", "app.js", "application/javascript");
    asset("/markdown.js", "markdown.js", "application/javascript");
    asset("/main.js", "main.js", "application/javascript");
    asset("/render/katex.min.css", "render/katex.min.css", "text/css");
    for (const auto *dir : {"api", "core", "modules", "utils", "views", "render", "render/fonts"}) {
        std::error_code error;
        for (const auto &entry : std::filesystem::directory_iterator(m_Root / dir, error)) {
            if (!entry.is_regular_file()) continue;
            const auto path = entry.path().lexically_relative(m_Root);
            if (path.extension() == ".js")
                asset("/" + path.string(), path, "application/javascript");
            else if (path.extension() == ".woff2")
                asset("/" + path.string(), path, "font/woff2");
        }
    }

    m_Server.Get("/api/v1/favicon", [](const httplib::Request &req, httplib::Response &res) {
        if (req.get_header_value("X-Concentrate-Icon") != "1") {
            res.status = 403;
            return;
        }
        res.set_header("Cross-Origin-Resource-Policy", "same-origin");
        res.set_header("Content-Security-Policy", "default-src 'none'; sandbox");
        try {
            auto icon = Http::Favicon(req.get_param_value("host"));
            // Never serve HTML or active SVG as same-origin content.
            const char *type = nullptr;
            if (icon.starts_with(std::string_view("\0\0\1\0", 4))) type = "image/x-icon";
            else if (icon.starts_with("\x89PNG\r\n\x1a\n")) type = "image/png";
            else if (icon.starts_with("GIF89a") || icon.starts_with("GIF87a")) type = "image/gif";
            else if (icon.starts_with("RIFF") && icon.size() >= 12 && icon.compare(8, 4, "WEBP") == 0)
                type = "image/webp";
            if (type) {
                res.set_header("Cache-Control", "private, max-age=604800");
                res.set_content(std::move(icon), type);
                return;
            }
        } catch (const std::exception &) {
            // Icon availability never affects a research request.
        }
        res.set_header("Cache-Control", "private, max-age=600");
        res.status = 204;
    });

    m_Server.Post(R"(/api/v1/ai/([a-z_]+))", Api([this](const httplib::Request &req, auto &res) {
        res.set_header("Cache-Control", "no-store");
        if (req.get_header_value("Content-Type") != "application/json" ||
            req.get_header_value("Host").empty()) {
            Reply(res, {{"error", "Local JSON requests only."}}, 403);
            return;
        }
        const auto action = req.matches[1].str();
        const auto data = Json::parse(req.body);
        if (action == "tools") Reply(res, {{"tools",AttachedTools::List()}});
        else if (action == "call") Reply(res, {{"result",AttachedTools::Call(data)}});
        else if (action == "chat") m_Assistant->Stream(data, res);
        else Reply(res, m_Assistant->Request(action, data));
    }));

    m_Server.Get("/api/v1/stream", [this](const auto &, auto &res) { m_Live.Connect(res); });
    m_Server.Get("/api/v1/live", [this](const auto &, auto &res) { m_Live.Snapshot(res); });
    m_Server.Get("/api/v1/version", [](const auto &, auto &res) {
        Reply(res, {{"version", CONCENTRATE_VERSION}});
    });
    m_Server.Get("/api/v1/current", [this](const auto &, auto &res) { Reply(res, CurrentWindow()); });
    m_Server.Get("/api/v1/settings", [this](const auto &, auto &res) { Reply(res, Settings()); });

    m_Server.Post("/api/v1/anytype/auth/challenges", Api([this](const auto &, auto &res) {
        Reply(res, {{"challenge_id", m_Anytype->LoginChallengeId()}});
    }));
    m_Server.Post("/api/v1/anytype/auth/api_keys", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        m_Anytype->CreateApiKey(body.at("challenge_id").get<std::string>(), body.at("code").get<std::string>());
        RefreshTask(true);
        Reply(res, {{"status", "ok"}});
    }));
    m_Server.Get("/api/v1/anytype/whoami", Api([this](const auto &, auto &res) {
        auto identity = m_Anytype->WhoAmI();
        identity.erase("key");
        Reply(res, identity);
    }));
    m_Server.Get("/api/v1/anytype/spaces", Api([this](const auto &, auto &res) {
        Reply(res, m_Anytype->GetSpaces());
    }));
    m_Server.Get("/api/v1/anytype/tasks_categories", Api([this](const auto &, auto &res) {
        Reply(res, m_Anytype->GetCategoriesOfTasks());
    }));
    m_Server.Post("/api/v1/anytype/space", Api([this](const httplib::Request &req, auto &res) {
        m_Anytype->SetDefaultSpace(Json::parse(req.body).at("space_id").get<std::string>());
        RefreshTask(true);
        Reply(res, {{"status", "ok"}});
    }));
    m_Server.Post("/api/v1/anytype/config", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        m_Anytype->Configure(body.at("api_key").get<std::string>(), body.at("space_id").get<std::string>());
        RefreshTask(true);
        Reply(res, {{"status", "ok"}});
    }));
    m_Server.Get("/api/v1/anytype/tasks", Api([this](const auto &, auto &res) {
        Reply(res, m_Anytype->GetTasks());
    }));
    m_Server.Get("/api/v1/anytype/task", Api([this](const auto &req, auto &res) {
        const auto task = TaskDetail(req.get_param_value("id"));
        Reply(res, task, task.is_null() ? 202 : 200);
    }));
    m_Server.Post("/api/v1/anytype/refresh", Api([this](const auto &, auto &res) {
        m_Anytype->GetTasks(true);
        RefreshTask();
        Reply(res, {{"status", "ok"}});
    }));

    m_Server.Post("/api/v1/task/set_current", Api([this](const httplib::Request &req, auto &res) {
        auto id = Json::parse(req.body).at("id").get<std::string>();
        if (id.size() > 512 || id == "." || id == ".." || id.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") != std::string::npos)
            throw std::invalid_argument("Invalid Anytype task ID.");
        const auto version = SetTask(std::move(id));
        Reply(res, {{"status", "ok"}, {"task_version", version}});
    }));
    m_Server.Post("/api/v1/focus/rules", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        const Json rules = {{"title", body.value("task_title", "")},
            {"allowed_app_ids", body.value("allowed_app_ids", Json::array())},
            {"allowed_titles", body.value("allowed_titles", Json::array())}};
        auto task = std::make_shared<PlannedTask>(PlannedTask::FromTask(rules));
        {
            std::lock_guard lock(m_GlobalMutex);
            m_SQLite->SetBehaviorValue("manual_rules", {{"task", m_TaskId}, {"rules", rules}});
            m_ManualTask = std::move(task);
        }
        InputChanged();
        Reply(res, {{"status", "ok"}});
    }));

    m_Server.Get("/api/v1/history", Api([this](const auto &, auto &res) {
        Reply(res, m_SQLite->FetchHistory());
    }));
    m_Server.Get("/api/v1/events", Api([this](const auto &, auto &res) {
        Reply(res, m_SQLite->FetchEvents());
    }));
    m_Server.Get("/api/v1/focus/today", Api([this](const auto &req, auto &res) {
        const auto summary = m_SQLite->GetFocusSummary(QueryNumber(req, "days", 1, 365));
        Reply(res, {{"focused_seconds", summary.value("focused", 0.0)},
                    {"unfocused_seconds", summary.value("unfocused", 0.0)}});
    }));
    m_Server.Get("/api/v1/focus/today/categories", Api([this](const auto &, auto &res) {
        Reply(res, m_SQLite->GetTodayFocusTimeSummary());
    }));
    m_Server.Get("/api/v1/history/category-time", Api([this](const auto &req, auto &res) {
        Reply(res, m_SQLite->GetCategoryTimeSummary(QueryNumber(req, "days", 30, 365)));
    }));
    m_Server.Get("/api/v1/history/category-focus", Api([this](const auto &req, auto &res) {
        Reply(res, m_SQLite->GetCategoryFocusSplit(QueryNumber(req, "days", 30, 365)));
    }));
    m_Server.Get("/api/v1/focus/category-percentages", Api([this](const auto &req, auto &res) {
        Reply(res, m_SQLite->GetFocusPercentageByCategory(QueryNumber(req, "days", 1, 365)));
    }));
    m_Server.Get("/api/v1/focus/app-usage", Api([this](const auto &req, auto &res) {
        Reply(res, m_SQLite->FetchDailyAppUsageByAppId(QueryNumber(req, "days", 1, 365)));
    }));
    m_Server.Get("/api/v1/daily_activities/today", Api([this](const auto &, auto &res) {
        Reply(res, m_SQLite->GetTodayDailyActivitiesSummary());
    }));
    m_Server.Get("/api/v1/dashboard", Api([this](const auto &, auto &res) {
        const auto summary = m_SQLite->GetFocusSummary(1);
        Json recurring;
        {
            std::lock_guard lock(m_ApiCacheMutex);
            recurring = m_RecurringTasksCache;
        }
        Reply(res, {{"focus", {{"focused_seconds", summary.value("focused", 0.0)},
                               {"unfocused_seconds", summary.value("unfocused", 0.0)}}},
                   {"monitoring", m_SQLite->GetTodayMonitoringTimeSummary()},
                   {"hydration", m_SQLite->GetHydrationSummaryLast24h()},
                   {"categories", m_SQLite->GetFocusPercentageByCategory(1)},
                   {"daily", m_SQLite->GetTodayDailyActivitiesSummary()},
                   {"recurring", std::move(recurring)}});
    }));

    m_Server.Get("/api/v1/task/recurring_tasks", Api([this](const auto &, auto &res) {
        std::lock_guard lock(m_ApiCacheMutex);
        Reply(res, m_RecurringTasksCache);
    }));
    m_Server.Post("/api/v1/task/recurring_tasks", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        const auto name = body.value("name", "");
        const auto apps = body.value("appIds", std::vector<std::string>{});
        const auto titles = body.value("appTitles", std::vector<std::string>{});
        if (name.empty() || (apps.empty() && titles.empty()))
            throw std::invalid_argument("Set a name and at least one application or title rule.");
        m_SQLite->AddRecurringTask(name, apps, titles, body.value("icon", ""), body.value("color", ""));
        RefreshDailyActivities();
        Reply(res, {{"success", true}});
    }));
    m_Server.Delete("/api/v1/task/recurring_tasks", Api([this](const auto &req, auto &res) {
        const auto name = req.get_param_value("name");
        if (name.empty()) throw std::invalid_argument("Set the recurring activity name.");
        m_SQLite->ExcludeRecurringTask(name);
        RefreshDailyActivities();
        Reply(res, {{"success", true}});
    }));

    m_Server.Get("/api/v1/monitoring", [this](const auto &, auto &res) {
        const auto settings = Settings();
        Reply(res, {{"enabled", settings["monitoring_enabled"]}, {"mode", settings["monitoring_mode"]}});
    });
    m_Server.Post("/api/v1/monitoring", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        const bool enabled = body.at("enabled").get<bool>();
        const bool privacy = body.value("privacy_pause", false);
        const auto mode = privacy ? MonitoringMode::PrivacyPause :
                          (enabled ? MonitoringMode::On : MonitoringMode::Off);
        if (!SetMonitoring(mode, body.contains("privacy_pause"))) {
            Reply(res, {{"error", "Use the privacy pause control to resume monitoring."}}, 409);
            return;
        }
        Reply(res, Settings());
    }));
    m_Server.Get("/api/v1/monitoring/summary", Api([this](const auto &, auto &res) {
        Reply(res, m_SQLite->GetTodayMonitoringTimeSummary());
    }));
    m_Server.Get("/api/v1/hydration/summary", Api([this](const auto &, auto &res) {
        Reply(res, m_SQLite->GetHydrationSummaryLast24h());
    }));

    m_Server.Get("/api/v1/pomodoro/state", Api([this](const auto &, auto &res) {
        Reply(res, m_SQLite->GetPomodoroState());
    }));
    m_Server.Post("/api/v1/pomodoro/state", Api([this](const httplib::Request &req, auto &res) {
        auto body = Json::parse(req.body);
        if (!body.is_object()) throw std::invalid_argument("Invalid Pomodoro state.");
        if (!body.contains("updated_at")) body["updated_at"] = Now();
        std::lock_guard lock(m_PomodoroWriteMutex);
        std::string error;
        if (!m_SQLite->SavePomodoroState(body, error))
            throw std::runtime_error("Could not save Pomodoro state.");
        UpdatePomodoro(body);
        Reply(res, {{"success", true}});
    }));
    m_Server.Get("/api/v1/pomodoro/today", Api([this](const auto &, auto &res) {
        auto stats = m_SQLite->GetPomodoroTodayStats();
        stats["focus_minutes"] = static_cast<int>(std::round(stats.value("focus_seconds", 0) / 60.0));
        Reply(res, stats);
    }));
    m_Server.Post("/api/v1/pomodoro/focus/complete", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        std::string error;
        if (!m_SQLite->IncrementPomodoroFocusToday(body.value("focus_seconds", 0), error))
            throw std::invalid_argument(error);
        {
            std::lock_guard lock(m_GlobalMutex);
            ++m_DataVersion;
        }
        InputChanged();
        auto stats = m_SQLite->GetPomodoroTodayStats();
        stats["focus_minutes"] = static_cast<int>(std::round(stats.value("focus_seconds", 0) / 60.0));
        Reply(res, stats);
    }));

    m_Server.Get("/api/v1/behavior/settings", Api([this](const auto &, auto &res) {
        std::lock_guard lock(m_BehaviorMutex);
        Reply(res, m_Adaptive->Config().Json());
    }));
    m_Server.Post("/api/v1/behavior/settings", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        {
            std::lock_guard lock(m_BehaviorMutex);
            const auto config = BehaviorConfig::Parse(body, m_Adaptive->Config());
            const auto steady = std::chrono::duration<double>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            m_Adaptive->ApplyConfig(config, {steady, Now()});
            Reply(res, config.Json());
        }
        m_BehaviorConfigChanged.store(true);
        InputChanged();
    }));
    m_Server.Get("/api/v1/behavior/model", Api([this](const auto &req, auto &res) {
        const int steps = QueryNumber(req, "steps", 1, 8);
        std::optional<BehaviorState> durationState;
        if (req.has_param("duration_state"))
            durationState = static_cast<BehaviorState>(QueryNumber(req, "duration_state", 2,
                                                       static_cast<int>(kPredictiveStates)) - 1);
        const bool occupancy = req.get_param_value("occupancy") == "1";
        std::lock_guard lock(m_BehaviorMutex);
        Reply(res, m_Adaptive->Model(steps, Now(), durationState, occupancy));
    }));
    m_Server.Get("/api/v1/behavior/history", Api([this](const auto &req, auto &res) {
        Reply(res, m_SQLite->BehaviorHistory(QueryNumber(req, "days", 7, 30)));
    }));
    m_Server.Post("/api/v1/behavior/model", Api([this](const httplib::Request &req, auto &res) {
        const auto action = Json::parse(req.body).at("action").get<std::string>();
        {
            std::lock_guard lock(m_BehaviorMutex);
            m_Adaptive->Maintain(action, Now());
            if (action == "delete") ++m_BehaviorGeneration;
        }
        InputChanged();
        Reply(res, {{"status", "ok"}});
    }));
    m_Server.Post("/api/v1/behavior/feedback", Api([this](const httplib::Request &req, auto &res) {
        const auto body = Json::parse(req.body);
        const auto action = ParseFeedback(body.at("action").get<std::string>());
        if (!action) throw std::invalid_argument("Unknown feedback action.");
        bool accepted;
        {
            std::lock_guard lock(m_BehaviorMutex);
            accepted = m_Adaptive->Feedback(body.at("id").get<std::int64_t>(), *action, Now());
        }
        if (accepted) InputChanged();
        Reply(res, {{"accepted", accepted}}, accepted ? 200 : 409);
    }));

    const auto extensionHeaders = [](httplib::Response &res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        res.set_header("Access-Control-Allow-Methods", "POST, OPTIONS");
        res.set_header("Access-Control-Allow-Headers", "Content-Type");
        res.set_header("Access-Control-Max-Age", "86400");
    };
    m_Server.Options("/api/v1/special_project", [extensionHeaders](const auto &, auto &res) {
        extensionHeaders(res);
        res.status = 204;
    });
    m_Server.Options("/api/v1/browser", [extensionHeaders](const auto &, auto &res) {
        extensionHeaders(res);
        res.status = 204;
    });
    m_Server.Post("/api/v1/browser", Api([this,extensionHeaders](const auto &req, auto &res) {
        extensionHeaders(res);
        res.set_header("Cache-Control","no-store");
        if (req.get_header_value("Content-Type") != "application/json" || req.get_header_value("Host").empty())
            throw std::invalid_argument("Expected a local JSON request.");
        const auto data = Json::parse(req.body);
        ValidateBrowserActivity(data.at("domain"),data.at("route"));
        if (m_Mode.load() != MonitoringMode::On) {
            Reply(res,{{"status","paused"}});
            return;
        }
        if (data.contains("id")) {
            m_SQLite->RecordAccess(data);
            Reply(res,{{"status","saved"}});
        } else Reply(res,m_Assistant->BrowserContext(data.at("domain"),data.at("route")));
    }));
    m_Server.Post("/api/v1/behavior/access_feedback", Api([this](const auto &req, auto &res) {
        const auto data = Json::parse(req.body);
        m_SQLite->AccessFeedback(data.at("id"),data.at("feedback"));
        Reply(res,{{"ok",true}});
    }));
    m_Server.Post("/api/v1/special_project", Api([this, extensionHeaders](const httplib::Request &req, auto &res) {
        extensionHeaders(res);
        const auto body = Json::parse(req.body);
        const auto app = body.at("app_id").get<std::string>();
        const bool editor = app == "Neovim";
        const auto title = editor ? body.at("title").get<std::string>() : body.value("route","unknown");
        if (!editor) ValidateBrowserActivity(app,title);
        const bool focus = body.at("focus").get<bool>();
        if (body.value("check_site", false)) {
            Reply(res, {{"restricted", m_Mode.load() == MonitoringMode::On &&
                                       m_Assistant->WebsiteRule(app, true)}});
            return;
        }
        if (title.size() > 1024 || app.empty() || app.size() > 512)
            throw std::invalid_argument("Invalid activity context.");
        {
            std::lock_guard lock(m_GlobalMutex);
            if (m_Mode.load() != MonitoringMode::On) {
                Reply(res, {{"status", "paused"}});
                return;
            }
            if (!editor) {
                const auto at = body.value("at", Now());
                if (at < m_LastBrowserEvent || at < Now()-10 || at > Now()+2) {
                    Reply(res,{{"status","stale"}});
                    return;
                }
                m_LastBrowserEvent = at;
            }
            auto &hint = editor ? m_EditorHint : m_BrowserHint;
            hint = {};
            if (focus) hint = {editor ? title : app, title, -1, {}, Clock::now(), true};
        }
        // Bind the source to the physical window when the scheduler reads the compositor.
        m_FocusDirty.store(true);
        InputChanged();
        Reply(res, {{"status", "ok"}, {"project_name", title},
                    {"check_site", focus && app != "Neovim" && m_Assistant->WebsiteRule(app, false)}});
    }));

    if (!m_Server.bind_to_port("127.0.0.1", static_cast<int>(m_Port))) return false;
    m_ServerThread = std::thread([this] { m_Server.listen_after_bind(); });
    return true;
}
