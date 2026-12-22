#pragma once

#include "caldav.hpp"
#include "tools.hpp"
#include <mutex>

class SQLite;

namespace Agenda {
class Calendar {
  public:
    using Access = std::function<Json()>; // Live assistant permissions and cancellation state
    using Tasks = std::function<Json()>;  // Fresh incomplete task IDs for the selected space
    using Connect = std::function<DavRequest(const std::string &, const std::string &)>;
    using Load = std::function<std::string()>;
    using Save = std::function<bool(const std::string &)>;

    struct Services {
        Connect connect;
        Load load;
        Save save;
    };
    Calendar(SQLite &db, Access access, Tasks tasks, Services services = {});
    bool Connected() const;
    Json Request(const std::string &action, const Json &body);
    Json Context(bool planning);
    void RegisterTools(Registry &registry, bool actions);
    Json Propose(const Json &changes, const std::string &summary, const Json &snapshot,
                 bool adaptive = false);
    static Json FreeSlots(const Json &events, Time start, Time end);
    static Json ChangeSchema(bool adaptive);

  private:
    CalDav Client() const;
    Json Read(Time from, Time to, bool refresh);
    Json Sync(const CalDav &client, Time from, Time to);
    Json Collect(Time from, Time to, const std::string &error = {}) const;
    void Store(const Json &audit = nullptr);
    bool Managed(const Json &event) const;
    void Verify(const Json &event);
    void Modify(const CalDav &client, const Json &change, bool manual);
    Json Prepare(const Json &changes, const Json &events, const Json &snapshot, bool adaptive);
    Json Execute(bool approved);
    void Authorize(bool automatic) const;
    SQLite &m_Db;
    Access m_Access;
    Tasks m_Tasks;
    Connect m_Connect;
    Load m_Load;
    Save m_Save;
    std::mutex m_Mutex;
    Json m_State;
};
}
