#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <httplib.h>
#include <spdlog/spdlog.h>

#include "adaptive.hpp"
#include "anytype.hpp"
#include "hydration.hpp"
#include "idle.hpp"
#include "live_updates.hpp"
#include "local_inference.hpp"
#include "notification.hpp"
#include "secrets.hpp"
#include "tray.hpp"
#include "window.hpp"

enum class MonitoringMode { On, Off, PrivacyPause };

class Concentrate {
  public:
    Concentrate(unsigned port, unsigned ping, LogLevel logLevel,
                std::unique_ptr<LocalActivityInference> localInference = {});
    ~Concentrate();
    int Run();

  private:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    std::filesystem::path GetBinaryPath();
    std::filesystem::path GetDBPath();
    bool InitServer();
    void RunMainLoop();
    void WaitUntilNextDeadline(Time deadline);
    void WakeScheduler();
    void InputChanged();
    void PublishLive();
    void SayIntervention(const Intervention &item);

    void RefreshDailyActivities();
    void SetTask(std::string id);
    void RefreshTask(bool clearCache = false);
    void RunTaskWorker(std::stop_token stop);
    void UpdatePomodoro(const nlohmann::json &state);
    bool SetMonitoring(MonitoringMode mode, bool explicitPrivacy, bool automatic = false);

    nlohmann::json CurrentWindow();
    nlohmann::json Settings();
    nlohmann::json TaskDetail(const std::string &id);
    void UpdateFocusInterval(Time now, FocusState state, const FocusedWindow &window);
    void CloseFocusInterval(Time now);
    void UpdateMonitoringInterval(Time now, std::optional<MonitoringState> state);
    void UpdateHydration(Time now);
    double ToUnixTime(Time now) const;

    const unsigned m_Port;
    const unsigned m_Ping;
    std::filesystem::path m_Root;
    int m_WakeFd = -1;
    int m_SignalFd = -1;
    std::atomic<bool> m_FocusDirty{true};
    std::atomic<bool> m_IpcBoundary{false};
    std::atomic<std::uint64_t> m_InputRevision{1};

    std::unique_ptr<SQLite> m_SQLite;
    std::unique_ptr<AdaptiveMonitor> m_Adaptive;
    std::unique_ptr<Anytype> m_Anytype;
    std::unique_ptr<Window> m_Window;
    std::unique_ptr<IdleMonitor> m_Idle;
    std::unique_ptr<Secrets> m_Secrets;
    std::unique_ptr<Notification> m_Notification;
    std::unique_ptr<HydrationService> m_Hydration;
    std::unique_ptr<TrayIcon> m_Tray;
    std::mutex m_BehaviorMutex;
    std::uint64_t m_BehaviorGeneration = 0;
    std::atomic<bool> m_BehaviorConfigChanged{false};

    LiveUpdates m_Live;
    httplib::Server m_Server;
    std::thread m_ServerThread;

    std::mutex m_GlobalMutex;
    std::mutex m_PomodoroWriteMutex;
    FocusedWindow m_Fw;
    FocusState m_CurrentState = IDLE;
    std::string m_TaskId;
    std::shared_ptr<const PlannedTask> m_Task;
    std::shared_ptr<const PlannedTask> m_ManualTask;
    std::shared_ptr<const std::vector<RecurringActivity>> m_DailyActivities;
    nlohmann::json m_TaskDocument;
    std::string m_TaskError;
    std::uint64_t m_TaskVersion = 0;
    std::uint64_t m_DataVersion = 0;
    std::uint64_t m_PomodoroVersion = 0;
    PomodoroPhase m_Pomodoro = PomodoroPhase::None;
    Time m_PomodoroEnds{};

    struct ActivityHint {
        std::string subject;
        std::string title;
        std::int64_t windowId = -1;
        std::string windowApp;
        Time at{};
        bool focused = false;
    };
    ActivityHint m_BrowserHint;
    ActivityHint m_EditorHint;
    FocusedWindow m_RawWindow; // Scheduler-owned.

    std::condition_variable_any m_TaskWork;
    std::uint64_t m_TaskRequest = 1;
    bool m_WeatherRequested = false;
    struct LocalJob {
        std::string key;
        LocalActivityRequest request;
        std::uint64_t monitoring;
        std::uint64_t task;
    };
    struct LocalResult {
        std::string key;
        std::uint64_t monitoring = 0;
        std::uint64_t task = 0;
        double relevance = -1;
    };
    std::unique_ptr<LocalActivityInference> m_LocalInference;
    std::optional<LocalJob> m_LocalJob;
    LocalResult m_LocalResult;
    Time m_NextLocalRequest{};
    std::jthread m_TaskWorker;

    std::mutex m_ControlMutex;
    std::atomic<MonitoringMode> m_Mode{MonitoringMode::On};
    std::atomic<std::uint64_t> m_MonitoringGeneration{0};
    Time m_DisabledSince{};
    bool m_Shutdown = false;

    std::mutex m_ApiCacheMutex;
    nlohmann::json m_RecurringTasksCache = nlohmann::json::array();

    struct FocusInterval {
        Time start;
        Time saved;
        FocusState state;
        FocusedWindow window;
    };
    struct MonitoringInterval {
        Time start;
        Time saved;
        MonitoringState state;
    };
    std::optional<FocusInterval> m_FocusInterval;
    std::optional<MonitoringInterval> m_MonitoringInterval;
    Time m_LastHydration{};
    Time m_LastWeather{};
    double m_EpochOffset = 0;
};
