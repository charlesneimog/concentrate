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
    Statement rows(m_Db, sql.c_str());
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
    Statement rows(m_Db, "SELECT id,role,content,created_at,metadata FROM ai_messages WHERE "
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
            Statement tools(m_Db, "SELECT tool_name,arguments,result,status,created_at FROM "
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
    Statement events(m_Db, R"sql(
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
            m_Db,
            sites
                ? "SELECT subject,sum(min(end,?2)-max(start,?1)) AS seconds FROM "
                  "behavior_observations "
                  "WHERE end>?1 AND start<?2 AND subject<>'' GROUP BY subject ORDER BY seconds "
                  "DESC LIMIT ?3"
                : "SELECT app,sum(min(end,?2)-max(start,?1)) AS seconds FROM behavior_observations "
                  "WHERE end>?1 AND start<?2 AND app<>'' GROUP BY app ORDER BY seconds DESC LIMIT "
                  "?3");
        range(usage);
        while (usage.Row())
            data[sites ? "websites" : "applications"].push_back(
                {{"name", usage.Text(0)}, {"seconds", usage.Number(1)}});
    }
    Statement idle(m_Db, "SELECT sum(min(end,?2)-max(start,?1)) FROM behavior_observations WHERE "
                         "end>?1 AND start<?2 AND state=?3");
    idle.Bind(1, from);
    idle.Bind(2, to);
    idle.Bind(3, static_cast<int>(BehaviorState::IDLE));
    if (idle.Row()) data["idle_seconds"] = idle.Number(0);
    Statement sessions(m_Db,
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
    Statement row(m_Db, "SELECT value FROM ai_settings WHERE key=?");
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
    Statement row(m_Db, "SELECT at,entry FROM ai_audit ORDER BY id DESC LIMIT 25 OFFSET ?");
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
    Statement row(m_Db, R"sql(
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
    Statement rows(m_Db, "SELECT id,at,assessment,executed,error,feedback FROM ai_evaluations "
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
