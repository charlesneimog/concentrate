#pragma once

#include <sqlite3.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
inline void Exec(sqlite3 *db, const char *sql) {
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
    void Null(int column) {
        if (sqlite3_bind_null(m_Stmt.get(), column) != SQLITE_OK) Fail();
    }
    bool IsNull(int column) const { return sqlite3_column_type(m_Stmt.get(), column) == SQLITE_NULL; }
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
}
