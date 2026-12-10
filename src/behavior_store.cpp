#include "sqlite.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

using Json = nlohmann::json;

namespace {
void Exec(sqlite3 *db, const char *sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
}

class Transaction {
  public:
    explicit Transaction(sqlite3 *db) : m_Db(db) { Exec(db, "BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (!m_Committed) sqlite3_exec(m_Db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    void Commit() {
        Exec(m_Db, "COMMIT");
        m_Committed = true;
    }
  private:
    sqlite3 *m_Db;
    bool m_Committed = false;
};

class Statement {
  public:
    Statement(sqlite3 *db, const char *sql) : m_Db(db) {
        sqlite3_stmt *stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) Fail();
        m_Stmt.reset(stmt);
    }
    void Bind(int column, std::string_view value) {
        if (sqlite3_bind_text(m_Stmt.get(), column, value.empty() ? "" : value.data(),
                              value.size(), SQLITE_TRANSIENT) != SQLITE_OK) Fail();
    }
    void Bind(int column, double value) {
        if (sqlite3_bind_double(m_Stmt.get(), column, value) != SQLITE_OK) Fail();
    }
    void Bind(int column, std::int64_t value) {
        if (sqlite3_bind_int64(m_Stmt.get(), column, value) != SQLITE_OK) Fail();
    }
    void Bind(int column, int value) { Bind(column, static_cast<std::int64_t>(value)); }
    bool Row() {
        const int code = sqlite3_step(m_Stmt.get());
        if (code != SQLITE_ROW && code != SQLITE_DONE) Fail();
        return code == SQLITE_ROW;
    }
    void Write() {
        if (sqlite3_step(m_Stmt.get()) != SQLITE_DONE) Fail();
        sqlite3_reset(m_Stmt.get());
        sqlite3_clear_bindings(m_Stmt.get());
    }
    std::string Text(int column) const {
        const auto *str = sqlite3_column_text(m_Stmt.get(), column);
        return str ? reinterpret_cast<const char *>(str) : "";
    }
    double Number(int column) const { return sqlite3_column_double(m_Stmt.get(), column); }
    std::int64_t Integer(int column) const { return sqlite3_column_int64(m_Stmt.get(), column); }

  private:
    [[noreturn]] void Fail() const { throw std::runtime_error(sqlite3_errmsg(m_Db)); }
    sqlite3 *m_Db;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> m_Stmt{nullptr, sqlite3_finalize};
};

void PutValue(sqlite3 *db, std::string_view key, const Json &value) {
    Statement put(db, "INSERT INTO behavior_settings(key,value) VALUES(?,?) "
                      "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    put.Bind(1, key);
    put.Bind(2, value.dump(-1, ' ', false, Json::error_handler_t::replace));
    put.Write();
}

void WriteIntervals(sqlite3 *db, const std::vector<BehaviorInterval> &intervals) {
    if (intervals.empty()) return;
    Statement insert(db, "INSERT INTO behavior_observations"
        "(start,end,state,app,subject,project,category,task,relevance,pomodoro) VALUES(?,?,?,?,?,?,?,?,?,?) "
        "ON CONFLICT(start) DO UPDATE SET end=MAX(end,excluded.end)");
    for (const auto &i : intervals) {
        if (i.end <= i.start) continue;
        insert.Bind(1, i.start);
        insert.Bind(2, i.end);
        insert.Bind(3, static_cast<int>(i.state));
        insert.Bind(4, i.activity.app);
        insert.Bind(5, i.activity.subject);
        insert.Bind(6, i.activity.project);
        insert.Bind(7, i.activity.category);
        insert.Bind(8, i.activity.task);
        insert.Bind(9, i.activity.relevance);
        insert.Bind(10, static_cast<int>(i.pomodoro));
        insert.Write();
    }
}

void WriteCounts(Statement &stmt, const std::vector<MarkovCount> &counts) {
    for (const auto &count : counts) {
        stmt.Bind(1, count.context);
        stmt.Bind(2, static_cast<int>(count.from));
        stmt.Bind(3, static_cast<int>(count.to));
        stmt.Bind(4, count.count);
        stmt.Bind(5, count.updatedAt);
        stmt.Write();
    }
}

constexpr auto countSql = "INSERT INTO markov_models(context,from_state,to_state,weight,updated_at) "
    "VALUES(?,?,?,?,?) ON CONFLICT(context,from_state,to_state) DO UPDATE SET "
    "weight=excluded.weight, updated_at=excluded.updated_at";

BehaviorState ReadState(std::int64_t value) {
    return value >= 0 && value < static_cast<std::int64_t>(kBehaviorStates)
        ? static_cast<BehaviorState>(value) : BehaviorState::UNKNOWN;
}

Intervention ReadIntervention(const Statement &row) {
    return {static_cast<InterventionKind>(std::clamp<std::int64_t>(row.Integer(0), 0, 5)),
            row.Number(1), row.Text(2), row.Text(3), row.Text(4), ReadState(row.Integer(5)),
            row.Number(6)};
}
}

// ─────────────────────────────────────
void SQLite::MigrateBehavior() {
    Transaction transaction(m_Db);
    const auto hasColumn = [&](const char *sql, std::string_view name) {
        Statement columns(m_Db, sql);
        while (columns.Row()) {
            if (columns.Text(1) == name) return true;
        }
        return false;
    };
    if (!hasColumn("PRAGMA table_info(focus_log)", "task_category"))
        Exec(m_Db, "ALTER TABLE focus_log ADD COLUMN task_category TEXT DEFAULT ''");
    if (!hasColumn("PRAGMA table_info(recurring_tasks)", "icon"))
        Exec(m_Db, "ALTER TABLE recurring_tasks ADD COLUMN icon TEXT");
    if (!hasColumn("PRAGMA table_info(recurring_tasks)", "color"))
        Exec(m_Db, "ALTER TABLE recurring_tasks ADD COLUMN color TEXT");
    if (!hasColumn("PRAGMA table_info(recurring_tasks)", "updated_at"))
        Exec(m_Db, "ALTER TABLE recurring_tasks ADD COLUMN updated_at REAL");
    Exec(m_Db, R"sql(
        CREATE INDEX IF NOT EXISTS focus_log_end_time ON focus_log(end_time);
        CREATE INDEX IF NOT EXISTS focus_log_start_time ON focus_log(start_time);
        CREATE TABLE IF NOT EXISTS behavior_settings(key TEXT PRIMARY KEY, value TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS behavior_observations(
            start REAL PRIMARY KEY, end REAL NOT NULL, state INTEGER NOT NULL,
            app TEXT NOT NULL, subject TEXT NOT NULL, project TEXT NOT NULL, category TEXT NOT NULL,
            task TEXT NOT NULL, relevance REAL NOT NULL, pomodoro INTEGER NOT NULL);
        CREATE INDEX IF NOT EXISTS behavior_observations_end ON behavior_observations(end);
        CREATE TABLE IF NOT EXISTS behavior_transitions(
            id INTEGER PRIMARY KEY, at REAL NOT NULL, from_state INTEGER NOT NULL,
            to_state INTEGER NOT NULL, time_of_day INTEGER NOT NULL, weekday INTEGER NOT NULL,
            project TEXT NOT NULL, category TEXT NOT NULL, pomodoro INTEGER NOT NULL,
            unusual INTEGER NOT NULL);
        CREATE INDEX IF NOT EXISTS behavior_transitions_at ON behavior_transitions(at);
        CREATE TABLE IF NOT EXISTS markov_models(
            context TEXT NOT NULL, from_state INTEGER NOT NULL, to_state INTEGER NOT NULL,
            weight REAL NOT NULL, updated_at REAL NOT NULL,
            PRIMARY KEY(context,from_state,to_state)) WITHOUT ROWID;
        CREATE TABLE IF NOT EXISTS intervention_log(
            id INTEGER PRIMARY KEY AUTOINCREMENT, kind INTEGER NOT NULL, at REAL NOT NULL,
            task TEXT NOT NULL, category TEXT NOT NULL, activity_key TEXT NOT NULL, state INTEGER NOT NULL,
            confidence REAL NOT NULL, outcome TEXT NOT NULL, outcome_at REAL);
        CREATE INDEX IF NOT EXISTS intervention_log_at ON intervention_log(at);
        CREATE TABLE IF NOT EXISTS intervention_feedback(
            intervention_id INTEGER PRIMARY KEY REFERENCES intervention_log(id) ON DELETE CASCADE,
            action INTEGER NOT NULL, at REAL NOT NULL);
        CREATE INDEX IF NOT EXISTS intervention_feedback_at ON intervention_feedback(at);
    )sql");
    Exec(m_Db, "INSERT OR IGNORE INTO behavior_settings(key,value) VALUES('schema_version','1')");
    transaction.Commit();
    Exec(m_Db, "PRAGMA foreign_keys=ON");
}

Json SQLite::BehaviorValue(const std::string &key) {
    std::lock_guard lock(m_DbMutex);
    Statement query(m_Db, "SELECT value FROM behavior_settings WHERE key=?");
    query.Bind(1, key);
    if (!query.Row()) return nullptr;
    auto value = Json::parse(query.Text(0), nullptr, false);
    return value.is_discarded() ? Json() : value;
}

void SQLite::SetBehaviorValue(const std::string &key, const Json &value) {
    std::lock_guard lock(m_DbMutex);
    PutValue(m_Db, key, value);
}

std::vector<BehaviorInterval> SQLite::RecentBehavior(double now) {
    std::lock_guard lock(m_DbMutex);
    Statement query(m_Db, R"sql(
        SELECT start,end,app,project,category,task,relevance,pomodoro FROM
        (SELECT start,end,app,project,category,task,relevance,pomodoro
         FROM behavior_observations WHERE end>?
         UNION ALL
         SELECT start_time,end_time,COALESCE(app_id,''),'',COALESCE(task_category,''),'',-1,0
         FROM focus_log WHERE end_time>? AND start_time<
             COALESCE((SELECT MIN(start) FROM behavior_observations WHERE end>?),?)
         ORDER BY start DESC LIMIT 4096)
        ORDER BY start
    )sql");
    const double cutoff = now - 3600;
    query.Bind(1, cutoff);
    query.Bind(2, cutoff);
    query.Bind(3, cutoff);
    query.Bind(4, now);
    std::vector<BehaviorInterval> intervals;
    double lastEnd = cutoff;
    while (query.Row()) {
        const double start = std::max(lastEnd, query.Number(0));
        const double end = std::min(now, query.Number(1));
        if (end <= start) continue;
        ActivityContext activity;
        activity.app = query.Text(2);
        activity.project = query.Text(3);
        activity.category = query.Text(4);
        activity.task = query.Text(5);
        activity.relevance = query.Number(6);
        intervals.push_back({start, end, BehaviorState::UNKNOWN, std::move(activity),
                             static_cast<PomodoroPhase>(query.Integer(7))});
        lastEnd = end;
    }
    return intervals;
}

std::vector<MarkovCount> SQLite::LoadMarkovCounts() {
    std::lock_guard lock(m_DbMutex);
    Statement query(m_Db, "SELECT context,from_state,to_state,weight,updated_at FROM markov_models");
    std::vector<MarkovCount> counts;
    while (query.Row()) counts.push_back({query.Text(0), ReadState(query.Integer(1)),
        ReadState(query.Integer(2)), query.Number(3), query.Number(4)});
    return counts;
}

std::vector<BehaviorTransition> SQLite::LoadBehaviorTransitions(double since) {
    std::lock_guard lock(m_DbMutex);
    Statement query(m_Db, "SELECT from_state,to_state,at,time_of_day,weekday,project,category,pomodoro "
                          "FROM behavior_transitions WHERE at>=? ORDER BY at,id");
    query.Bind(1, since);
    std::vector<BehaviorTransition> transitions;
    while (query.Row()) transitions.push_back({ReadState(query.Integer(0)), ReadState(query.Integer(1)),
        query.Number(2), {static_cast<int>(query.Integer(3)), static_cast<int>(query.Integer(4)),
                          query.Text(5), query.Text(6), query.Integer(7) != 0}});
    return transitions;
}

void SQLite::SaveBehavior(const std::vector<BehaviorInterval> &intervals,
                          const std::vector<StoredTransition> &transitions, const Json &baselines) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    WriteIntervals(m_Db, intervals);
    if (!transitions.empty()) {
        Statement event(m_Db, "INSERT INTO behavior_transitions(at,from_state,to_state,time_of_day,"
            "weekday,project,category,pomodoro,unusual) VALUES(?,?,?,?,?,?,?,?,?)");
        Statement count(m_Db, countSql);
        for (const auto &record : transitions) {
            const auto &i = record.transition;
            event.Bind(1, i.at);
            event.Bind(2, static_cast<int>(i.from));
            event.Bind(3, static_cast<int>(i.to));
            event.Bind(4, i.context.timeOfDay);
            event.Bind(5, i.context.weekday);
            event.Bind(6, i.context.project);
            event.Bind(7, i.context.category);
            event.Bind(8, i.context.pomodoro ? 1 : 0);
            event.Bind(9, record.unusual ? 1 : 0);
            event.Write();
            WriteCounts(count, record.counts);
        }
    }
    if (!baselines.is_null()) PutValue(m_Db, "baselines", baselines);
    transaction.Commit();
}

void SQLite::ReplaceMarkovCounts(const std::vector<MarkovCount> &counts, const Json &config,
                                 std::optional<double> since) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Exec(m_Db, "DELETE FROM markov_models; DELETE FROM behavior_settings WHERE key='model_dirty'");

    Statement stmt(m_Db, countSql);
    WriteCounts(stmt, counts);
    if (!config.is_null()) PutValue(m_Db, "config", config);
    if (since) PutValue(m_Db, "model_since", *since);
    transaction.Commit();
}

void SQLite::ClearLearnedBehavior() {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Exec(m_Db, "DELETE FROM behavior_observations; DELETE FROM behavior_transitions;"
               "DELETE FROM markov_models; DELETE FROM intervention_log;"
               "DELETE FROM behavior_settings WHERE key IN ('baselines','task_cache','model_since','model_dirty');");
    transaction.Commit();
    // Also discard the old WAL frames when no other process is reading.
    sqlite3_wal_checkpoint_v2(m_Db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
}

bool SQLite::PruneBehavior(double before) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Statement events(m_Db, "DELETE FROM behavior_transitions WHERE at<?");
    events.Bind(1, before);
    events.Write();
    const bool changed = sqlite3_changes(m_Db) > 0;
    if (changed) PutValue(m_Db, "model_dirty", true);
    Statement observations(m_Db, "DELETE FROM behavior_observations WHERE end<=?");
    observations.Bind(1, before);
    observations.Write();
    Statement interventions(m_Db, "DELETE FROM intervention_log WHERE at<?");
    interventions.Bind(1, before);
    interventions.Write();
    transaction.Commit();
    return changed;
}

std::int64_t SQLite::LogIntervention(const Intervention &item, bool trackOutcome) {
    std::lock_guard lock(m_DbMutex);
    Statement stmt(m_Db, "INSERT INTO intervention_log(kind,at,task,category,activity_key,state,"
        "confidence,outcome) VALUES(?,?,?,?,?,?,?,?)");
    stmt.Bind(1, static_cast<int>(item.kind));
    stmt.Bind(2, item.at);
    stmt.Bind(3, item.task);
    stmt.Bind(4, item.category);
    stmt.Bind(5, item.activityKey);
    stmt.Bind(6, static_cast<int>(item.state));
    stmt.Bind(7, item.confidence);
    stmt.Bind(8, trackOutcome ? "pending" : "not_tracked");
    stmt.Write();
    return sqlite3_last_insert_rowid(m_Db);
}

std::optional<FeedbackRecord> SQLite::RecordFeedback(std::int64_t id, FeedbackAction action,
                                                      double at) {
    std::lock_guard lock(m_DbMutex);
    Statement query(m_Db, "SELECT kind,at,task,category,activity_key,state,confidence "
                          "FROM intervention_log WHERE id=?");
    query.Bind(1, id);
    if (!query.Row()) return std::nullopt;
    const auto intervention = ReadIntervention(query);
    Statement stmt(m_Db, "INSERT OR IGNORE INTO intervention_feedback"
                          "(intervention_id,action,at) VALUES(?,?,?)");
    stmt.Bind(1, id);
    stmt.Bind(2, static_cast<int>(action));
    stmt.Bind(3, at);
    stmt.Write();
    if (sqlite3_changes(m_Db) == 0) return std::nullopt;
    return FeedbackRecord{intervention, action, at};
}

std::vector<Intervention> SQLite::RecentInterventions(double since) {
    std::lock_guard lock(m_DbMutex);
    Statement query(m_Db, "SELECT kind,at,task,category,activity_key,state,confidence "
                          "FROM intervention_log WHERE at>=? ORDER BY at,id");
    query.Bind(1, since);
    std::vector<Intervention> result;
    while (query.Row()) result.push_back(ReadIntervention(query));
    return result;
}

std::vector<FeedbackRecord> SQLite::LoadInterventionFeedback(double since) {
    std::lock_guard lock(m_DbMutex);
    Statement query(m_Db, "SELECT kind,i.at,task,category,activity_key,state,confidence,action,f.at "
        "FROM intervention_feedback f JOIN intervention_log i ON i.id=f.intervention_id "
        "WHERE i.at>=? ORDER BY f.at,i.id");
    query.Bind(1, since);
    std::vector<FeedbackRecord> result;
    while (query.Row()) {
        if (query.Integer(7) >= 0 && query.Integer(7) <= 5)
            result.push_back({ReadIntervention(query), static_cast<FeedbackAction>(query.Integer(7)),
                              query.Number(8)});
    }
    return result;
}

void SQLite::RecordOutcome(std::int64_t id, std::string_view outcome, double at) {
    std::lock_guard lock(m_DbMutex);
    Statement stmt(m_Db, id == 0
        ? "UPDATE intervention_log SET outcome=?,outcome_at=? WHERE outcome='pending' AND ?>=0"
        : "UPDATE intervention_log SET outcome=?,outcome_at=? WHERE outcome='pending' AND id=?");
    stmt.Bind(1, outcome);
    stmt.Bind(2, at);
    stmt.Bind(3, id);
    stmt.Write();
}

Json SQLite::BehaviorHistory(int days) {
    days = std::clamp(days, 1, 30);
    // Calculate civil-day boundaries before querying so intervals crossing midnight are split.
    std::vector<double> starts;
    for (int day = days - 1; day >= 0; --day) starts.push_back(GetLocalDayStartEpoch(day));
    const double now = static_cast<double>(std::time(nullptr));
    std::lock_guard lock(m_DbMutex);
    Json timeline = Json::array(), interventions = Json::array(), daily = Json::array();
    std::array<double, kBehaviorStates> weekly{};
    const double weekStart = GetLocalDayStartEpoch(6);
    {
        Statement query(m_Db, "SELECT start,end,state,app,subject,project,category,relevance "
            "FROM behavior_observations WHERE end>? ORDER BY start DESC LIMIT 400");
        query.Bind(1, starts.front());
        while (query.Row()) timeline.push_back({{"start", query.Number(0)}, {"end", query.Number(1)},
            {"state", kBehaviorNames[static_cast<size_t>(ReadState(query.Integer(2)))]},
            {"app", query.Text(3)}, {"subject", query.Text(4)}, {"project", query.Text(5)},
            {"category", query.Text(6)}, {"relevance", query.Number(7)}});
        std::reverse(timeline.begin(), timeline.end());
    }
    {
        const auto intervalTotals = [&](double low, double high) {
            Statement query(m_Db, "SELECT state,SUM(MIN(end,?)-MAX(start,?)) "
                "FROM behavior_observations WHERE end>? AND start<? GROUP BY state");
            query.Bind(1, high); query.Bind(2, low); query.Bind(3, low); query.Bind(4, high);
            std::array<double, kBehaviorStates> time{};
            while (query.Row()) time[static_cast<size_t>(ReadState(query.Integer(0)))] = query.Number(1);
            return time;
        };
        for (size_t day = 0; day < starts.size(); ++day) {
            const auto end = day + 1 < starts.size() ? starts[day + 1] : now;
            daily.push_back({{"start", starts[day]}, {"seconds", intervalTotals(starts[day], end)}});
        }
        weekly = intervalTotals(weekStart, now);
    }
    {
        Statement query(m_Db, "SELECT i.id,i.kind,i.at,i.category,i.outcome,f.action "
            "FROM intervention_log i LEFT JOIN intervention_feedback f ON i.id=f.intervention_id "
            "WHERE i.at>=? ORDER BY i.at DESC LIMIT 200");
        query.Bind(1, starts.front());
        while (query.Row()) {
            const auto kind = static_cast<InterventionKind>(std::clamp<std::int64_t>(query.Integer(1),0,5));
            const auto action = query.Text(5).empty() ? Json() :
                Json(FeedbackName(static_cast<FeedbackAction>(std::clamp<std::int64_t>(query.Integer(5),0,5))));
            interventions.push_back({{"id", query.Integer(0)}, {"kind", InterventionName(kind)},
                {"at", query.Number(2)}, {"category", query.Text(3)}, {"outcome", query.Text(4)},
                {"feedback", action}});
        }
    }
    Json effectiveness = Json::object();
    {
        Statement query(m_Db, "SELECT outcome,COUNT(*) FROM intervention_log WHERE at>=? GROUP BY outcome");
        query.Bind(1, starts.front());
        while (query.Row()) effectiveness[query.Text(0)] = query.Integer(1);
    }
    return {{"timeline", timeline}, {"daily", daily}, {"week", weekly},
            {"interventions", interventions}, {"outcomes", effectiveness}};
}
