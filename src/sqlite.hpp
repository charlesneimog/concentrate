#pragma once

#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include <string>
#include <array>
#include <functional>
#include <mutex>

#include "json.hpp"
#include "common.hpp"
#include "decision.hpp"
#include "semimarkov.hpp"

struct StoredTransition {
    BehaviorTransition transition;
    std::vector<MarkovCount> counts;
    bool unusual = false;
};

struct StoredDuration {
    StateDuration observation;
    std::vector<DurationCount> counts;
};

class SQLite {
  public:
    SQLite(const std::string &db_path);
    ~SQLite();

    void InsertEventNew(const std::string &appId, const std::string &title,
                        const std::string &taskCategory, double start_time, double end_time,
                        double duration, int state);
    bool UpdateEventNew(const std::string &appId, const std::string &title,
                        const std::string &taskCategory, double end_time, double duration,
                        int state);

    void InsertMonitoringSession(double start_time, double end_time, double duration, int state);
    bool UpdateMonitoringSession(double end_time, double duration, int state);
    nlohmann::json GetTodayMonitoringTimeSummary();

    void InsertHydrationResponse(const std::string &answer, double prompted_at,
                   double answered_at);
    nlohmann::json GetHydrationSummaryLast24h();

    bool CreateTask(const nlohmann::json &data, std::string &error);
    bool UpdateTask(const nlohmann::json &data, std::string &error);

    // nlohmann::json FetchTodayFocusSummary();
    nlohmann::json FetchTodayCategorySummary();

    // What I did
    nlohmann::json GetFocusSummary(int days);
    nlohmann::json GetTodayFocusTimeSummary();
    nlohmann::json GetTodayDailyActivitiesSummary();

    // Recurring Tasks
    void AddRecurringTask(const std::string &name, const std::vector<std::string> &appIds,
                          const std::vector<std::string> &appTitles, const std::string &icon = "",
                          const std::string &color = "");
    void UpdateRecurringTask(const std::string &name, const std::vector<std::string> &appIds,
                             const std::vector<std::string> &appTitles,
                             const std::string &icon = "", const std::string &color = "");
    void ExcludeRecurringTask(const std::string &name);
    nlohmann::json FetchRecurringTasks();

    // Anytype
    nlohmann::json FetchEvents(int days = 7, int limit = 2000);
    nlohmann::json FetchTasks();
    nlohmann::json FetchCategories();
    nlohmann::json FetchHistory(int limit = 500);

    // History
    nlohmann::json GetFocusPercentageByCategory(int days);
    nlohmann::json FetchDailyAppUsageByAppId(int days);
    nlohmann::json GetCategoryTimeSummary(int days);
    nlohmann::json GetCategoryFocusSplit(int days);

    // Pomodoro
    nlohmann::json GetPomodoroState();
    bool SavePomodoroState(const nlohmann::json &state, std::string &error);
    nlohmann::json GetPomodoroTodayStats();
    bool IncrementPomodoroFocusToday(int focusSeconds, std::string &error);

    // Adaptive monitoring
    nlohmann::json BehaviorValue(const std::string &key);
    void SetBehaviorValue(const std::string &key, const nlohmann::json &value);
    std::vector<BehaviorInterval> RecentBehavior(double now);
    std::vector<MarkovCount> LoadMarkovCounts();
    std::vector<DurationCount> LoadDurationCounts();
    void ReplayBehaviorTransitions(double since, const std::function<void(const BehaviorTransition &)> &visit);
    void ReplayStateDurations(double since, const std::function<void(const StateDuration &)> &visit);
    void SaveBehavior(const std::vector<BehaviorInterval> &intervals,
                      const std::vector<StoredTransition> &transitions,
                      const std::vector<StoredDuration> &durations,
                      const nlohmann::json &baselines);
    void ReplaceModels(const std::vector<MarkovCount> &transitions,
                       const std::vector<DurationCount> &durations,
                       const nlohmann::json &config = nullptr,
                       std::optional<double> since = std::nullopt);
    void ReplaceDurationModel(const std::vector<DurationCount> &counts);
    void ClearLearnedBehavior();
    bool PruneBehavior(double before);
    std::int64_t LogIntervention(const Intervention &intervention, bool trackOutcome);
    std::optional<FeedbackRecord> RecordFeedback(std::int64_t id, FeedbackAction action, double at);
    std::vector<Intervention> RecentInterventions(double since);
    std::vector<FeedbackRecord> LoadInterventionFeedback(double since);
    void RecordOutcome(std::int64_t id, std::string_view outcome, double at);
    nlohmann::json BehaviorHistory(int days);

    // Local assistant
    using Json = nlohmann::json;
    std::int64_t CreateConversation(const std::string &title, const std::string &model, const Json &agent);
    void EditConversation(std::int64_t id, const std::string &title, bool remove);
    void SaveTurn(std::int64_t id, const std::string &prompt, const std::string &answer,
                  const Json &metadata, const Json &tools);
    Json Conversations(const std::string &query, int limit, int offset, std::int64_t id = 0);
    Json ExportExchange(std::int64_t id, const std::string &space, std::int64_t through);
    void MarkExported(std::int64_t id, const std::string &space, std::int64_t message, const std::string &object);
    Json Messages(std::int64_t id, int limit, int offset, bool details);
    Json FocusCategories(double from, double to);
    Json Activity(double from, double to, int limit);
    Json Accountability(double from, double to);
    Json AccessContext(const std::string &domain, const std::string &route, const std::string &task);
    void RecordAccess(const Json &event);
    void AccessFeedback(const std::string &id, const std::string &feedback);
    void ObserveTask(const std::string &space, const Json &task);
    Json Evaluations(int limit, int offset, const std::string &schedule = {});
    Json VisibilityPlan(const std::string &day, const std::string &space);
    std::int64_t SaveEvaluation(const Json &evaluation);
    void EvaluationFeedback(std::int64_t id, const std::string &feedback);
    void RecordActions(std::int64_t id, const Json &actions, const std::string &error);
    Json AssistantValue(const std::string &key);
    void SaveAssistantValue(const std::string &key, const Json &value, const Json &audit = nullptr);
    Json AssistantAudit(int offset);

    // Activity log: one run per chat turn or scheduled job, with its prompts, replies and actions.
    std::int64_t StartRun(const std::string &source, const std::string &title, std::int64_t conversation);
    void AddRunStep(std::int64_t run, const std::string &kind, const Json &data);
    void FinishRun(std::int64_t run, const std::string &model, const std::string &error);
    Json Runs(int limit, int offset, bool actionsOnly);
    Json RunSteps(std::int64_t run);
    void ClearRuns();

    // Recorded work on the planned task, grouped by editor project and task title.
    Json ProjectWork(double from, double to);
    // Hourly focus and the longest windows of one day.
    Json DayActivity(double from, double to);
    Json DayActions(double from, double to);
    Json DayReview(const std::string &day);
    bool ReadsAreProtected() const { return sqlite3_db_readonly(m_Read, "main") == 1; }
    std::int64_t SavePost(const Json &post);
    void DeletePost(std::int64_t id);
    Json Posts();

    SQLite(const SQLite &) = delete;

  private:
    // Returns Unix epoch seconds (UTC) for local midnight N days ago.
    // days = 0 -> today at 00:00 local time
    // days = 1 -> yesterday at 00:00 local time
    double GetLocalDayStartEpoch(int days);

    void Init();
    void MigrateBehavior();
    void MigrateAssistant();
    bool m_ChatSearch = false;
    void PrepareStatements();
    void UpsertCategory(const std::string &category, const nlohmann::json &allowedAppIds,
                        const nlohmann::json &allowedTitles);
    void ExecIgnoringErrors(const std::string &sql);

  private:
    sqlite3 *m_Db;
    // Everything the model can read comes through this connection, which cannot write.
    sqlite3 *m_Read = nullptr;
    std::mutex m_DbMutex;
    std::string m_DbPath;
    JsonParse m_JsonParse;

    sqlite3_stmt *m_InsertEventStmt = nullptr;
    sqlite3_stmt *m_UpdateEventStmt = nullptr;

    sqlite3_stmt *m_InsertMonitoringStmt = nullptr;
    sqlite3_stmt *m_UpdateMonitoringStmt = nullptr;

    // Small deterministic lookaside buffer to reduce heap churn.
    static constexpr int kLookasideSlotSize = 128;
    static constexpr int kLookasideSlotCount = 256; // 32 KiB
    std::array<unsigned char, kLookasideSlotSize * kLookasideSlotCount> m_Lookaside{};
};
