#include "concentrate.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <limits.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <unistd.h>

using Json = nlohmann::json;
using namespace std::chrono_literals;

namespace {
constexpr auto focusFlushEvery = 30s;
constexpr auto behaviorSampleEvery = 15s;
constexpr auto safetyPollEvery = 30s;

double WallTime() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string_view ModeName(MonitoringMode mode) {
    switch (mode) {
    case MonitoringMode::On: return "on";
    case MonitoringMode::Off: return "off";
    case MonitoringMode::PrivacyPause: return "privacy_pause";
    }
    return "off";
}

Json WindowJson(const FocusedWindow &window, FocusState state) {
    if (!window.valid) return Json::object();
    return {{"window_id", window.window_id}, {"app_id", window.app_id}, {"title", window.title},
            {"category", window.category}, {"focus_state", state}};
}

bool IsEditorWindow(const std::string &app) {
    std::string lower = app;
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return std::tolower(c); });
    static constexpr std::string_view terminals[]{"nvim", "neovim", "kitty", "alacritty",
        "wezterm", "foot", "terminal", "konsole", "ghostty", "xterm", "tilix"};
    return std::ranges::any_of(terminals, [&](auto name) { return lower.contains(name); });
}

std::vector<std::string> RuleStrings(const Json &row, const char *key) {
    std::vector<std::string> values;
    const auto list = row.find(key);
    if (list != row.end() && list->is_array()) {
        for (const auto &entry : *list) {
            if (entry.is_string() && entry != "" && entry.get_ref<const std::string &>().size() <= 512)
                values.push_back(entry.get<std::string>());
        }
    }
    return values;
}
}

Concentrate::Concentrate(unsigned port, unsigned ping, LogLevel logLevel)
    : m_Port(port), m_Ping(ping) {
    spdlog::set_level(logLevel == LOG_DEBUG ? spdlog::level::debug :
                      logLevel == LOG_INFO ? spdlog::level::info : spdlog::level::off);
    dbus_threads_init_default();
    m_Root = GetBinaryPath();
    m_SQLite = std::make_unique<SQLite>(GetDBPath());
    m_Secrets = std::make_unique<Secrets>();
    m_Adaptive = std::make_unique<AdaptiveMonitor>(*m_SQLite, WallTime());
    const auto mode = m_SQLite->BehaviorValue("monitoring_mode");
    if (mode == "privacy_pause") m_Mode = MonitoringMode::PrivacyPause;
    else if (mode == "off" || (mode.is_null() && m_Secrets->LoadSecret("monitoring_enabled") == "false"))
        m_Mode = MonitoringMode::Off;
    m_DisabledSince = Clock::now();
    const auto savedTask = m_SQLite->BehaviorValue("current_task_id");
    m_TaskId = savedTask.is_string() ? savedTask.get<std::string>() : m_Secrets->LoadSecret("current_task_id");
    auto initialTask = std::make_shared<PlannedTask>();
    initialTask->id = m_TaskId;
    m_Task = std::move(initialTask);
    const auto manual = m_SQLite->BehaviorValue("manual_rules");
    if (manual.is_object() && manual.value("task", "") == m_TaskId && manual.contains("rules"))
        m_ManualTask = std::make_shared<PlannedTask>(PlannedTask::FromTask(manual["rules"]));
    m_Anytype = std::make_unique<Anytype>();
    m_Hydration = std::make_unique<HydrationService>();
    m_Window = std::make_unique<Window>();
    m_Notification = std::make_unique<Notification>();
    m_Idle = std::make_unique<IdleMonitor>(m_Adaptive->Config().idleSeconds);
    RefreshDailyActivities();
    UpdatePomodoro(m_SQLite->GetPomodoroState());

    m_WakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (m_WakeFd < 0) throw std::runtime_error("Could not create the scheduler event descriptor.");
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    m_SignalFd = signalfd(-1, &signals, SFD_CLOEXEC | SFD_NONBLOCK);

    m_Window->StartEventStream([this] {
        if (!m_FocusDirty.exchange(true)) WakeScheduler();
    }, [this] {
        m_IpcBoundary.store(true);
        m_FocusDirty.store(true);
        WakeScheduler();
    });
    m_Tray = std::make_unique<TrayIcon>();
    m_Tray->Start("Concentrate", [this] { WakeScheduler(); });

    m_Assistant = std::make_unique<Assistant>(*m_SQLite, *m_Anytype, [this] { InputChanged(); });
    m_TaskWorker = std::jthread([this](std::stop_token stop) { RunTaskWorker(stop); });
    if (!InitServer()) {
        spdlog::error("Could not listen on localhost:{}", m_Port);
        m_Shutdown = true;
    } else {
        spdlog::info("Serving Concentrate on http://127.0.0.1:{}", m_Port);
    }
}

int Concentrate::Run() {
    if (m_Shutdown) return 1;
    RunMainLoop();
    return 0;
}

Concentrate::~Concentrate() {
    m_Live.Stop();
    m_Assistant->Stop();
    m_Server.stop();
    if (m_ServerThread.joinable()) m_ServerThread.join();
    m_TaskWorker.request_stop();
    m_TaskWork.notify_all();
    if (m_TaskWorker.joinable()) m_TaskWorker.join();
    m_Window->StopEventStream();
    m_Tray.reset();
    if (m_SignalFd >= 0) close(m_SignalFd);
    if (m_WakeFd >= 0) close(m_WakeFd);
}

double Concentrate::ToUnixTime(Time now) const {
    return m_EpochOffset + std::chrono::duration<double>(now.time_since_epoch()).count();
}

ObservationTime Concentrate::BehaviorTime(Time now) const {
    return {std::chrono::duration<double>(now.time_since_epoch()).count(), ToUnixTime(now)};
}

void Concentrate::WakeScheduler() {
    const std::uint64_t wake = 1;
    if (m_WakeFd >= 0) (void)write(m_WakeFd, &wake, sizeof(wake));
}

void Concentrate::InputChanged() {
    ++m_InputRevision;
    WakeScheduler();
}

void Concentrate::WaitUntilNextDeadline(Time deadline) {
    const int wayland = m_Idle->PrepareWaylandRead();
    pollfd events[] = {{m_WakeFd, POLLIN, 0}, {wayland, POLLIN, 0},
        {m_Idle->LogindFd(), POLLIN, 0}, {m_Notification->Fd(), POLLIN, 0},
        {m_SignalFd, POLLIN, 0}};
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    const int timeout = static_cast<int>(std::clamp(remaining.count(), 0L, 30000L));
    poll(events, std::size(events), timeout);
    m_Idle->FinishWaylandRead(events[1].revents & (POLLIN | POLLHUP | POLLERR));
    if (events[0].revents & POLLIN) {
        std::uint64_t value;
        (void)read(m_WakeFd, &value, sizeof(value));
    }
    if (events[4].revents & POLLIN) m_Shutdown = true;
}

bool Concentrate::SetMonitoring(MonitoringMode mode, bool explicitPrivacy, bool automatic) {
    std::lock_guard lock(m_ControlMutex);
    const auto previous = m_Mode.load();
    if (previous == MonitoringMode::PrivacyPause && !explicitPrivacy) return false;
    if (automatic && previous != MonitoringMode::Off) return false;
    if (previous == mode) return true;
    m_SQLite->SetBehaviorValue("monitoring_mode", ModeName(mode));
    m_Mode.store(mode);
    if (previous == MonitoringMode::On && mode != MonitoringMode::On) {
        m_MonitoringStoppedAt = Clock::now();
        m_LastPauseMode = mode;
    }
    if (mode == MonitoringMode::Off) m_DisabledSince = Clock::now();
    ++m_MonitoringGeneration;
    if (mode != MonitoringMode::On) {
        m_Assistant->PauseMonitoring();
        std::lock_guard inputs(m_GlobalMutex);
        m_BrowserHint = {};
        m_EditorHint = {};
        m_Fw = {};
    }
    InputChanged();
    return true;
}

void Concentrate::RunMainLoop() {
    auto lastTick = Clock::now();
    m_EpochOffset = WallTime() - std::chrono::duration<double>(lastTick.time_since_epoch()).count();
    auto nextQuery = lastTick;
    auto nextBehavior = lastTick;
    std::uint64_t seenInput = 0, seenMonitoring = m_MonitoringGeneration.load();
    ActivityStatus previousStatus = ActivityStatus::IpcUnavailable;
    PomodoroPhase previousPomodoro = PomodoroPhase::None;
    BehaviorState previousState = BehaviorState::UNKNOWN;
    ActivityContext activity;
    FocusedWindow measured;
    int idleTimeout = m_Adaptive->Config().idleSeconds;

    while (!m_Shutdown) {
        m_Idle->Dispatch();
        m_Notification->Poll();
        if (m_Tray->TakeExitRequested()) break;
        if (m_Tray->TakeOpenUiRequested()) {
            std::system(("xdg-open http://127.0.0.1:" + std::to_string(m_Port) + "/ &").c_str());
        }
        auto now = Clock::now();
        auto mode = m_Mode.load();
        if (m_BehaviorConfigChanged.exchange(false)) {
            std::lock_guard lock(m_BehaviorMutex);
            const auto seconds = m_Adaptive->Config().idleSeconds;
            if (seconds != idleTimeout) {
                idleTimeout = seconds;
                m_Idle->SetTimeout(seconds);
            }
        }
        auto autoResume = Time::max();
        if (mode == MonitoringMode::Off) {
            int minutes;
            {
                std::lock_guard lock(m_BehaviorMutex);
                minutes = m_Adaptive->Config().autoResumeMinutes;
            }
            if (minutes > 0) {
                {
                    std::lock_guard lock(m_ControlMutex);
                    autoResume = m_DisabledSince + std::chrono::minutes(minutes);
                }
                if (now >= autoResume && SetMonitoring(MonitoringMode::On, false, true)) {
                    mode = MonitoringMode::On;
                    m_Notification->SendNotification("concentrate", "Concentrate",
                                                     "Monitoring resumed after the configured pause.");
                }
            }
        }

        const auto monitoring = m_MonitoringGeneration.load();
        const bool modeChanged = seenMonitoring != monitoring;
        const auto idleBoundary = m_Idle->TakeBoundary();
        const bool sessionGap = idleBoundary != IdleBoundary::None;
        const bool ipcGap = m_IpcBoundary.exchange(false);
        const auto realTime = WallTime();
        const bool clockGap = std::abs(ToUnixTime(now) - realTime) > 2;
        const bool boundary = modeChanged || sessionGap || ipcGap || clockGap;
        if (boundary) {
            auto end = lastTick;
            auto ending = DurationEnding::IpcFailure;
            if (clockGap) ending = DurationEnding::ClockChange;
            if (idleBoundary == IdleBoundary::Suspend) ending = DurationEnding::Suspend;
            if (idleBoundary == IdleBoundary::Lock) ending = DurationEnding::Locked;
            if (modeChanged && !sessionGap && !clockGap && !ipcGap) {
                std::lock_guard lock(m_ControlMutex);
                end = std::clamp(m_MonitoringStoppedAt, lastTick, now);
                ending = m_LastPauseMode == MonitoringMode::PrivacyPause
                    ? DurationEnding::PrivacyPause : DurationEnding::Disabled;
            }
            CloseFocusInterval(end);
            UpdateMonitoringInterval(end, std::nullopt);
            {
                std::lock_guard lock(m_BehaviorMutex);
                m_Adaptive->Boundary(BehaviorTime(end), ending);
            }
            m_EpochOffset = realTime - std::chrono::duration<double>(now.time_since_epoch()).count();
            m_RawWindow = {};
            nextQuery = now;
            seenMonitoring = monitoring;
        }

        std::shared_ptr<const PlannedTask> planned, manual;
        std::shared_ptr<const std::vector<RecurringActivity>> recurring;
        ActivityHint browser, editor;
        PomodoroPhase pomodoro;
        Time pomodoroEnds;
        const auto input = m_InputRevision.load();
        {
            std::lock_guard lock(m_GlobalMutex);
            if (sessionGap || clockGap) {
                m_BrowserHint = {};
                m_EditorHint = {};
            }
            planned = m_Task;
            manual = m_ManualTask;
            recurring = m_DailyActivities;
            browser = m_BrowserHint;
            editor = m_EditorHint;
            pomodoro = m_Pomodoro;
            pomodoroEnds = m_PomodoroEnds;
        }
        if (now >= pomodoroEnds) pomodoro = PomodoroPhase::None;
        const bool eventDriven = m_Window->IsEventStreamRunning();
        const bool canRead = mode == MonitoringMode::On && !m_Idle->Locked() &&
                             !m_Idle->Suspended() && pomodoro != PomodoroPhase::Break;
        bool changed = boundary || input != seenInput;
        if (canRead) {
            if (m_FocusDirty.exchange(false) || now >= nextQuery) {
                auto window = m_Window->GetFocusedWindow();
                const bool windowChanged = window != m_RawWindow;
                const bool pendingHint = (browser.focused && browser.windowApp.empty()) ||
                                         (editor.focused && editor.windowApp.empty());
                if (windowChanged || pendingHint) {
                    const auto attach = [&](ActivityHint &hint, bool browserHint) {
                        if (!hint.focused) return;
                        if (hint.windowApp.empty() && now - hint.at < 2s && window.valid &&
                            (browserHint ? ContextAnalyzer::IsBrowser(window.app_id) :
                                           IsEditorWindow(window.app_id))) {
                            hint.windowId = window.window_id;
                            hint.windowApp = window.app_id;
                        } else if (hint.windowId != window.window_id || hint.windowApp != window.app_id) {
                            hint = {};
                        }
                    };
                    std::lock_guard lock(m_GlobalMutex);
                    attach(m_BrowserHint, true);
                    attach(m_EditorHint, false);
                    browser = m_BrowserHint;
                    editor = m_EditorHint;
                    m_RawWindow = std::move(window);
                    changed = true;
                }
                nextQuery = now + (eventDriven ? safetyPollEvery : std::chrono::seconds(m_Ping));
            }
        } else {
            if (m_RawWindow.valid) {
                m_RawWindow = {};
                nextQuery = now;
                changed = true;
            }
        }

        const auto status = ResolveActivityStatus(mode == MonitoringMode::PrivacyPause,
            mode == MonitoringMode::On, m_Idle->Suspended(), m_Idle->Locked(),
            pomodoro == PomodoroPhase::Break, m_Idle->Inactive(), m_RawWindow);
        if (status != previousStatus || pomodoro != previousPomodoro) changed = true;
        std::unique_lock control(m_ControlMutex);
        if (m_MonitoringGeneration.load() != monitoring || mode != m_Mode.load()) continue;

        const auto observedAt = ToUnixTime(now);
        std::optional<Intervention> intervention;
        auto state = BehaviorState::UNKNOWN;
        if (changed || now >= nextBehavior) {
            std::lock_guard lock(m_BehaviorMutex);
            m_Adaptive->Expire(observedAt);
            if (changed) {
                const auto previousActivity = std::exchange(activity, {});
                measured = {};
                if ((status == ActivityStatus::Active || status == ActivityStatus::Inactive) &&
                    m_RawWindow.valid) {
                    auto observed = m_RawWindow;
                    const auto matches = [&](const ActivityHint &hint) {
                        return hint.focused && hint.windowId == m_RawWindow.window_id &&
                               hint.windowApp == m_RawWindow.app_id;
                    };
                    const auto subject = matches(browser) ? browser.subject : std::string{};
                    const auto project = matches(editor) ? editor.subject : std::string{};
                    // Never fall back to a browser's desktop title (DM previews, account names).
                    if (ContextAnalyzer::IsBrowser(observed.app_id))
                        observed.title = matches(browser) ? browser.title : "";
                    PlannedTask task = planned ? *planned : PlannedTask{};
                    if (manual && (task.title.empty() || manual->title.empty() || manual->title == task.title)) {
                        if (task.title.empty()) {
                            task.title = manual->title;
                            task.Prepare();
                        }
                        task.rules.appIds.insert(task.rules.appIds.end(),
                                                 manual->rules.appIds.begin(), manual->rules.appIds.end());
                        task.rules.titles.insert(task.rules.titles.end(),
                                                 manual->rules.titles.begin(), manual->rules.titles.end());
                    }
                    const auto key = ContextAnalyzer::FeedbackKey(observed, subject, project, task.id);
                    activity = ContextAnalyzer::Classify(observed, subject, project, task, *recurring,
                                                          m_Adaptive->ActivityRule(key),
                                                          &previousActivity);
                    if (matches(browser)) activity.route = browser.title;
                    if (status == ActivityStatus::Active || activity.passive) {
                        measured = std::move(observed);
                        if (!subject.empty()) measured.app_id = subject;
                        measured.category = activity.category.empty() ? "Uncategorized" : activity.category;
                    } else {
                        activity = {};
                        activity.task = task.id;
                        activity.taskCategory = task.category;
                    }
                } else if (status == ActivityStatus::Break && planned) {
                    activity.task = planned->id;
                    activity.taskCategory = planned->category;
                }
            }
            intervention = m_Adaptive->Observe(activity, status, pomodoro, BehaviorTime(now));
            state = m_Adaptive->State();
            nextBehavior = now + (IsSequenceBoundary(status) ? 30s : behaviorSampleEvery);
            if (state != BehaviorState::UNKNOWN && state != previousState)
                nextBehavior = std::min(nextBehavior, now + 8s);
        } else {
            std::lock_guard lock(m_BehaviorMutex);
            state = m_Adaptive->State();
        }
        seenInput = input;
        previousStatus = status;
        previousPomodoro = pomodoro;
        previousState = state;

        FocusState focusState = IDLE;
        if (mode != MonitoringMode::On) focusState = DISABLE;
        else if (measured.valid) {
            if (activity.recurring || activity.relevance >= .7) focusState = FOCUSED;
            else if (state == BehaviorState::DISTRACTION || state == BehaviorState::CONTEXT_SWITCHING)
                focusState = UNFOCUSED;
            else focusState = UNCLASSIFIED;
        }

        if (measured.valid) UpdateFocusInterval(now, focusState, measured);
        else CloseFocusInterval(now);
        if (status == ActivityStatus::Disabled && !m_Idle->Locked() && !m_Idle->Suspended())
            UpdateMonitoringInterval(now, MONITORING_DISABLE);
        else if (measured.valid && mode == MonitoringMode::On)
            UpdateMonitoringInterval(now, MONITORING_ENABLE);
        else
            UpdateMonitoringInterval(now, std::nullopt);
        {
            std::lock_guard lock(m_GlobalMutex);
            if (m_Mode.load() == MonitoringMode::On) {
                m_Fw = measured;
            }
            m_CurrentState = focusState;
        }
        const auto trayState = focusState == UNCLASSIFIED ? IDLE : focusState;
        m_Tray->SetTrayIcon(trayState);

        if (intervention && m_Mode.load() == MonitoringMode::On) SayIntervention(*intervention);
        if (measured.valid && state != BehaviorState::DEEP_WORK && status == ActivityStatus::Active)
            UpdateHydration(now);

        try {
            bool titles, postponed;
            Json estimates;
            {
                std::lock_guard lock(m_BehaviorMutex);
                postponed = m_Adaptive->Postponed(activity.feedbackKey, observedAt);
                titles = m_Adaptive->Config().storeWindowTitles;
                if (status == ActivityStatus::Active) estimates = m_Adaptive->AssessmentContext();
            }
            Json current = {{"status", ActivityStatusName(status)}};
            // Task selection is independent of compositor focus, including during breaks.
            if (mode == MonitoringMode::On) {
                current["task"] = planned && !planned->title.empty() ? planned->title
                                  : manual ? manual->title : "";
                current["task_id"] = planned ? planned->id : activity.task;
            }
            if (status == ActivityStatus::Active && measured.valid) {
                current.update({{"app", m_RawWindow.app_id}, {"title", measured.title},
                    {"window_id", measured.window_id}, {"website", activity.subject},
                    {"focus", pomodoro == PomodoroPhase::Focus}, {"titles", titles},
                    {"route", activity.route}, {"behavior", estimates},
                    {"project", activity.project},
                    {"category", measured.category}, {"state", focusState},
                    {"postponed", postponed}, {"exempt", postponed || activity.ignored || activity.recurring || activity.relevance >= .7}});
            } else if (status == ActivityStatus::Active) current["status"] = "no_window";
            m_Assistant->Observe(current, [this](bool close, std::int64_t id) {
                return m_Window->WindowAction(m_RawWindow, close, id);
            }, [this](const std::string &message) {
                auto *escaped = g_markup_escape_text(message.c_str(), -1);
                m_Notification->SendNotification("concentrate", "Concentrate", escaped);
                g_free(escaped);
            });
        } catch (const std::exception &error) {
            spdlog::warn("Assistant observation failed: {}", error.what());
        }
        PublishLive();
        control.unlock();
        lastTick = now;
        auto deadline = nextBehavior;
        if (canRead) deadline = std::min(deadline, nextQuery);
        if (pomodoro != PomodoroPhase::None) deadline = std::min(deadline, pomodoroEnds);
        if (mode == MonitoringMode::Off) deadline = std::min(deadline, autoResume);
        if (m_FocusInterval) deadline = std::min(deadline, m_FocusInterval->saved + focusFlushEvery);
        if (m_MonitoringInterval)
            deadline = std::min(deadline, m_MonitoringInterval->saved + focusFlushEvery);
        WaitUntilNextDeadline(deadline);
    }

    const auto now = Clock::now();
    CloseFocusInterval(now);
    UpdateMonitoringInterval(now, std::nullopt);
    std::lock_guard lock(m_BehaviorMutex);
    m_Adaptive->Boundary(BehaviorTime(now), DurationEnding::Shutdown);
}

void Concentrate::UpdateFocusInterval(Time now, FocusState state, const FocusedWindow &window) {
    auto tracked = window;
    {
        std::lock_guard lock(m_BehaviorMutex);
        if (!m_Adaptive->Config().storeWindowTitles) tracked.title.clear();
    }
    if (m_FocusInterval && (m_FocusInterval->window != tracked || m_FocusInterval->state != state))
        CloseFocusInterval(now);
    if (!m_FocusInterval) {
        m_FocusInterval = FocusInterval{now, now, state, tracked};
        m_SQLite->InsertEventNew(tracked.app_id, tracked.title, tracked.category, ToUnixTime(now),
                                 ToUnixTime(now), 0, state);
    } else if (now - m_FocusInterval->saved >= focusFlushEvery) {
        const auto duration = std::chrono::duration<double>(now - m_FocusInterval->start).count();
        m_SQLite->UpdateEventNew(tracked.app_id, tracked.title, tracked.category, ToUnixTime(now),
                                 duration, state);
        m_FocusInterval->saved = now;
        std::lock_guard lock(m_GlobalMutex);
        ++m_DataVersion;
    }
}

void Concentrate::CloseFocusInterval(Time now) {
    if (!m_FocusInterval) return;
    const auto interval = std::move(*m_FocusInterval);
    m_FocusInterval.reset();
    if (now <= interval.saved) return;
    const auto duration = std::chrono::duration<double>(now - interval.start).count();
    const auto &window = interval.window;
    if (!m_SQLite->UpdateEventNew(window.app_id, window.title, window.category, ToUnixTime(now),
                                  duration, interval.state)) {
        m_SQLite->InsertEventNew(window.app_id, window.title, window.category, ToUnixTime(interval.start),
                                 ToUnixTime(now), duration, interval.state);
    }
    std::lock_guard lock(m_GlobalMutex);
    ++m_DataVersion;
}

void Concentrate::UpdateMonitoringInterval(Time now, std::optional<MonitoringState> state) {
    if (m_MonitoringInterval) {
        auto &interval = *m_MonitoringInterval;
        const bool close = state != interval.state;
        if ((close && now > interval.saved) || now - interval.saved >= focusFlushEvery) {
            const auto duration = std::chrono::duration<double>(now - interval.start).count();
            m_SQLite->UpdateMonitoringSession(ToUnixTime(now), duration, interval.state);
            interval.saved = now;
            std::lock_guard lock(m_GlobalMutex);
            ++m_DataVersion;
        }
        if (close) m_MonitoringInterval.reset();
    }
    if (state && !m_MonitoringInterval) {
        m_MonitoringInterval = MonitoringInterval{now, now, *state};
        m_SQLite->InsertMonitoringSession(ToUnixTime(now), ToUnixTime(now), 0, *state);
    }
}

void Concentrate::UpdateHydration(Time now) {
    if (now - m_LastWeather >= 3h) {
        {
            std::lock_guard lock(m_GlobalMutex);
            m_WeatherRequested = true;
        }
        m_TaskWork.notify_one();
        m_LastWeather = now;
    }
    if (m_LastHydration == Time{}) {
        m_LastHydration = now;
        return;
    }
    if (now - m_LastHydration < 30min) return;
    m_LastHydration = now;
    m_Notification->SendHydrationPrompt("dialog-question", "Hydration Check",
        fmt::format("Did you drink water? (~{:.2f} L since last reminder)",
                    m_Hydration->GetLiters() / 20),
        [this](const std::string &answer, double prompted, double answered) {
            m_SQLite->InsertHydrationResponse(answer, prompted, answered);
            std::lock_guard lock(m_GlobalMutex);
            ++m_DataVersion;
        });
}

void Concentrate::SayIntervention(const Intervention &item) {
    static constexpr std::array<const char *, 6> titles{
        "Return to your task?", "Several projects in a short time", "Time for a break?",
        "Start a focus session?", "Update your planned task?", "A sustained focus session"};
    static constexpr std::array<const char *, 6> messages{
        "Your current activity has been outside the task for a while.",
        "You have switched between projects several times recently.",
        "You have been working for a while since your last break.",
        "A Pomodoro may help you settle on the activity you want to work on.",
        "If this activity is your priority, you can select it as your planned task.",
        "You stayed with your task across a sustained stretch of work."};
    const auto kind = static_cast<size_t>(item.kind);
    Notification::Actions actions{{"helpful", "Helpful"}, {"not_helpful", "Not helpful"}};
    if (item.kind != InterventionKind::RecognizeFocus) {
        actions.emplace_back("remind_later", "Remind me later");
        actions.emplace_back("intentional", "I'm doing this intentionally");
    }
    if (item.kind == InterventionKind::ReturnToTask || item.kind == InterventionKind::ReviseTask) {
        actions.emplace_back("belongs", "This belongs to my task");
        actions.emplace_back("ignore", "Ignore this activity");
    }

    std::uint64_t generation;
    {
        std::lock_guard lock(m_BehaviorMutex);
        generation = m_BehaviorGeneration;
    }
    const auto monitoring = m_MonitoringGeneration.load();
    auto id = std::make_shared<std::int64_t>(0);
    m_Notification->SendActions("concentrate", titles[kind], messages[kind], actions,
        [this, id, generation, monitoring](std::string_view action) {
            if (*id == 0 || m_MonitoringGeneration.load() != monitoring) return;
            if (const auto feedback = ParseFeedback(action)) {
                std::lock_guard lock(m_BehaviorMutex);
                if (m_BehaviorGeneration == generation && m_Adaptive->Feedback(*id, *feedback, WallTime()))
                    InputChanged();
            }
        },
        [this, id, item, generation, monitoring] {
            std::lock_guard lock(m_BehaviorMutex);
            if (m_BehaviorGeneration == generation && m_MonitoringGeneration.load() == monitoring)
                *id = m_Adaptive->Delivered(item);
        });
}

Json Concentrate::CurrentWindow() {
    std::lock_guard lock(m_GlobalMutex);
    return m_Mode.load() == MonitoringMode::On ? WindowJson(m_Fw, m_CurrentState) : Json::object();
}

Json Concentrate::Settings() {
    std::lock_guard lock(m_GlobalMutex);
    const auto mode = m_Mode.load();
    return {{"monitoring_enabled", mode == MonitoringMode::On}, {"monitoring_mode", ModeName(mode)},
            {"current_task_id", m_TaskId}};
}

void Concentrate::PublishLive() {
    Json live;
    {
        std::lock_guard lock(m_GlobalMutex);
        const auto mode = m_Mode.load();
        live = {{"current", mode == MonitoringMode::On ? WindowJson(m_Fw, m_CurrentState) : Json::object()},
                {"monitoring_enabled", mode == MonitoringMode::On}, {"monitoring_mode", ModeName(mode)},
                {"task_id", m_TaskId}, {"task_version", m_TaskVersion}, {"task_error", m_TaskError},
                {"task_title", !m_Task->title.empty() ? m_Task->title :
                               m_ManualTask ? m_ManualTask->title : ""},
                {"task_ready", m_TaskDocument.is_object()},
                {"data_version", m_DataVersion}, {"pomodoro_version", m_PomodoroVersion}};
    }
    {
        std::lock_guard lock(m_BehaviorMutex);
        live["behavior"] = m_Adaptive->Snapshot();
        live["behavior_version"] = m_Adaptive->HistoryVersion();
    }
    live["idle_protocol"] = m_Idle->WaylandAvailable();
    live["lock_detection"] = m_Idle->LockAvailable();
    m_Live.Publish(live);
}

void Concentrate::UpdatePomodoro(const Json &data) {
    auto phase = PomodoroPhase::None;
    auto ends = Time{};
    if (data.value("is_running", false) && !data.value("is_paused", false)) {
        const auto name = data.value("phase", "");
        const double left = data.value("time_left", 0) -
            std::max(0.0, WallTime() - data.value("updated_at", WallTime()));
        if (left > 0 && left <= 4 * 3600) {
            phase = name.starts_with("focus") ? PomodoroPhase::Focus : PomodoroPhase::Break;
            ends = Clock::now() + std::chrono::milliseconds(static_cast<long>(left * 1000));
        }
    }
    bool changed;
    {
        std::lock_guard lock(m_GlobalMutex);
        changed = m_Pomodoro != phase || std::chrono::abs(m_PomodoroEnds - ends) > 1500ms;
        if (changed) ++m_PomodoroVersion;
        m_Pomodoro = phase;
        m_PomodoroEnds = ends;
    }
    if (changed) InputChanged();
}

void Concentrate::RefreshDailyActivities() {
    auto rows = m_SQLite->FetchRecurringTasks();
    auto recurring = std::make_shared<std::vector<RecurringActivity>>();
    for (const auto &row : rows) {
        const auto name = row.value("name", "");
        if (!name.empty()) recurring->push_back({name,
            {RuleStrings(row, "app_ids"), RuleStrings(row, "app_titles")}});
    }
    {
        std::lock_guard lock(m_ApiCacheMutex);
        m_RecurringTasksCache = std::move(rows);
    }
    {
        std::lock_guard lock(m_GlobalMutex);
        m_DailyActivities = std::move(recurring);
        ++m_DataVersion;
    }
    InputChanged();
}

std::uint64_t Concentrate::SetTask(std::string id) {
    std::uint64_t version;
    {
        std::lock_guard lock(m_GlobalMutex);
        if (m_TaskId == id) return m_TaskVersion;
        m_SQLite->SetBehaviorValue("current_task_id", id);
        m_TaskId = std::move(id);
        auto placeholder = std::make_shared<PlannedTask>();
        placeholder->id = m_TaskId;
        m_Task = std::move(placeholder);
        m_ManualTask.reset();
        m_TaskDocument = {};
        m_TaskError.clear();
        version = ++m_TaskVersion;
        ++m_TaskRequest;
    }
    m_TaskWork.notify_one();
    InputChanged();
    return version;
}

void Concentrate::RefreshTask(bool clearCache) {
    {
        std::lock_guard lock(m_GlobalMutex);
        if (clearCache) {
            m_SQLite->SetBehaviorValue("task_cache", nullptr);
            auto placeholder = std::make_shared<PlannedTask>();
            placeholder->id = m_TaskId;
            m_Task = std::move(placeholder);
            m_TaskDocument = {};
            m_TaskError.clear();
        }
        ++m_TaskVersion;
        ++m_TaskRequest;
    }
    m_TaskWork.notify_one();
    InputChanged();
}

Json Concentrate::TaskDetail(const std::string &id) {
    std::lock_guard lock(m_GlobalMutex);
    if (!id.empty() && id == m_TaskId) return m_TaskDocument;
    return nullptr;
}

void Concentrate::RunTaskWorker(std::stop_token stop) {
    std::uint64_t handled = 0;
    auto retryAt = Time::max();
    auto retryDelay = 30s;
    while (!stop.stop_requested()) {
        std::string id;
        std::uint64_t request;
        bool weather, refresh;
        {
            std::unique_lock lock(m_GlobalMutex);
            m_TaskWork.wait_until(lock, stop, retryAt, [&] {
                return handled != m_TaskRequest || m_WeatherRequested;
            });
            if (stop.stop_requested()) return;
            request = m_TaskRequest;
            refresh = handled != request || Clock::now() >= retryAt;
            if (handled != request) retryDelay = 30s;
            handled = request;
            weather = std::exchange(m_WeatherRequested, false);
            id = m_TaskId;
        }
        if (refresh) retryAt = Time::max();
        if (refresh && !id.empty()) {
            try {
                const auto space = m_Anytype->GetSpaceID();
                auto saved = m_SQLite->BehaviorValue("task_cache");
                auto accept = [&](const Json &task, bool persist) {
                    auto context = std::make_shared<PlannedTask>(PlannedTask::FromTask(task));
                    if (context->id != id) return false;
                    {
                        std::lock_guard lock(m_GlobalMutex);
                        if (request != m_TaskRequest) return false;
                        if (persist)
                            m_SQLite->SetBehaviorValue("task_cache", {{"space", space}, {"task", task}});
                        if (m_TaskDocument == task && m_TaskError.empty()) return true;
                        m_Task = std::move(context);
                        m_TaskDocument = task;
                        m_TaskError.clear();
                        ++m_TaskVersion;
                    }
                    InputChanged();
                    return true;
                };
                if (saved.is_object() && saved.value("space", "") == space && saved.contains("task")) {
                    std::lock_guard lock(m_GlobalMutex);
                    if (request == m_TaskRequest && m_TaskDocument.is_null() &&
                        saved["task"].value("id", "") == id) {
                        m_Task = std::make_shared<PlannedTask>(PlannedTask::FromTask(saved["task"]));
                        m_TaskDocument = saved["task"];
                        ++m_TaskVersion;
                        InputChanged();
                    }
                }
                const auto task = m_Anytype->GetPage(id);
                if (accept(task, true)) m_SQLite->ObserveTask(space,task);
            } catch (const AnytypeError &error) {
                std::lock_guard lock(m_GlobalMutex);
                if (request == m_TaskRequest) {
                    if (error.Status() == 401 || error.Status() == 403 || error.Status() == 404 ||
                        error.Status() == 400) {
                        auto placeholder = std::make_shared<PlannedTask>();
                        placeholder->id = id;
                        m_Task = std::move(placeholder);
                        m_TaskDocument = {};
                        m_SQLite->SetBehaviorValue("task_cache", nullptr);
                    }
                    if (m_TaskError != error.what()) {
                        m_TaskError = error.what();
                        ++m_TaskVersion;
                        InputChanged();
                    }
                }
                if (error.Status() >= 500 || error.Status() == 429) {
                    retryAt = Clock::now() + retryDelay;
                    retryDelay = std::min(retryDelay * 2, 300s);
                }
            } catch (const std::exception &error) {
                spdlog::warn("Could not refresh task context: {}", error.what());
                retryAt = Clock::now() + retryDelay;
            }
        }
        if (weather && !stop.stop_requested()) {
            try {
                m_Hydration->Refresh();
            } catch (const std::exception &error) {
                spdlog::warn("Hydration weather update failed: {}", error.what());
            }
        }
    }
}

std::filesystem::path Concentrate::GetBinaryPath() {
    char buffer[PATH_MAX];
    const auto len = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (len < 0) throw std::runtime_error("Cannot locate the Concentrate executable.");
    buffer[len] = '\0';
    auto path = std::filesystem::path(buffer).parent_path();
    if (path.filename() == "bin") path = path.parent_path() / "share" / "concentrate";
    for (const auto &candidate : {path, std::filesystem::path("/usr/local/share/concentrate"),
                                  std::filesystem::path("/usr/share/concentrate")}) {
        if (std::filesystem::exists(candidate / "index.html")) return candidate;
    }
    return path;
}

std::filesystem::path Concentrate::GetDBPath() {
    const char *data = std::getenv("XDG_DATA_HOME");
    const char *home = std::getenv("HOME");
    if ((!data || !*data) && (!home || !*home)) throw std::runtime_error("HOME is not set.");
    const auto base = data && *data ? std::filesystem::path(data) : std::filesystem::path(home) / ".local/share";
    const auto db = base / "concentrate" / "data.sqlite";
    std::filesystem::create_directories(db.parent_path());
    return db;
}
