#pragma once

#include "agent.hpp"
#include "anytype.hpp"
#include "calendar.hpp"
#include "sqlite.hpp"

#include <condition_variable>
#include <deque>
#include <map>
#include <thread>

class Assistant {
  public:
    using Json = nlohmann::json;
    using Loader = std::function<Chat(const ModelOptions &, std::atomic<bool> &)>;
    using WindowAction = std::function<bool(bool close, std::int64_t id)>;

    Assistant(SQLite &db, Anytype &anytype, std::function<void()> wake,
              Loader load = EmbeddedModel::Load, Agenda::Calendar::Services calendar = {});
    ~Assistant();
    void Stop();
    Json Request(const std::string &action, const Json &body);
    void Stream(const Json &body, httplib::Response &response);
    void Observe(const Json &current, const WindowAction &action,
                 const std::function<void(const std::string &)> &notify);
    void PauseMonitoring();
    bool WebsiteRule(const std::string &domain, bool confirm);
    Json BrowserContext(const std::string &domain, const std::string &route);

    static Json EvaluationSchema();
    static void ValidateEvaluation(const Json &data);
    static std::time_t NextRun(const Json &schedule, std::time_t now);

  private:
    using Clock = std::chrono::steady_clock;
    struct Job {
        std::string key;
        Json body;
        Events send;
        bool scheduled = false;
        bool cancelled = false;
    };
    void Run(std::stop_token stop);
    void CheckCancelled() const;
    void Status(const std::string &status);
    void Load(const Json &config);
    void ChatTurn(const Job &job, const Json &config);
    void Draft(const Job &job, const Json &config);
    void ReviewDay(const Job &job, const Json &config);
    Json DayFacts(const std::string &day);
    static std::pair<std::time_t, std::time_t> DayRange(const std::string &day);
    void BeginRun(const Job &job);
    void Record(const std::string &kind, const Json &data);
    void RecordAction(const std::string &action, const Json &arguments, const Json &outcome);
    void EndRun(const std::string &error);
    Chat Traced(Chat model);
    static bool Writes(const std::string &tool);
    Json StudioRequest(const std::string &action, const Json &body);
    Json ProjectStatus(bool all = false);
    Json VisibilityContext();
    void Evaluate(const Job &job, const Json &config);
    Json Assessment(const Json &config, const std::string &name, const std::string &instructions,
                    const Json &context, const Json &schema);
    Json Structured(const Json &config, const std::string &status, const std::string &prompt,
                    const Json &context, const Json &schema, bool direct = false);
    void ConfigureVisibility(bool enabled, const std::string &space);
    void Visibility(const Json &schedule, const Json &config);
    Registry LocalTools(const Json &agent);
    Json Current();
    Json Apply(const std::string &action, const Json &args, bool manual,
               std::int64_t evaluation = 0);
    Json ChangeRule(const std::string &action, const Json &args, bool manual,
                    std::int64_t evaluation);
    bool Notify(const std::string &message);
    void Configure(const std::string &action, const Json &body);
    void Schedule(const std::string &name, bool restore);
    void QueueSchedule(const std::string &name);
    void Cancel(const std::string &key);
    static bool WorkingHours(const Json &schedule);
    static Json Defaults();
    static ModelOptions Options(const Json &config);
    static void ValidateSchedule(const Json &schedule);
    static double Now();

    SQLite &m_Db;
    Anytype &m_Anytype;
    std::function<void()> m_Wake;
    Loader m_Load;
    std::mutex m_Mutex;
    std::condition_variable_any m_Changed;
    Json m_Config;
    Agenda::Calendar m_Calendar;
    Json m_Schedules;
    Json m_Rules;
    Json m_Current = Json::object();
    std::map<std::string, Clock::time_point> m_Deadlines;
    std::map<std::string, Clock::time_point> m_RetryAt;
    std::deque<Job> m_Queue;
    std::string m_Active;
    std::string m_Status = "Idle";
    std::string m_Notice;
    Clock::time_point m_LastNotice{};
    Clock::time_point m_LastRedirect{};
    std::int64_t m_PreviousWindow = -1;
    bool m_Stopped = false;
    bool m_Loaded = false;
    bool m_Unload = false;
    unsigned m_Streams = 0;
    std::atomic<bool> m_Cancelled{false};

    // Only the inference worker accesses the model, its context and the current run.
    std::int64_t m_Run = 0;
    int m_Requests = 0;
    std::map<std::string, int> m_Sent;
    ModelOptions m_Options;
    Chat m_Model;
    std::jthread m_Worker;
};
