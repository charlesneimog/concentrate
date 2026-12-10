#include "notification.hpp"

#include <memory>
#include <spdlog/spdlog.h>

namespace {
constexpr const char *service = "org.freedesktop.Notifications";
constexpr const char *path = "/org/freedesktop/Notifications";
using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;

double Now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}
}

Notification::Notification() {
    m_Conn = dbus_bus_get_private(DBUS_BUS_SESSION, nullptr);
    if (!m_Conn) {
        spdlog::warn("The notification session bus is unavailable");
        return;
    }
    dbus_connection_set_exit_on_disconnect(m_Conn, false);
    dbus_bus_add_match(m_Conn, "type='signal',sender='org.freedesktop.Notifications',"
                             "interface='org.freedesktop.Notifications',member='ActionInvoked'", nullptr);
    dbus_connection_add_filter(m_Conn, [](DBusConnection *, DBusMessage *message, void *self) {
        try {
            static_cast<Notification *>(self)->HandleSignalMessage(message);
        } catch (const std::exception &error) {
            spdlog::warn("Notification action could not be recorded: {}", error.what());
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }, this, nullptr);
}

Notification::~Notification() {
    if (m_Conn) {
        dbus_connection_close(m_Conn);
        dbus_connection_unref(m_Conn);
    }
}

int Notification::Fd() const {
    int fd = -1;
    if (m_Conn && dbus_connection_get_is_connected(m_Conn))
        dbus_connection_get_unix_fd(m_Conn, &fd);
    return fd;
}

void Notification::Notify(const std::string &icon, const std::string &summary, const std::string &msg,
                          const Actions &actions, int expiration, std::function<void(uint32_t)> onReply) {
    if (Fd() < 0) return;
    Message message(dbus_message_new_method_call(service, path, service, "Notify"), dbus_message_unref);
    if (!message) return;

    const char *app = "Concentrate";
    const char *image = icon.c_str(), *title = summary.c_str(), *body = msg.c_str();
    const uint32_t replace = 0;
    const dbus_int32_t timeout = expiration;
    DBusMessageIter args, array, hints;
    dbus_message_iter_init_append(message.get(), &args);
    if (!dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &app) ||
        !dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &replace) ||
        !dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &image) ||
        !dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &title) ||
        !dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &body) ||
        !dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "s", &array)) return;
    for (const auto &[id, label] : actions) {
        const char *idStr = id.c_str(), *labelStr = label.c_str();
        if (!dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING, &idStr) ||
            !dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING, &labelStr)) return;
    }
    if (!dbus_message_iter_close_container(&args, &array) ||
        !dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &hints) ||
        !dbus_message_iter_close_container(&args, &hints) ||
        !dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &timeout)) return;

    if (!onReply) {
        dbus_message_set_no_reply(message.get(), true);
        dbus_connection_send(m_Conn, message.get(), nullptr);
        dbus_connection_read_write(m_Conn, 0);
        return;
    }

    DBusPendingCall *pending = nullptr;
    if (!dbus_connection_send_with_reply(m_Conn, message.get(), &pending, 1500) || !pending) return;
    using Reply = std::function<void(uint32_t)>;
    auto callback = std::make_unique<Reply>(std::move(onReply));
    if (dbus_pending_call_set_notify(pending, [](DBusPendingCall *call, void *data) {
            Message reply(dbus_pending_call_steal_reply(call), dbus_message_unref);
            uint32_t id = 0;
            if (reply && dbus_message_get_type(reply.get()) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                dbus_message_get_args(reply.get(), nullptr, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID)) {
                try {
                    (*static_cast<Reply *>(data))(id);
                } catch (const std::exception &error) {
                    spdlog::warn("Notification reply could not be recorded: {}", error.what());
                }
            }
        }, callback.get(), [](void *data) { delete static_cast<Reply *>(data); })) {
        callback.release();
    } else {
        dbus_pending_call_cancel(pending);
    }
    dbus_pending_call_unref(pending);
    dbus_connection_read_write(m_Conn, 0);
}

void Notification::SendNotification(const std::string &icon, const std::string &summary,
                                    const std::string &msg) {
    const auto now = std::chrono::steady_clock::now();
    if (now - m_LastNotification < std::chrono::seconds(5)) return;
    Notify(icon, summary, msg, {}, 5000);
    m_LastNotification = now;
}

void Notification::SendActions(const std::string &icon, const std::string &summary,
                               const std::string &msg, const Actions &actions, ActionCallback callback,
                               std::function<void()> onDelivered) {
    Notify(icon, summary, msg, actions, 120000,
        [this, callback = std::move(callback), onDelivered = std::move(onDelivered)](uint32_t id) {
            if (!id) return;
            if (onDelivered) onDelivered();
            m_Actions.insert_or_assign(id, PendingAction{
                std::chrono::steady_clock::now() + std::chrono::minutes(2), callback});
        });
}

void Notification::SendHydrationPrompt(const std::string &icon, const std::string &summary,
                                       const std::string &msg, HydrationResponseCallback callback) {
    const auto prompted = Now();
    SendActions(icon, summary, msg, {{"default", "Yes"}, {"yes", "Yes"}, {"no", "No"}},
        [callback = std::move(callback), prompted](std::string_view action) {
            const std::string answer = action.empty() ? "unknown"
                : (action == "yes" || action == "default" || action == "1" ? "yes" : "no");
            callback(answer, prompted, Now());
        });
}

void Notification::Poll() {
    if (m_Conn && dbus_connection_read_write(m_Conn, 0)) {
        // Dispatch pending method replies and deliver matching action signals through the filter.
        while (dbus_connection_get_dispatch_status(m_Conn) == DBUS_DISPATCH_DATA_REMAINS) {
            dbus_connection_dispatch(m_Conn);
        }
    }
    const auto now = std::chrono::steady_clock::now();
    for (auto it = m_Actions.begin(); it != m_Actions.end();) {
        if (it->second.deadline <= now) {
            auto callback = std::move(it->second.callback);
            it = m_Actions.erase(it);
            callback({});
        } else {
            ++it;
        }
    }
}

void Notification::HandleSignalMessage(DBusMessage *message) {
    if (!dbus_message_is_signal(message, service, "ActionInvoked")) return;
    uint32_t id = 0;
    const char *action = nullptr;
    if (!dbus_message_get_args(message, nullptr, DBUS_TYPE_UINT32, &id, DBUS_TYPE_STRING,
                               &action, DBUS_TYPE_INVALID)) return;
    const auto item = m_Actions.find(id);
    if (item == m_Actions.end()) return;
    auto callback = std::move(item->second.callback);
    m_Actions.erase(item);
    callback(action);
}
