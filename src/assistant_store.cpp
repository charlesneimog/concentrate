#include "sqlite.hpp"
#include "secrets.hpp"
#include "sqlite_statement.hpp"

#include <chrono>

using Json = nlohmann::json;

namespace {
double Now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string Dump(const Json &data) {
    return data.dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::string ChatText(const std::string &text) {
    return Secrets::Sensitive(text) ? "[credential omitted]" : text;
}

void Audit(sqlite3 *db, const Json &entry) {
    Statement row(db, "INSERT INTO ai_audit(at,entry) VALUES(?,?)");
    row.Bind(1, Now());
    row.Bind(2, Dump(entry));
    row.Write();
}
}

void SQLite::MigrateAssistant() {
    Transaction transaction(m_Db);
    Exec(m_Db, R"sql(
        CREATE TABLE IF NOT EXISTS ai_conversations(
            id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT NOT NULL,
            created_at REAL NOT NULL, updated_at REAL NOT NULL, model TEXT NOT NULL,
            agent_configuration TEXT NOT NULL, archived INTEGER NOT NULL DEFAULT 0);
        CREATE INDEX IF NOT EXISTS ai_recent ON ai_conversations(updated_at DESC);
        CREATE TABLE IF NOT EXISTS ai_messages(
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            conversation_id INTEGER NOT NULL REFERENCES ai_conversations(id) ON DELETE CASCADE,
            role TEXT NOT NULL, content TEXT NOT NULL, created_at REAL NOT NULL, metadata TEXT NOT NULL);
        CREATE INDEX IF NOT EXISTS ai_thread ON ai_messages(conversation_id,id);
        CREATE TABLE IF NOT EXISTS ai_tools(
            id INTEGER PRIMARY KEY, message_id INTEGER NOT NULL REFERENCES ai_messages(id) ON DELETE CASCADE,
            tool_name TEXT NOT NULL, arguments TEXT NOT NULL, result TEXT NOT NULL,
            status TEXT NOT NULL, created_at REAL NOT NULL);
        CREATE INDEX IF NOT EXISTS ai_tool_message ON ai_tools(message_id);
        CREATE TABLE IF NOT EXISTS ai_exports(
            conversation_id INTEGER NOT NULL REFERENCES ai_conversations(id) ON DELETE CASCADE,
            space TEXT NOT NULL, object TEXT NOT NULL DEFAULT '', through INTEGER NOT NULL DEFAULT 0,
            replay TEXT NOT NULL, PRIMARY KEY(conversation_id,space));
        CREATE TABLE IF NOT EXISTS ai_settings(key TEXT PRIMARY KEY,value TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS ai_audit(id INTEGER PRIMARY KEY,at REAL NOT NULL,entry TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS ai_evaluations(
            id INTEGER PRIMARY KEY, schedule TEXT NOT NULL, at REAL NOT NULL,
            assessment TEXT NOT NULL, executed TEXT NOT NULL DEFAULT '[]',
            error TEXT NOT NULL DEFAULT '', feedback TEXT NOT NULL DEFAULT '');
        CREATE INDEX IF NOT EXISTS ai_schedule_history ON ai_evaluations(schedule,id DESC);
        CREATE TABLE IF NOT EXISTS ai_runs(
            id INTEGER PRIMARY KEY AUTOINCREMENT, at REAL NOT NULL, finished REAL,
            source TEXT NOT NULL, title TEXT NOT NULL, model TEXT NOT NULL DEFAULT '',
            status TEXT NOT NULL DEFAULT 'running', error TEXT NOT NULL DEFAULT '',
            conversation_id INTEGER REFERENCES ai_conversations(id) ON DELETE CASCADE);
        CREATE INDEX IF NOT EXISTS ai_run_conversation ON ai_runs(conversation_id);
        CREATE TABLE IF NOT EXISTS ai_steps(
            id INTEGER PRIMARY KEY, run_id INTEGER NOT NULL REFERENCES ai_runs(id) ON DELETE CASCADE,
            at REAL NOT NULL, kind TEXT NOT NULL, data TEXT NOT NULL);
        CREATE INDEX IF NOT EXISTS ai_run_steps ON ai_steps(run_id,id);
        UPDATE ai_runs SET status='interrupted',finished=at WHERE status='running';
        CREATE TABLE IF NOT EXISTS ai_posts(
            id INTEGER PRIMARY KEY AUTOINCREMENT, created_at REAL NOT NULL, updated_at REAL NOT NULL,
            status TEXT NOT NULL, posted_at REAL, data TEXT NOT NULL);
    )sql");
    m_ChatSearch = sqlite3_compileoption_used("ENABLE_FTS5");
    if (m_ChatSearch) {
        Statement exists(m_Db, "SELECT 1 FROM sqlite_master WHERE name='ai_search'");
        const bool rebuild = !exists.Row();
        Exec(m_Db, R"sql(
            CREATE VIRTUAL TABLE IF NOT EXISTS ai_search USING fts5(
                content, content='ai_messages', content_rowid='id');
            CREATE TRIGGER IF NOT EXISTS ai_index_message AFTER INSERT ON ai_messages BEGIN
                INSERT INTO ai_search(rowid,content) VALUES(new.id,new.content);
            END;
            CREATE TRIGGER IF NOT EXISTS ai_unindex_message AFTER DELETE ON ai_messages BEGIN
                INSERT INTO ai_search(ai_search,rowid,content) VALUES('delete',old.id,old.content);
            END;
        )sql");
        if (rebuild) Exec(m_Db, "INSERT INTO ai_search(ai_search) VALUES('rebuild')");
    }
    transaction.Commit();
}

std::int64_t SQLite::CreateConversation(const std::string &title, const std::string &model,
                                        const Json &agent) {
    std::lock_guard lock(m_DbMutex);
    Statement row(
        m_Db, "INSERT INTO ai_conversations(title,created_at,updated_at,model,agent_configuration)"
              " VALUES(?1,?2,?2,?3,?4)");
    row.Bind(1, ChatText(title));
    row.Bind(2, Now());
    row.Bind(3, model);
    row.Bind(4, Dump(agent));
    row.Write();
    return sqlite3_last_insert_rowid(m_Db);
}

void SQLite::EditConversation(std::int64_t id, const std::string &title, bool remove) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Statement row(m_Db, remove ? "DELETE FROM ai_conversations WHERE id=?"
                               : "UPDATE ai_conversations SET title=?2,updated_at=?3 WHERE id=?1");
    row.Bind(1, id);
    if (!remove) {
        row.Bind(2, ChatText(title));
        row.Bind(3, Now());
    }
    row.Write();
    if (!sqlite3_changes(m_Db)) throw std::invalid_argument("Conversation not found.");
    Audit(m_Db, {{"action", remove ? "delete" : "rename"}, {"conversation", id}});
    transaction.Commit();
}

void SQLite::SaveTurn(std::int64_t id, const std::string &prompt, const std::string &answer,
                      const Json &metadata, const Json &tools) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    const auto now = Now();
    Statement update(
        m_Db, "UPDATE ai_conversations SET updated_at=?,model=?,agent_configuration=? WHERE id=?");
    update.Bind(1, now);
    update.Bind(2, metadata.at("model").get<std::string>());
    update.Bind(3, Dump(metadata.at("agent")));
    update.Bind(4, id);
    update.Write();
    if (!sqlite3_changes(m_Db)) throw std::invalid_argument("Conversation not found.");
    Statement row(m_Db, "INSERT INTO ai_messages(conversation_id,role,content,created_at,metadata) "
                        "VALUES(?,?,?,?,?)");
    for (bool user : {true, false}) {
        row.Bind(1, id);
        row.Bind(2, user ? "user" : "assistant");
        row.Bind(3, ChatText(user ? prompt : answer));
        row.Bind(4, user ? metadata.value("started", now) : now);
        row.Bind(5, Dump(metadata));
        row.Write();
    }
    const std::int64_t message = sqlite3_last_insert_rowid(m_Db);
    Statement tool(m_Db,
                   "INSERT INTO ai_tools(message_id,tool_name,arguments,result,status,created_at) "
                   "VALUES(?,?,?,?,?,?)");
    for (const auto &item : tools) {
        tool.Bind(1, message);
        tool.Bind(2, ChatText(item.at("tool").get<std::string>()));
        for (const auto &[column, field] : {std::pair{3, "arguments"}, std::pair{4, "result"}}) {
            const auto text = Dump(item.at(field));
            tool.Bind(column, Secrets::Sensitive(text) ? Dump("[credential omitted]") : text);
        }
        tool.Bind(5, item.at("state").get<std::string>());
        tool.Bind(6, item.value("at", now));
        tool.Write();
    }
    transaction.Commit();
}

Json SQLite::Conversations(const std::string &query, int limit, int offset, std::int64_t id) {
    std::lock_guard lock(m_DbMutex);
    std::string sql =
        "SELECT c.id,c.title,c.created_at,c.updated_at,c.model,c.agent_configuration,c.archived,";
    if (query.empty()) {
        sql += "(SELECT substr(content,1,200) FROM ai_messages WHERE conversation_id=c.id ORDER BY "
               "id DESC LIMIT 1)"
               " FROM ai_conversations c WHERE (?1=0 OR c.id=?1)";
    } else {
        sql += "hits.excerpt FROM ai_conversations c LEFT JOIN (";
        sql += m_ChatSearch
                   ? "SELECT m.conversation_id,substr(snippet(ai_search,0,'','','…',24),1,360) "
                     "excerpt "
                     "FROM ai_search "
                     "JOIN ai_messages m ON m.id=ai_search.rowid WHERE ai_search MATCH ?2"
                   : "SELECT "
                     "conversation_id,substr(content,max(1,instr(lower(content),lower(?2))"
                     "-60),240) excerpt "
                     "FROM ai_messages WHERE instr(lower(content),lower(?2))>0";
        sql += ") hits ON hits.conversation_id=c.id WHERE hits.excerpt IS NOT NULL OR "
               "instr(lower(c.title),lower(?1))>0 GROUP BY c.id";
    }
    sql += " ORDER BY c.updated_at DESC,c.id DESC LIMIT ?3 OFFSET ?4";
    Statement rows(m_Read, sql.c_str());
    if (query.empty())
        rows.Bind(1, id);
    else {
        std::string phrase = "\"";
        for (char ch : query) {
            if (ch == '"') phrase += '"';
            phrase += ch;
        }
        rows.Bind(1, query);
        rows.Bind(2, m_ChatSearch ? phrase + "\"*" : query);
    }
    rows.Bind(3, limit);
    rows.Bind(4, offset);
    auto result = Json::array();
    while (rows.Row())
        result.push_back({{"id", rows.Integer(0)},
                          {"title", rows.Text(1)},
                          {"created_at", rows.Number(2)},
                          {"updated_at", rows.Number(3)},
                          {"model", rows.Text(4)},
                          {"agent", Json::parse(rows.Text(5))},
                          {"archived", bool(rows.Integer(6))},
                          {"excerpt", rows.Text(7)}});
    return result;
}

Json SQLite::Messages(std::int64_t id, int limit, int offset, bool details) {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, "SELECT id,role,content,created_at,metadata FROM ai_messages WHERE "
                         "conversation_id=? ORDER BY id DESC LIMIT ? OFFSET ?");
    rows.Bind(1, id);
    rows.Bind(2, limit);
    rows.Bind(3, offset);
    auto result = Json::array();
    while (rows.Row()) {
        Json message = {{"id", rows.Integer(0)},
                        {"role", rows.Text(1)},
                        {"content", rows.Text(2)},
                        {"created_at", rows.Number(3)},
                        {"metadata", Json::parse(rows.Text(4))}};
        if (details && rows.Text(1) == "assistant") {
            Statement tools(m_Read, "SELECT tool_name,arguments,result,status,created_at FROM "
                                  "ai_tools WHERE message_id=? ORDER BY id");
            tools.Bind(1, rows.Integer(0));
            while (tools.Row())
                message["tools"].push_back({{"tool", tools.Text(0)},
                                            {"arguments", Json::parse(tools.Text(1))},
                                            {"result", Json::parse(tools.Text(2))},
                                            {"state", tools.Text(3)},
                                            {"at", tools.Number(4)}});
        }
        result.push_back(std::move(message));
    }
    std::reverse(result.begin(), result.end());
    return result;
}

// Compact chat context. Never select window titles, app IDs (which may be
// domains), or routes. Only count observed intervals inside the requested window.
Json SQLite::FocusCategories(double from, double to) {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, R"sql(
        WITH intervals AS (
            SELECT substr(task_category,1,64) AS category, state,
                   min(end_time,?2)-max(start_time,?1) AS seconds
            FROM focus_log WHERE end_time>?1 AND start_time<?2
                AND end_time>start_time AND state IN (1,2,5)
        )
        SELECT category, round(sum(seconds) FILTER (WHERE state=1)),
               round(sum(seconds) FILTER (WHERE state=2)),
               round(sum(seconds) FILTER (WHERE state=5))
        FROM intervals GROUP BY category ORDER BY sum(seconds) DESC, category
    )sql");
    rows.Bind(1, from);
    rows.Bind(2, to);
    Json categories = Json::array();
    int focused = 0, unfocused = 0, unknown = 0;
    while (rows.Row()) {
        auto name = rows.Text(0);
        if (categories.size() < 8 && !Secrets::Sensitive(name)) {
            categories.push_back({{"category", name}, {"focused_s", rows.Integer(1)},
                                  {"unfocused_s", rows.Integer(2)}, {"unknown_s", rows.Integer(3)}});
        } else {
            focused += rows.Integer(1);
            unfocused += rows.Integer(2);
            unknown += rows.Integer(3);
        }
    }
    if (focused || unfocused || unknown)
        categories.push_back({{"category", "Remaining categories"}, {"focused_s", focused},
                              {"unfocused_s", unfocused}, {"unknown_s", unknown}});
    return categories;
}

Json SQLite::Activity(double from, double to, int limit) {
    std::lock_guard lock(m_DbMutex);
    Json data = {{"from", from},
                 {"to", to},
                 {"events", Json::array()},
                 {"sessions", Json::array()},
                 {"applications", Json::array()},
                 {"websites", Json::array()},
                 {"idle_seconds", 0.0}};
    auto range = [&](Statement &row) {
        row.Bind(1, from);
        row.Bind(2, to);
        row.Bind(3, limit);
    };
    Statement events(m_Read, R"sql(
        SELECT app_id,substr(title,1,240),task_category,state,max(start_time,?1),min(end_time,?2)
        FROM focus_log WHERE end_time>?1 AND start_time<?2
        ORDER BY end_time DESC LIMIT ?3
    )sql");
    range(events);
    while (events.Row())
        data["events"].push_back({{"app", events.Text(0)},
                                  {"title", events.Text(1)},
                                  {"category", events.Text(2)},
                                  {"focus_state", events.Integer(3)},
                                  {"start", events.Number(4)},
                                  {"seconds", events.Number(5) - events.Number(4)}});
    // The focus log substitutes browser subjects for app IDs. Behavior observations preserve both.
    for (bool sites : {false, true}) {
        Statement usage(
            m_Read,
            sites
                ? "SELECT subject,sum(min(end,?2)-max(start,?1)) AS seconds,route FROM "
                  "behavior_observations "
                  "WHERE end>?1 AND start<?2 AND subject<>'' GROUP BY subject,route ORDER BY seconds "
                  "DESC LIMIT ?3"
                : "SELECT app,sum(min(end,?2)-max(start,?1)) AS seconds FROM behavior_observations "
                  "WHERE end>?1 AND start<?2 AND app<>'' GROUP BY app ORDER BY seconds DESC LIMIT "
                  "?3");
        range(usage);
        while (usage.Row()) {
            Json entry = {{"name", usage.Text(0)}, {"seconds", usage.Number(1)}};
            if (sites) entry["route"] = usage.Text(2);
            data[sites ? "websites" : "applications"].push_back(entry);
        }
    }
    Statement idle(m_Read, "SELECT sum(min(end,?2)-max(start,?1)) FROM behavior_observations WHERE "
                         "end>?1 AND start<?2 AND state=?3");
    idle.Bind(1, from);
    idle.Bind(2, to);
    idle.Bind(3, static_cast<int>(BehaviorState::IDLE));
    if (idle.Row()) data["idle_seconds"] = idle.Number(0);
    Statement sessions(m_Read,
                       "SELECT max(start,?1),min(end,?2),project,task FROM behavior_observations "
                       "WHERE end>?1 AND start<?2 AND pomodoro=1 ORDER BY end DESC LIMIT ?3");
    range(sessions);
    while (sessions.Row())
        data["sessions"].push_back({{"from", sessions.Number(0)},
                                    {"to", sessions.Number(1)},
                                    {"project", sessions.Text(2)},
                                    {"task", sessions.Text(3)}});
    return data;
}

Json SQLite::AssistantValue(const std::string &key) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Read, "SELECT value FROM ai_settings WHERE key=?");
    row.Bind(1, key);
    if (row.Row()) return Json::parse(row.Text(0));
    return nullptr;
}

void SQLite::SaveAssistantValue(const std::string &key, const Json &value, const Json &audit) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Statement row(m_Db, "INSERT INTO ai_settings(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE "
                        "SET value=excluded.value");
    row.Bind(1, key);
    row.Bind(2, Dump(value));
    row.Write();
    if (!audit.is_null()) Audit(m_Db, audit);
    transaction.Commit();
}

Json SQLite::AssistantAudit(int offset) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Read, "SELECT at,entry FROM ai_audit ORDER BY id DESC LIMIT 25 OFFSET ?");
    row.Bind(1, offset);
    auto result = Json::array();
    while (row.Row())
        result.push_back({{"at", row.Number(0)}, {"entry", Json::parse(row.Text(1))}});
    return result;
}

std::int64_t SQLite::SaveEvaluation(const Json &evaluation) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Db, "INSERT INTO ai_evaluations(schedule,at,assessment,error) VALUES(?,?,?,?)");
    row.Bind(1, evaluation.at("schedule").get<std::string>());
    row.Bind(2, Now());
    row.Bind(3, Dump(evaluation));
    row.Bind(4, evaluation.value("error", ""));
    row.Write();
    return sqlite3_last_insert_rowid(m_Db);
}

void SQLite::RecordActions(std::int64_t id, const Json &actions, const std::string &error) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Db, "UPDATE ai_evaluations SET executed=?,error=? WHERE id=?");
    row.Bind(1, Dump(actions));
    row.Bind(2, error);
    row.Bind(3, id);
    row.Write();
}

void SQLite::EvaluationFeedback(std::int64_t id, const std::string &feedback) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Db, "UPDATE ai_evaluations SET feedback=? WHERE id=?");
    row.Bind(1, feedback);
    row.Bind(2, id);
    row.Write();
}

Json SQLite::VisibilityPlan(const std::string &day, const std::string &space) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Read, R"sql(
        SELECT id,assessment,executed FROM ai_evaluations WHERE schedule='visibility_07'
        AND json_extract(assessment,'$.day')=? AND json_extract(assessment,'$.space')=?
        AND json_type(assessment,'$.tasks')='array' ORDER BY id DESC LIMIT 1
    )sql");
    row.Bind(1, day);
    row.Bind(2, space);
    if (!row.Row()) return nullptr;
    auto plan = Json::parse(row.Text(1));
    plan["id"] = row.Integer(0);
    plan["executed"] = Json::parse(row.Text(2));
    return plan;
}

Json SQLite::Evaluations(int limit, int offset, const std::string &schedule) {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, "SELECT id,at,assessment,executed,error,feedback FROM ai_evaluations "
                         "WHERE (?1='' OR schedule=?1) ORDER BY id DESC LIMIT ?2 OFFSET ?3");
    rows.Bind(1, schedule);
    rows.Bind(2, limit);
    rows.Bind(3, offset);
    auto result = Json::array();
    while (rows.Row()) {
        auto entry = Json::parse(rows.Text(2));
        entry["id"] = rows.Integer(0);
        entry["at"] = rows.Number(1);
        entry["executed"] = Json::parse(rows.Text(3));
        entry["error"] = rows.Text(4);
        entry["feedback"] = rows.Text(5);
        result.push_back(std::move(entry));
    }
    return result;
}

// Resume at the first completed exchange after the saved cursor, even across restarts.
Json SQLite::ExportExchange(std::int64_t id, const std::string &space, std::int64_t through) {
    std::lock_guard lock(m_DbMutex);
    Statement start(m_Db, "INSERT OR IGNORE INTO ai_exports(conversation_id,space,replay) "
                          "SELECT id,?,hex(randomblob(16)) FROM ai_conversations WHERE id=?");
    start.Bind(1, space);
    start.Bind(2, id);
    start.Write();
    Statement row(m_Db, R"sql(
        SELECT c.title,e.object,e.replay,m.id,m.content,m.metadata,m.role
        FROM ai_conversations c JOIN ai_exports e ON e.conversation_id=c.id
        JOIN ai_messages m ON m.conversation_id=c.id
        WHERE c.id=? AND e.space=? AND m.id>e.through AND m.id<=? ORDER BY m.id
    )sql");
    row.Bind(1, id);
    row.Bind(2, space);
    row.Bind(3, through);
    std::string user;
    while (row.Row()) {
        if (Json::parse(row.Text(5)).contains("error")) continue;
        if (row.Text(6) == "user")
            user = row.Text(4);
        else if (!user.empty())
            return {{"title", row.Text(0)},
                    {"object", row.Text(1)},
                    {"message", row.Integer(3)},
                    {"replay", row.Text(2) + "-" + std::to_string(row.Integer(3))},
                    {"markdown", "**You**\n\n" + user + "\n\n**Assistant**\n\n" + row.Text(4)}};
    }
    return nullptr;
}

void SQLite::MarkExported(std::int64_t id, const std::string &space, std::int64_t message,
                          const std::string &object) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Statement row(m_Db, "UPDATE ai_exports SET object=?,through=max(through,?) WHERE "
                        "conversation_id=? AND space=?");
    row.Bind(1, object);
    row.Bind(2, message);
    row.Bind(3, id);
    row.Bind(4, space);
    row.Write();
    Audit(m_Db, {{"action", "anytype_export"},
                 {"conversation", id},
                 {"through", message},
                 {"space", space}});
    transaction.Commit();
}

// Only the normalized category and the decision cross the extension boundary.
// Updating a pending attempt keeps its original timestamp, task and assessment.
void SQLite::RecordAccess(const Json &event) {
    const auto text = [&](const char *key) { return event.value(key, ""); };
    const auto level = event.at("level").get<int>();
    const auto seconds = event.value("seconds", 0);
    const auto at = event.at("at").get<double>();
    const auto intent = text("intention"), reason = text("reason");
    const auto id = text("id"), task = text("task");
    if (id.empty() || id.size() > 80 || task.size() > 512 ||
        id.find_first_not_of("0123456789abcdef-") != id.npos ||
        task.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-_") != task.npos ||
        level < 0 || level > 4 || seconds < 0 || seconds > 14400 ||
        at > Now() + 30 || at < Now() - 86400 * 7 ||
        (reason != "policy" && reason != "focus" && reason != "repeated" && reason != "scheduled" &&
         reason != "expired" && reason != "authorized_rule") ||
        (intent != "" && intent != "promotion" && intent != "research" && intent != "communication" &&
         intent != "break" && intent != "entertainment" && intent != "other"))
        throw std::invalid_argument("Invalid access decision.");
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Db, R"sql(
        INSERT INTO browser_interventions(id,at,domain,route,level,task,reason,intention,
            abandoned,granted_seconds,overridden,evaluation)
        VALUES(?,?,?,?,?,?,?,?,?,?,?,NULLIF(?,0))
        ON CONFLICT(id) DO UPDATE SET intention=excluded.intention,abandoned=excluded.abandoned,
            granted_seconds=excluded.granted_seconds,overridden=excluded.overridden
        WHERE browser_interventions.abandoned=0 AND browser_interventions.granted_seconds=0
    )sql");
    row.Bind(1,id); row.Bind(2,at); row.Bind(3,text("domain")); row.Bind(4,text("route"));
    row.Bind(5,level); row.Bind(6,task); row.Bind(7,reason); row.Bind(8,intent);
    row.Bind(9,int(event.value("abandoned",false))); row.Bind(10,seconds);
    row.Bind(11,int(event.value("override",false))); row.Bind(12,event.value("evaluation",std::int64_t{}));
    row.Write();
}

void SQLite::AccessFeedback(const std::string &id, const std::string &feedback) {
    if (feedback != "helpful" && feedback != "unnecessary" && feedback != "planned" &&
        feedback != "progress" && feedback != "no_progress" && feedback != "")
        throw std::invalid_argument("Invalid access feedback.");
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Db, "UPDATE browser_interventions SET feedback=? WHERE id=?");
    row.Bind(1,feedback); row.Bind(2,id); row.Write();
}

void SQLite::ObserveTask(const std::string &space, const Json &task) {
    if (space.empty() || task.value("id","").empty() || !task.contains("done") || !task["done"].is_boolean()) return;
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Db, R"sql(
        INSERT INTO task_evidence(space,task,title,done,observed) VALUES(?,?,?,?,?)
        ON CONFLICT(space,task) DO UPDATE SET title=excluded.title,done=excluded.done,
            observed=CASE WHEN done!=excluded.done THEN excluded.observed ELSE observed END
        WHERE done!=excluded.done OR title!=excluded.title
    )sql");
    row.Bind(1,space); row.Bind(2,task.value("id","")); row.Bind(3,task.value("title","").substr(0,240));
    row.Bind(4,int(task.at("done").get<bool>())); row.Bind(5, Now()); row.Write();
}

Json SQLite::AccessContext(const std::string &domain, const std::string &route, const std::string &task) {
    std::lock_guard lock(m_DbMutex);
    const auto now = Now();
    Json result = {{"levels",Json::array()}};
    Statement counts(m_Read,R"sql(
        SELECT level,count(*),sum(returned_at IS NOT NULL),sum(following IS NOT NULL),
               sum(feedback IN ('unnecessary','planned')),sum(at>?1-1800),
               sum(overridden),max(at)
        FROM browser_interventions WHERE at>?1-604800 AND domain=?2 AND route=?3 GROUP BY level
    )sql");
    counts.Bind(1,now); counts.Bind(2,domain); counts.Bind(3,route);
    while (counts.Row()) result["levels"].push_back({{"level",counts.Integer(0)},{"attempts",counts.Integer(1)},
        {"returns",counts.Integer(2)},{"observed",counts.Integer(3)},{"unnecessary",counts.Integer(4)},
        {"recent",counts.Integer(5)},{"overrides",counts.Integer(6)},{"last",counts.Number(7)}});
    Statement eval(m_Read,R"sql(
        SELECT id,assessment,feedback,at FROM ai_evaluations
        WHERE schedule='focus_check' AND at>? AND error='' ORDER BY id DESC LIMIT 1
    )sql");
    eval.Bind(1,now-3600);
    if (eval.Row()) {
        auto item = Json::parse(eval.Text(1));
        if (item.value("ai_assessed",false) && item.value("task_id","")==task && eval.Text(2).empty()) {
            result["evaluation"] = eval.Integer(0);
            result["evaluatedAt"] = eval.Number(3);
            result["priority"] = item["current_priority"];
            result["recommendation"] = item["recommendation"];
            if (item.contains("observed") && item["observed"].value("website","")==domain &&
                item["observed"].value("route","")==route)
                result["consecutive"] = item.value("consecutive",0);
        }
    }
    return result;
}

Json SQLite::Accountability(double from, double to) {
    std::lock_guard lock(m_DbMutex);
    Json result = Json::object();
    const auto rows = [&](const char *key, const char *sql, auto convert) {
        auto &list = result[key] = Json::array();
        Statement row(m_Read,sql);
        row.Bind(1,from); row.Bind(2,to);
        while (row.Row()) list.push_back(convert(row));
    };
    rows("days", R"sql(
        SELECT date(at,'unixepoch','localtime'),count(*),sum(abandoned),sum(granted_seconds>0),
               sum(overridden),sum(feedback='progress') FROM browser_interventions
        WHERE at>=?1 AND at<?2 GROUP BY 1 ORDER BY 1 DESC
    )sql", [](const Statement &r) { return Json{{"day",r.Text(0)},{"attempts",r.Integer(1)},
        {"abandoned",r.Integer(2)},{"grants",r.Integer(3)},{"overrides",r.Integer(4)},{"reported",r.Integer(5)}}; });
    rows("levels", R"sql(
        SELECT level,count(*),sum(following IS NOT NULL),sum(returned_at IS NOT NULL),
               avg(returned_at-at),sum(feedback='helpful'),sum(feedback IN ('unnecessary','planned'))
        FROM browser_interventions WHERE at>=?1 AND at<?2 GROUP BY level
    )sql", [](const Statement &r) { return Json{{"level",r.Integer(0)},{"attempts",r.Integer(1)},
        {"observed",r.Integer(2)},{"returns",r.Integer(3)},{"average",r.IsNull(4)?Json():Json(r.Number(4))},
        {"helpful",r.Integer(5)},{"unnecessary",r.Integer(6)}}; });
    rows("access", R"sql(
        SELECT id,at,domain,route,level,task,reason,intention,abandoned,granted_seconds,overridden,
               evaluation,following,returned_at-at,feedback FROM browser_interventions
        WHERE at>=?1 AND at<?2 ORDER BY at DESC LIMIT 50
    )sql", [](const Statement &r) { return Json{{"id",r.Text(0)},{"at",r.Number(1)},{"domain",r.Text(2)},
        {"route",r.Text(3)},{"level",r.Integer(4)},{"task",r.Text(5)},{"reason",r.Text(6)},
        {"intention",r.Text(7)},{"abandoned",bool(r.Integer(8))},{"granted_seconds",r.Integer(9)},
        {"overridden",bool(r.Integer(10))},{"evaluation",r.Integer(11)},{"following",r.Text(12)},
        {"return_seconds",r.IsNull(13)?Json():Json(r.Number(13))},{"feedback",r.Text(14)}}; });
    rows("focus", R"sql(
        SELECT o.task,coalesce(t.title,o.task),sum(min(o.end,?2)-max(o.start,?1))
        FROM behavior_observations o LEFT JOIN task_evidence t ON t.task=o.task
        WHERE o.end>?1 AND o.start<?2 AND o.task<>'' AND o.state IN (0,1) AND o.relevance>=0.7
        GROUP BY o.task ORDER BY 3 DESC LIMIT 20
    )sql", [](const Statement &r) {return Json{{"id",r.Text(0)},{"task",r.Text(1)},{"seconds",r.Number(2)}};});
    rows("completed", "SELECT task,title,observed FROM task_evidence WHERE done=1 AND observed>=?1 AND observed<?2 ORDER BY observed DESC LIMIT 30",
         [](const Statement &r) {return Json{{"id",r.Text(0)},{"task",r.Text(1)},{"confirmed_at",r.Number(2)}};});
    rows("assessments", R"sql(
        SELECT id,at,schedule,assessment,feedback FROM ai_evaluations
        WHERE at>=?1 AND at<?2 ORDER BY id DESC LIMIT 12
    )sql", [](const Statement &r) {
        const auto data = Json::parse(r.Text(3));
        return Json{{"id",r.Integer(0)},{"at",r.Number(1)},{"schedule",r.Text(2)},
            {"alignment",data.value("plan_alignment","")},{"assessed",data.value("ai_assessed",false)},
            {"summary",data.value("summary","").substr(0,500)},{"recommendation",data.value("recommendation","")},
            {"progress",data.value("progress","")},{"feedback",r.Text(4)}};
    });
    rows("interventions", R"sql(
        SELECT i.at,i.kind,i.outcome,f.action FROM intervention_log i
        LEFT JOIN intervention_feedback f ON f.intervention_id=i.id
        WHERE i.at>=?1 AND i.at<?2 ORDER BY i.at DESC LIMIT 8
    )sql", [](const Statement &r) {return Json{{"at",r.Number(0)},
        {"kind",InterventionName(static_cast<InterventionKind>(r.Integer(1)))},{"outcome",r.Text(2)},
        {"feedback",r.IsNull(3)?"":FeedbackName(static_cast<FeedbackAction>(r.Integer(3)))}};});
    return result;
}

namespace {
constexpr int kKeptRuns = 200;

Json SafeText(Json value) {
    if (value.is_string()) {
        const auto &text = value.get_ref<const std::string &>();
        return Secrets::Sensitive(text) ? Json("[credential omitted]") : value;
    }
    if (value.is_structured())
        for (auto &item : value) item = SafeText(std::move(item));
    return value;
}
}

std::int64_t SQLite::StartRun(const std::string &source, const std::string &title,
                              std::int64_t conversation) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Statement prune(m_Db, "DELETE FROM ai_runs WHERE id NOT IN "
                          "(SELECT id FROM ai_runs ORDER BY id DESC LIMIT ?)");
    prune.Bind(1, kKeptRuns - 1);
    prune.Write();
    Statement row(m_Db, "INSERT INTO ai_runs(at,source,title,conversation_id) VALUES(?,?,?,NULLIF(?,0))");
    row.Bind(1, Now());
    row.Bind(2, source);
    row.Bind(3, ChatText(title));
    row.Bind(4, conversation);
    row.Write();
    const auto id = sqlite3_last_insert_rowid(m_Db);
    transaction.Commit();
    return id;
}

void SQLite::AddRunStep(std::int64_t run, const std::string &kind, const Json &data) {
    std::lock_guard lock(m_DbMutex);
    // The log may have been cleared while this run was active.
    Statement row(m_Db, "INSERT INTO ai_steps(run_id,at,kind,data) SELECT id,?2,?3,?4 FROM ai_runs WHERE id=?1");
    row.Bind(1, run);
    row.Bind(2, Now());
    row.Bind(3, kind);
    row.Bind(4, Dump(SafeText(data)));
    row.Write();
}

// Skipped checks that never reached the model leave no entry.
void SQLite::FinishRun(std::int64_t run, const std::string &model, const std::string &error) {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Statement row(m_Db, "UPDATE ai_runs SET finished=?2,model=?3,status=?4,error=?5 WHERE id=?1");
    row.Bind(1, run);
    row.Bind(2, Now());
    row.Bind(3, model);
    row.Bind(4, error.empty() ? "done" : error == "Cancelled" ? "cancelled" : "failed");
    row.Bind(5, ChatText(error));
    row.Write();
    Statement empty(m_Db, "DELETE FROM ai_runs WHERE id=?1 AND error='' AND NOT EXISTS"
                          "(SELECT 1 FROM ai_steps WHERE run_id=?1)");
    empty.Bind(1, run);
    empty.Write();
    transaction.Commit();
}

Json SQLite::Runs(int limit, int offset, bool actionsOnly) {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, R"sql(
        SELECT id,at,finished,source,title,model,status,error,coalesce(conversation_id,0),
               (SELECT count(*) FROM ai_steps WHERE run_id=r.id AND kind='request'),
               (SELECT count(*) FROM ai_steps WHERE run_id=r.id AND kind='tool'),
               (SELECT json_group_array(json(data)) FROM ai_steps WHERE run_id=r.id AND kind='action')
        FROM ai_runs r WHERE ?3=0 OR EXISTS(SELECT 1 FROM ai_steps WHERE run_id=r.id AND kind='action')
        ORDER BY id DESC LIMIT ?1 OFFSET ?2
    )sql");
    rows.Bind(1, limit);
    rows.Bind(2, offset);
    rows.Bind(3, int(actionsOnly));
    auto result = Json::array();
    while (rows.Row())
        result.push_back({{"id", rows.Integer(0)}, {"at", rows.Number(1)},
                          {"finished", rows.IsNull(2) ? Json() : Json(rows.Number(2))},
                          {"source", rows.Text(3)}, {"title", rows.Text(4)}, {"model", rows.Text(5)},
                          {"status", rows.Text(6)}, {"error", rows.Text(7)},
                          {"conversation", rows.Integer(8)}, {"requests", rows.Integer(9)},
                          {"tools", rows.Integer(10)}, {"actions", Json::parse(rows.Text(11))}});
    return result;
}

Json SQLite::RunSteps(std::int64_t run) {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, "SELECT at,kind,data FROM ai_steps WHERE run_id=? ORDER BY id");
    rows.Bind(1, run);
    auto result = Json::array();
    while (rows.Row())
        result.push_back({{"at", rows.Number(0)}, {"kind", rows.Text(1)}, {"data", Json::parse(rows.Text(2))}});
    return result;
}

void SQLite::ClearRuns() {
    std::lock_guard lock(m_DbMutex);
    Transaction transaction(m_Db);
    Exec(m_Db, "DELETE FROM ai_runs");
    Audit(m_Db, {{"action", "clear_activity_log"}});
    transaction.Commit();
}

// Count only time that matched the planned task. Titles come from Anytype, never from windows.
Json SQLite::ProjectWork(double from, double to) {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, R"sql(
        SELECT o.project,coalesce(t.title,''),sum(min(o.end,?2)-max(o.start,?1)),max(o.end)
        FROM behavior_observations o
        LEFT JOIN (SELECT task,max(title) AS title FROM task_evidence GROUP BY task) t ON t.task=o.task
        WHERE o.end>?1 AND o.start<?2 AND o.state IN (0,1) AND o.relevance>=0.7
        GROUP BY 1,2
    )sql");
    rows.Bind(1, from);
    rows.Bind(2, to);
    auto result = Json::array();
    while (rows.Row())
        result.push_back({{"project", rows.Text(0)}, {"task", rows.Text(1)},
                          {"seconds", rows.Number(2)}, {"last", rows.Number(3)}});
    return result;
}

std::int64_t SQLite::SavePost(const Json &post) {
    std::lock_guard lock(m_DbMutex);
    auto data = post;
    const auto id = post.value("id", std::int64_t{});
    const auto status = post.at("status").get<std::string>();
    for (const char *key : {"id", "status", "created_at", "updated_at", "posted_at"}) data.erase(key);
    Statement row(m_Db, id ? "UPDATE ai_posts SET updated_at=?1,status=?2,data=?3,posted_at=CASE WHEN "
                             "?2='posted' THEN coalesce(posted_at,?1) END WHERE id=?4"
                           : "INSERT INTO ai_posts(created_at,updated_at,status,data,posted_at) "
                             "VALUES(?1,?1,?2,?3,CASE WHEN ?2='posted' THEN ?1 END)");
    row.Bind(1, Now());
    row.Bind(2, status);
    row.Bind(3, Dump(SafeText(data)));
    if (id) row.Bind(4, id);
    row.Write();
    if (id && !sqlite3_changes(m_Db)) throw std::invalid_argument("Post not found.");
    return id ? id : sqlite3_last_insert_rowid(m_Db);
}

void SQLite::DeletePost(std::int64_t id) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Db, "DELETE FROM ai_posts WHERE id=?");
    row.Bind(1, id);
    row.Write();
}

Json SQLite::Posts() {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, "SELECT id,created_at,updated_at,status,posted_at,data FROM ai_posts "
                         "ORDER BY coalesce(posted_at,updated_at) DESC,id DESC LIMIT 200");
    auto result = Json::array();
    while (rows.Row()) {
        auto post = Json::parse(rows.Text(5));
        post.update({{"id", rows.Integer(0)}, {"created_at", rows.Number(1)},
                     {"updated_at", rows.Number(2)}, {"status", rows.Text(3)},
                     {"posted_at", rows.IsNull(4) ? Json() : Json(rows.Number(4))}});
        result.push_back(std::move(post));
    }
    return result;
}

Json SQLite::DayActivity(double from, double to) {
    std::lock_guard lock(m_DbMutex);
    Json result = {{"hours", Json::array()}, {"windows", Json::array()}, {"categories", Json::array()},
                   {"focused", 0.0}, {"unfocused", 0.0}, {"unknown", 0.0}};
    const int count = std::max(1, static_cast<int>((to - from + 3599) / 3600));
    for (int i = 0; i < count; ++i)
        result["hours"].push_back({{"at", from + i * 3600}, {"focused", 0.0}, {"unfocused", 0.0}, {"unknown", 0.0}});
    Statement rows(m_Read, "SELECT max(start_time,?1),min(end_time,?2),state FROM focus_log "
                         "WHERE end_time>?1 AND start_time<?2 AND end_time>start_time AND state IN (1,2,5)");
    rows.Bind(1, from);
    rows.Bind(2, to);
    while (rows.Row()) {
        const auto state = rows.Integer(2);
        const auto *key = state == 1 ? "focused" : state == 2 ? "unfocused" : "unknown";
        const double end = rows.Number(1);
        result[key] = result[key].get<double>() + end - rows.Number(0);
        for (double at = rows.Number(0); at < end;) {
            const int hour = std::min(count - 1, static_cast<int>((at - from) / 3600));
            const double next = hour == count - 1 ? end : std::min(end, from + (hour + 1) * 3600.0);
            auto &cell = result["hours"][hour][key];
            cell = cell.get<double>() + next - at;
            at = next;
        }
    }
    const auto grouped = [&](const char *key, const char *sql) {
        Statement row(m_Read, sql);
        row.Bind(1, from);
        row.Bind(2, to);
        while (row.Row()) {
            const auto name = row.Text(1);
            if (Secrets::Sensitive(name)) continue;
            result[key].push_back({{"app", row.Text(0)}, {"name", name}, {"seconds", row.Number(2)},
                                   {"focused", row.Number(3)}});
        }
    };
    grouped("windows", R"sql(
        SELECT app_id,CASE title WHEN 'unknown' THEN app_id ELSE substr(title,1,160) END,sum(min(end_time,?2)-max(start_time,?1)),
               coalesce(sum(min(end_time,?2)-max(start_time,?1)) FILTER (WHERE state=1),0)
        FROM focus_log WHERE end_time>?1 AND start_time<?2 AND end_time>start_time AND state IN (1,2,5)
            AND title<>'' GROUP BY 1,2 HAVING sum(min(end_time,?2)-max(start_time,?1))>=30
        ORDER BY 3 DESC LIMIT 15
    )sql");
    grouped("categories", R"sql(
        SELECT '',task_category,sum(min(end_time,?2)-max(start_time,?1)),
               coalesce(sum(min(end_time,?2)-max(start_time,?1)) FILTER (WHERE state=1),0)
        FROM focus_log WHERE end_time>?1 AND start_time<?2 AND end_time>start_time AND state IN (1,2,5)
            AND task_category<>'' GROUP BY 2 ORDER BY 3 DESC LIMIT 8
    )sql");
    return result;
}

Json SQLite::DayActions(double from, double to) {
    std::lock_guard lock(m_DbMutex);
    Statement rows(m_Read, "SELECT data FROM ai_steps WHERE kind='action' AND at>=? AND at<? ORDER BY id LIMIT 50");
    rows.Bind(1, from);
    rows.Bind(2, to);
    auto result = Json::array();
    while (rows.Row()) result.push_back(Json::parse(rows.Text(0)));
    return result;
}

Json SQLite::DayReview(const std::string &day) {
    std::lock_guard lock(m_DbMutex);
    Statement row(m_Read, "SELECT id,at,assessment FROM ai_evaluations WHERE schedule='day_review' AND error='' "
                        "AND json_extract(assessment,'$.day')=? ORDER BY id DESC LIMIT 1");
    row.Bind(1, day);
    if (!row.Row()) return nullptr;
    auto review = Json::parse(row.Text(2));
    review["id"] = row.Integer(0);
    review["at"] = row.Number(1);
    return review;
}
