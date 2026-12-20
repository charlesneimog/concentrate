#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "common.hpp"

class HyprlandIPC {
  public:
    HyprlandIPC();
    ~HyprlandIPC();

    HyprlandIPC(const HyprlandIPC &) = delete;
    HyprlandIPC &operator=(const HyprlandIPC &) = delete;

    bool IsAvailable() const;

    // Socket1 JSON request (hyprctl-like). Example: "activewindow".
    std::optional<nlohmann::json> SendJsonRequest(
        const std::string &rq,
      std::chrono::milliseconds timeout = std::chrono::milliseconds(1000)) const;

    bool WindowAction(bool close, std::int64_t id) const;
    FocusedWindow GetFocusedWindow() const;

    // Socket2 event stream. Callback receives the full raw event line.
    bool StartEventStream(std::function<void(const std::string &event)> callback,
                          std::vector<std::string> only_events,
                          std::function<void()> on_disconnect = {});
    void StopEventStream();
    bool IsEventStreamRunning() const;

  private:
    static std::string GetEnvInstanceSignature();
    static std::filesystem::path GetSocketFolderForInstance(const std::string &instanceSig);

    bool ConnectStreamFd(int &fd);
    static void CloseFd(int &fd);

    static bool SendAll(int fd, const void *data, std::size_t size);

    static std::string EventNameFromLine(const std::string &line);

  private:
    std::string m_InstanceSig;
    std::filesystem::path m_SocketFolder;

    std::atomic<bool> m_StreamRunning{false};
    std::atomic<bool> m_StopStream{false};
    std::thread m_StreamThread;
    int m_StreamFd = -1;
    int m_StreamCancel = -1;
};
