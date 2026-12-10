#pragma once

#include <dbus/dbus.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class Notification {
  public:
    using HydrationResponseCallback =
        std::function<void(const std::string &answer, double promptedAt, double answeredAt)>;
    using Actions = std::vector<std::pair<std::string, std::string>>;
    using ActionCallback = std::function<void(std::string_view)>;

    Notification();
    ~Notification();
    Notification(const Notification &) = delete;
    void SendNotification(const std::string &icon, const std::string &summary, const std::string &msg);
    void SendHydrationPrompt(const std::string &icon, const std::string &summary,
                             const std::string &msg, HydrationResponseCallback callback);
    void SendActions(const std::string &icon, const std::string &summary, const std::string &msg,
                     const Actions &actions, ActionCallback callback,
                     std::function<void()> onDelivered = {});
    void Poll();
    int Fd() const;

  private:
    void Notify(const std::string &icon, const std::string &summary, const std::string &msg,
                const Actions &actions, int expiration, std::function<void(uint32_t)> onReply = {});
    void HandleSignalMessage(DBusMessage *message);

    struct PendingAction {
        std::chrono::steady_clock::time_point deadline;
        ActionCallback callback;
    };
    DBusConnection *m_Conn = nullptr;
    std::chrono::steady_clock::time_point m_LastNotification{};
    std::unordered_map<uint32_t, PendingAction> m_Actions;
};
