#pragma once

#include <cstdint>
#include <string>

#include <dbus/dbus.h>
#include <wayland-client.h>

struct ext_idle_notifier_v1;
struct ext_idle_notification_v1;

enum class IdleBoundary { None, SourceLost, Lock, Suspend };

class IdleMonitor {
  public:
    explicit IdleMonitor(unsigned timeoutSeconds);
    ~IdleMonitor();
    IdleMonitor(const IdleMonitor &) = delete;

    bool Inactive() const;
    bool Locked() const { return m_Locked; }
    bool Suspended() const { return m_Suspended; }
    IdleBoundary TakeBoundary();
    bool WaylandAvailable() const { return m_Notified != nullptr; }
    bool LockAvailable() const { return !m_SessionPath.empty(); }

    void SetTimeout(unsigned timeoutSeconds);
    int PrepareWaylandRead();
    void FinishWaylandRead(bool readable);
    int LogindFd() const;
    void Dispatch();

  private:
    static void Global(void *data, wl_registry *, uint32_t name, const char *iface, uint32_t ver);
    static void GlobalRemoved(void *data, wl_registry *, uint32_t name);
    static void Idled(void *data, ext_idle_notification_v1 *);
    static void Resumed(void *data, ext_idle_notification_v1 *);
    void CloseWayland();
    void ConnectLogind();
    void ReadLogindSignal(DBusMessage *message);
    double ClockOffset() const;

    wl_display *m_Display = nullptr;
    wl_registry *m_Registry = nullptr;
    wl_seat *m_Seat = nullptr;
    ext_idle_notifier_v1 *m_Notifier = nullptr;
    ext_idle_notification_v1 *m_Notified = nullptr;
    uint32_t m_SeatName = 0;
    uint32_t m_NotifierName = 0;
    unsigned m_Timeout = 0;
    bool m_Prepared = false;
    bool m_Idle = false;
    DBusConnection *m_Bus = nullptr;
    std::string m_SessionPath;
    bool m_LogindIdle = false;
    bool m_Locked = false;
    bool m_Suspended = false;
    IdleBoundary m_Boundary = IdleBoundary::None;
    double m_ClockOffset = 0;
};
