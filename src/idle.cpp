#include "idle.hpp"
#include "ext-idle-notify-v1-client.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <unistd.h>

namespace {
using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;
constexpr const char *login = "org.freedesktop.login1";
constexpr const char *manager = "org.freedesktop.login1.Manager";
constexpr const char *session = "org.freedesktop.login1.Session";
constexpr const char *properties = "org.freedesktop.DBus.Properties";

Message Call(DBusConnection *bus, const char *path, const char *iface,
             const char *method, int type, const void *arg) {
    Message message(dbus_message_new_method_call(login, path, iface, method), dbus_message_unref);
    if (!message || !dbus_message_append_args(message.get(), type, arg, DBUS_TYPE_INVALID))
        return Message(nullptr, dbus_message_unref);
    return Message(dbus_connection_send_with_reply_and_block(bus, message.get(), 350, nullptr),
                   dbus_message_unref);
}

void ReadHints(DBusMessageIter items, bool &locked, bool &idle) {
    if (dbus_message_iter_get_arg_type(&items) != DBUS_TYPE_ARRAY) return;
    DBusMessageIter array;
    dbus_message_iter_recurse(&items, &array);
    for (; dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_DICT_ENTRY;
         dbus_message_iter_next(&array)) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&array, &entry);
        if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) continue;
        const char *key = nullptr;
        dbus_message_iter_get_basic(&entry, &key);
        if (!dbus_message_iter_next(&entry) ||
            dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) continue;
        DBusMessageIter value;
        dbus_message_iter_recurse(&entry, &value);
        if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_BOOLEAN) continue;
        dbus_bool_t enabled = false;
        dbus_message_iter_get_basic(&value, &enabled);
        if (std::strcmp(key, "LockedHint") == 0) locked = enabled;
        if (std::strcmp(key, "IdleHint") == 0) idle = enabled;
    }
}
}

IdleMonitor::IdleMonitor(unsigned timeoutSeconds) : m_ClockOffset(ClockOffset()) {
    if (std::getenv("WAYLAND_DISPLAY") || std::getenv("WAYLAND_SOCKET"))
        m_Display = wl_display_connect(nullptr);
    if (m_Display) {
        m_Registry = wl_display_get_registry(m_Display);
        static constexpr wl_registry_listener listener{Global, GlobalRemoved};
        wl_registry_add_listener(m_Registry, &listener, this);
        if (wl_display_roundtrip(m_Display) < 0) CloseWayland();
    }
    SetTimeout(timeoutSeconds);
    ConnectLogind();
}

IdleMonitor::~IdleMonitor() {
    CloseWayland();
    if (m_Bus) {
        dbus_connection_close(m_Bus);
        dbus_connection_unref(m_Bus);
    }
}

bool IdleMonitor::Inactive() const {
    return m_Notified ? m_Idle : m_LogindIdle;
}

IdleBoundary IdleMonitor::TakeBoundary() {
    const double offset = ClockOffset();
    const auto boundary = offset - m_ClockOffset > .5 ? IdleBoundary::Suspend : m_Boundary;
    m_ClockOffset = offset;
    m_Boundary = IdleBoundary::None;
    return boundary;
}

double IdleMonitor::ClockOffset() const {
    timespec boot{}, monotonic{};
    clock_gettime(CLOCK_BOOTTIME, &boot);
    clock_gettime(CLOCK_MONOTONIC, &monotonic);
    return (boot.tv_sec - monotonic.tv_sec) + (boot.tv_nsec - monotonic.tv_nsec) / 1e9;
}

void IdleMonitor::SetTimeout(unsigned seconds) {
    m_Timeout = seconds;
    if (m_Notified) ext_idle_notification_v1_destroy(m_Notified);
    m_Notified = nullptr;
    m_Idle = false;
    if (!m_Notifier || !m_Seat) return;
    m_Notified = ext_idle_notifier_v1_get_idle_notification(m_Notifier, seconds * 1000, m_Seat);
    if (m_Notified) {
        static constexpr ext_idle_notification_v1_listener listener{Idled, Resumed};
        ext_idle_notification_v1_add_listener(m_Notified, &listener, this);
    }
    wl_display_flush(m_Display);
}

void IdleMonitor::Global(void *data, wl_registry *registry, uint32_t name,
                         const char *iface, uint32_t /*version*/) {
    auto &self = *static_cast<IdleMonitor *>(data);
    if (!self.m_Notifier && std::strcmp(iface, ext_idle_notifier_v1_interface.name) == 0) {
        self.m_Notifier = static_cast<ext_idle_notifier_v1 *>(
            wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, 1));
        self.m_NotifierName = name;
    } else if (!self.m_Seat && std::strcmp(iface, wl_seat_interface.name) == 0) {
        self.m_Seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
        self.m_SeatName = name;
    }
    if (!self.m_Notified && self.m_Timeout && self.m_Seat && self.m_Notifier)
        self.SetTimeout(self.m_Timeout);
}

void IdleMonitor::GlobalRemoved(void *data, wl_registry *, uint32_t name) {
    auto &self = *static_cast<IdleMonitor *>(data);
    if (name == self.m_SeatName && self.m_Seat) {
        wl_seat_destroy(self.m_Seat);
        self.m_Seat = nullptr;
    } else if (name == self.m_NotifierName && self.m_Notifier) {
        ext_idle_notifier_v1_destroy(self.m_Notifier);
        self.m_Notifier = nullptr;
    } else {
        return;
    }
    self.SetTimeout(self.m_Timeout);
    self.m_Boundary = std::max(self.m_Boundary, IdleBoundary::SourceLost);
}

void IdleMonitor::Idled(void *data, ext_idle_notification_v1 *) {
    static_cast<IdleMonitor *>(data)->m_Idle = true;
}

void IdleMonitor::Resumed(void *data, ext_idle_notification_v1 *) {
    static_cast<IdleMonitor *>(data)->m_Idle = false;
}

void IdleMonitor::CloseWayland() {
    if (!m_Display) return;
    if (m_Prepared) wl_display_cancel_read(m_Display);
    if (m_Notified) ext_idle_notification_v1_destroy(m_Notified);
    if (m_Notifier) ext_idle_notifier_v1_destroy(m_Notifier);
    if (m_Seat) wl_seat_destroy(m_Seat);
    if (m_Registry) wl_registry_destroy(m_Registry);
    wl_display_disconnect(m_Display);
    m_Display = nullptr;
    m_Registry = nullptr;
    m_Notified = nullptr;
    m_Notifier = nullptr;
    m_Seat = nullptr;
    m_Prepared = m_Idle = false;
}

int IdleMonitor::PrepareWaylandRead() {
    if (!m_Display) return -1;
    while (wl_display_prepare_read(m_Display) != 0) {
        if (wl_display_dispatch_pending(m_Display) < 0) {
            CloseWayland();
            m_Boundary = std::max(m_Boundary, IdleBoundary::SourceLost);
            return -1;
        }
    }
    m_Prepared = true;
    wl_display_flush(m_Display);
    return wl_display_get_fd(m_Display);
}

void IdleMonitor::FinishWaylandRead(bool readable) {
    if (!m_Prepared) return;
    m_Prepared = false;
    if (readable) {
        if (wl_display_read_events(m_Display) < 0) {
            CloseWayland();
            m_Boundary = std::max(m_Boundary, IdleBoundary::SourceLost);
        }
    } else {
        wl_display_cancel_read(m_Display);
    }
}

void IdleMonitor::ConnectLogind() {
    m_Bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, nullptr);
    if (!m_Bus) return;
    dbus_connection_set_exit_on_disconnect(m_Bus, false);
    dbus_bus_add_match(m_Bus, "type='signal',sender='org.freedesktop.login1',"
                            "interface='org.freedesktop.login1.Manager',member='PrepareForSleep'", nullptr);
    const auto *sessionId = std::getenv("XDG_SESSION_ID");
    const dbus_uint32_t pid = getpid();
    auto reply = sessionId && *sessionId
        ? Call(m_Bus, "/org/freedesktop/login1", manager, "GetSession", DBUS_TYPE_STRING, &sessionId)
        : Call(m_Bus, "/org/freedesktop/login1", manager, "GetSessionByPID", DBUS_TYPE_UINT32, &pid);
    const char *path = nullptr;
    if (!reply || !dbus_message_get_args(reply.get(), nullptr, DBUS_TYPE_OBJECT_PATH, &path,
                                         DBUS_TYPE_INVALID)) return;
    m_SessionPath = path;
    const auto match = "type='signal',sender='org.freedesktop.login1',path='" + m_SessionPath + "'";
    dbus_bus_add_match(m_Bus, match.c_str(), nullptr);
    auto initial = Call(m_Bus, path, properties, "GetAll", DBUS_TYPE_STRING, &session);
    DBusMessageIter items;
    if (initial && dbus_message_iter_init(initial.get(), &items))
        ReadHints(items, m_Locked, m_LogindIdle);
}

int IdleMonitor::LogindFd() const {
    int fd = -1;
    if (m_Bus && dbus_connection_get_is_connected(m_Bus)) dbus_connection_get_unix_fd(m_Bus, &fd);
    return fd;
}

void IdleMonitor::Dispatch() {
    if (m_Display && wl_display_dispatch_pending(m_Display) < 0) {
        CloseWayland();
        m_Boundary = std::max(m_Boundary, IdleBoundary::SourceLost);
    }
    if (!m_Bus) return;
    if (!dbus_connection_read_write(m_Bus, 0)) {
        dbus_connection_close(m_Bus);
        dbus_connection_unref(m_Bus);
        m_Bus = nullptr;
        m_SessionPath.clear();
        m_Suspended = m_Locked = m_LogindIdle = false;
        m_Boundary = std::max(m_Boundary, IdleBoundary::SourceLost);
        return;
    }
    while (auto *signal = dbus_connection_pop_message(m_Bus)) {
        ReadLogindSignal(signal);
        dbus_message_unref(signal);
    }
}

void IdleMonitor::ReadLogindSignal(DBusMessage *message) {
    if (dbus_message_is_signal(message, manager, "PrepareForSleep")) {
        dbus_bool_t sleeping = false;
        if (dbus_message_get_args(message, nullptr, DBUS_TYPE_BOOLEAN, &sleeping, DBUS_TYPE_INVALID)) {
            m_Suspended = sleeping;
            m_Boundary = IdleBoundary::Suspend;
        }
        return;
    }
    if (!dbus_message_has_path(message, m_SessionPath.c_str())) return;
    const bool before = m_Locked;
    if (dbus_message_is_signal(message, session, "Lock")) m_Locked = true;
    else if (dbus_message_is_signal(message, session, "Unlock")) m_Locked = false;
    else if (dbus_message_is_signal(message, properties, "PropertiesChanged")) {
        DBusMessageIter items;
        if (dbus_message_iter_init(message, &items) && dbus_message_iter_next(&items))
            ReadHints(items, m_Locked, m_LogindIdle);
    }
    if (before != m_Locked) m_Boundary = std::max(m_Boundary, IdleBoundary::Lock);
}
