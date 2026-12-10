#pragma once

#include <array>
#include <deque>
#include <optional>
#include <string_view>
#include <vector>

#include "context_analyzer.hpp"

enum class BehaviorState {
    DEEP_WORK, FOCUSED_WORK, EXPLORATION, CONTEXT_SWITCHING, DISTRACTION, BREAK, IDLE, UNKNOWN
};
inline constexpr size_t kBehaviorStates = 8;
inline constexpr std::array<std::string_view, kBehaviorStates> kBehaviorNames{
    "DEEP_WORK", "FOCUSED_WORK", "EXPLORATION", "CONTEXT_SWITCHING",
    "DISTRACTION", "BREAK", "IDLE", "UNKNOWN"
};

enum class ActivityStatus {
    Active, NoWindow, Inactive, Locked, Suspended, Break, Disabled, PrivacyPause, IpcUnavailable
};
std::string_view ActivityStatusName(ActivityStatus status);
ActivityStatus ResolveActivityStatus(bool privacy, bool enabled, bool asleep, bool locked,
                                     bool onBreak, bool inactive, const FocusedWindow &window);
bool IsSequenceBoundary(ActivityStatus status);

enum class PomodoroPhase { None, Focus, Break };

struct BehaviorInterval {
    double start = 0;
    double end = 0;
    BehaviorState state = BehaviorState::UNKNOWN;
    ActivityContext activity;
    PomodoroPhase pomodoro = PomodoroPhase::None;
};

struct WindowFeatures {
    int minutes = 0;
    double observedSeconds = 0;
    double averageSeconds = 0;
    double medianSeconds = 0;
    double alignedSeconds = 0;
    double outsideSeconds = 0;
    double unknownSeconds = 0;
    double projectEntropy = 0;
    double categoryEntropy = 0;
    int appSwitches = 0;
    int projectSwitches = 0;
    int categorySwitches = 0;
    int taskSwitches = 0;
    int shortActivities = 0;
    int repeatedAppTransitions = 0;
};

struct BehaviorFeatures {
    double activitySeconds = 0;
    double plannedTaskSeconds = 0;
    double alignedStreakSeconds = 0;
    double outsideStreakSeconds = 0;
    double sinceBreakSeconds = 0;
    double sessionSeconds = 0;
    std::optional<double> lastReturnSeconds;
    std::vector<WindowFeatures> windows;
    std::vector<std::string> recentApps;
    PomodoroPhase pomodoro = PomodoroPhase::None;
};

struct ExponentialAverage {
    double mean = 0;
    double deviation = 0;
    unsigned samples = 0;

    void Add(double value, double rate);
    bool Unusual(double value, double minimumDifference) const;
};

struct BehaviorBaselines {
    ExponentialAverage sessionSeconds;
    ExponentialAverage projectSwitchesPerHour;
    ExponentialAverage focusSeconds;
    ExponentialAverage distractionSeconds;
    ExponentialAverage returnSeconds;
    struct TimeOfDay {
        double focusedSeconds = 0;
        double observedSeconds = 0;
    };
    std::array<TimeOfDay, 4> timeOfDay{};
};

class BehaviorTracker {
  public:
    void Seed(const std::vector<BehaviorInterval> &history);
    void Observe(const ActivityContext &activity, ActivityStatus status, PomodoroPhase pomodoro,
                 double now);
    void Boundary(double now);
    BehaviorFeatures Features(double now, const std::vector<int> &minutes) const;
    static BehaviorState Infer(const ActivityContext &activity, const BehaviorFeatures &features,
                               ActivityStatus status);

  private:
    void Close(double now);
    void Trim(double now);
    WindowFeatures Aggregate(int minutes, double now) const;

    std::deque<BehaviorInterval> m_History;
    std::optional<BehaviorInterval> m_Current;
    ActivityStatus m_Status = ActivityStatus::IpcUnavailable;
    std::string m_Task;
    double m_TaskTotal = 0;
    double m_AlignedSince = -1;
    double m_OutsideSince = -1;
    double m_SessionSince = -1;
    double m_LastBreak = -1;
    std::optional<double> m_LastReturn;
};
