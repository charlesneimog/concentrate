#include "behavior.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace {
constexpr double kHistorySeconds = 60 * 60;
constexpr size_t kMaxIntervals = 4096;

bool Aligned(const ActivityContext &a) { return a.relevance >= .7; }
bool Outside(const ActivityContext &a) { return a.relevance >= 0 && a.relevance <= .4; }

double Entropy(const std::unordered_map<std::string_view, double> &weights) {
    if (weights.size() < 2) return 0;
    double total = 0;
    for (const auto &[key, value] : weights) total += value;
    double entropy = 0;
    for (const auto &[key, value] : weights) {
        const double p = value / total;
        entropy -= p * std::log2(p);
    }
    return std::clamp(entropy / std::log2(weights.size()), 0.0, 1.0);
}
}

std::string_view ActivityStatusName(ActivityStatus status) {
    static constexpr std::array<std::string_view, 9> names{
        "active", "no_window", "inactive", "locked", "suspended", "break",
        "disabled", "privacy_pause", "ipc_unavailable"
    };
    return names[static_cast<size_t>(status)];
}

ActivityStatus ResolveActivityStatus(bool privacy, bool enabled, bool asleep, bool locked,
                                     bool onBreak, bool inactive, const FocusedWindow &window) {
    if (privacy) return ActivityStatus::PrivacyPause;
    if (!enabled) return ActivityStatus::Disabled;
    if (asleep) return ActivityStatus::Suspended;
    if (locked) return ActivityStatus::Locked;
    if (onBreak) return ActivityStatus::Break;
    if (inactive) return ActivityStatus::Inactive;
    if (window.valid) return ActivityStatus::Active;
    return window.status == WindowStatus::NoWindow ? ActivityStatus::NoWindow
                                                    : ActivityStatus::IpcUnavailable;
}

bool IsSequenceBoundary(ActivityStatus status) {
    return status != ActivityStatus::Active && status != ActivityStatus::Break &&
           status != ActivityStatus::Inactive;
}

void ExponentialAverage::Add(double value, double rate) {
    if (!std::isfinite(value) || value < 0) return;
    rate = std::clamp(rate, .001, 1.0);
    if (samples == 0) {
        mean = value;
    } else {
        deviation += rate * (std::abs(value - mean) - deviation);
        mean += rate * (value - mean);
    }
    if (samples < 1000000) ++samples;
}

bool ExponentialAverage::Unusual(double value, double minimumDifference) const {
    return samples >= 8 && std::abs(value - mean) >= std::max(minimumDifference, 3 * deviation);
}

void BehaviorTracker::Seed(const std::vector<BehaviorInterval> &history) {
    m_History = {history.begin(), history.end()};
    if (!m_History.empty()) Trim(m_History.back().end);
}

void BehaviorTracker::Trim(double now) {
    while (!m_History.empty() &&
           (m_History.front().end < now - kHistorySeconds || m_History.size() > kMaxIntervals))
        m_History.pop_front();
}

void BehaviorTracker::Close(double now) {
    if (!m_Current) return;
    if (now > m_Current->start) {
        m_Current->end = now;
        if (Aligned(m_Current->activity) && m_Status == ActivityStatus::Active)
            m_TaskTotal += now - m_Current->start;
        m_History.push_back(std::move(*m_Current));
    }
    m_Current.reset();
}

void BehaviorTracker::Boundary(double now) {
    Close(now);
    m_AlignedSince = m_OutsideSince = m_SessionSince = m_LastBreak = -1;
    m_LastReturn.reset();
    m_Status = ActivityStatus::IpcUnavailable;
    Trim(now);
}

void BehaviorTracker::Observe(const ActivityContext &activity, ActivityStatus status,
                              PomodoroPhase pomodoro, double now) {
    if (IsSequenceBoundary(status)) {
        Boundary(now);
        return;
    }

    if (m_Current && now < m_Current->start) Boundary(now);
    if (m_Task != activity.task) {
        Boundary(now);
        m_Task = activity.task;
        m_TaskTotal = 0;
    }
    if (m_Current && m_Current->activity == activity && m_Status == status &&
        m_Current->pomodoro == pomodoro) return;
    Close(now);
    m_Current = BehaviorInterval{now, now, BehaviorState::UNKNOWN, activity, pomodoro};
    m_Status = status;
    Trim(now);

    if (status == ActivityStatus::Break || status == ActivityStatus::Inactive) {
        m_LastBreak = now;
        m_SessionSince = m_AlignedSince = m_OutsideSince = -1;
        return;
    }
    if (m_SessionSince < 0) m_SessionSince = now;
    if (Aligned(activity)) {
        if (m_OutsideSince >= 0) m_LastReturn = now - m_OutsideSince;
        if (m_AlignedSince < 0) m_AlignedSince = now;
    } else {
        m_AlignedSince = -1;
    }
    if (Outside(activity)) {
        if (m_OutsideSince < 0) m_OutsideSince = now;
    } else {
        m_OutsideSince = -1;
    }
}

WindowFeatures BehaviorTracker::Aggregate(int minutes, double now) const {
    WindowFeatures result;
    result.minutes = minutes;
    const double start = now - minutes * 60;
    std::unordered_map<std::string_view, double> projects, categories;
    std::vector<double> durations;
    const BehaviorInterval *previous = nullptr;
    std::string_view previousDifferentApp;
    const auto add = [&](const BehaviorInterval &interval, double end) {
        const double seconds = std::min(now, end) - std::max(start, interval.start);
        if (seconds <= 0 && &interval != (m_Current ? &*m_Current : nullptr)) return;
        const auto &a = interval.activity;
        if (previous && interval.start - previous->end <= .5) {
            const auto &p = previous->activity;
            if (!p.app.empty() && !a.app.empty() && p.app != a.app) {
                ++result.appSwitches;
                if (a.app == previousDifferentApp) ++result.repeatedAppTransitions;
                previousDifferentApp = p.app;
            }
            if (!p.project.empty() && !a.project.empty() && p.project != a.project)
                ++result.projectSwitches;
            if (!p.category.empty() && !a.category.empty() && p.category != a.category)
                ++result.categorySwitches;
            if (!p.task.empty() && !a.task.empty() && p.task != a.task) ++result.taskSwitches;
        } else {
            previousDifferentApp = {};
        }
        previous = &interval;
        if (a.app.empty() || seconds <= 0) return;
        result.observedSeconds += seconds;
        if (Aligned(a)) result.alignedSeconds += seconds;
        else if (Outside(a)) result.outsideSeconds += seconds;
        else result.unknownSeconds += seconds;
        if (!a.project.empty()) projects[a.project] += seconds;
        if (!a.category.empty()) categories[a.category] += seconds;
        if (end == interval.end && end - interval.start < 20) ++result.shortActivities;
        durations.push_back(seconds);
    };
    auto begin = std::lower_bound(m_History.begin(), m_History.end(), start,
        [](const BehaviorInterval &interval, double time) { return interval.end <= time; });
    for (auto it = begin; it != m_History.end(); ++it) add(*it, it->end);
    if (m_Current) add(*m_Current, now);
    result.projectEntropy = Entropy(projects);
    result.categoryEntropy = Entropy(categories);
    if (!durations.empty()) {
        result.averageSeconds = result.observedSeconds / durations.size();
        auto middle = durations.begin() + durations.size() / 2;
        std::nth_element(durations.begin(), middle, durations.end());
        result.medianSeconds = *middle;
        if (durations.size() % 2 == 0)
            result.medianSeconds = (*middle + *std::max_element(durations.begin(), middle)) / 2;
    }
    return result;
}

BehaviorFeatures BehaviorTracker::Features(double now, const std::vector<int> &minutes) const {
    const auto elapsed = [&](double since) { return since < 0 ? 0 : std::max(0.0, now - since); };
    BehaviorFeatures result;
    result.plannedTaskSeconds = m_TaskTotal;
    if (m_Current) {
        result.activitySeconds = elapsed(m_Current->start);
        result.pomodoro = m_Current->pomodoro;
        if (Aligned(m_Current->activity) && m_Status == ActivityStatus::Active)
            result.plannedTaskSeconds += result.activitySeconds;
    }
    result.alignedStreakSeconds = elapsed(m_AlignedSince);
    result.outsideStreakSeconds = elapsed(m_OutsideSince);
    result.sinceBreakSeconds = elapsed(std::max(m_SessionSince, m_LastBreak));
    result.sessionSeconds = elapsed(m_SessionSince);
    result.lastReturnSeconds = m_LastReturn;
    result.windows.reserve(minutes.size());
    for (const int window : minutes) result.windows.push_back(Aggregate(window, now));
    if (m_Current && !m_Current->activity.app.empty())
        result.recentApps.push_back(m_Current->activity.app);
    for (auto it = m_History.rbegin(); it != m_History.rend() && result.recentApps.size() < 8; ++it) {
        if (now - it->end > kHistorySeconds) break;
        if (!it->activity.app.empty() &&
            (result.recentApps.empty() || result.recentApps.back() != it->activity.app))
            result.recentApps.push_back(it->activity.app);
    }
    std::ranges::reverse(result.recentApps);
    return result;
}

BehaviorState BehaviorTracker::Infer(const ActivityContext &activity,
                                     const BehaviorFeatures &features, ActivityStatus status) {
    if (status == ActivityStatus::Break) return BehaviorState::BREAK;
    if (IsSequenceBoundary(status)) return BehaviorState::UNKNOWN;
    if (status == ActivityStatus::Inactive && !activity.passive) return BehaviorState::IDLE;
    if (activity.ignored || activity.app.empty()) return BehaviorState::UNKNOWN;

    // Require observed project or category changes. App switches alone are ordinary work.
    const auto recent = std::ranges::min_element(features.windows, {}, &WindowFeatures::minutes);
    if (recent != features.windows.end() &&
        recent->projectSwitches + recent->categorySwitches >= 3 && recent->projectSwitches >= 2 &&
        (!Aligned(activity) || activity.evidence == "allowed application or site"))
        return BehaviorState::CONTEXT_SWITCHING;
    if (Aligned(activity) && features.alignedStreakSeconds >= 20 * 60)
        return BehaviorState::DEEP_WORK;
    if (Aligned(activity)) return BehaviorState::FOCUSED_WORK;
    if (status == ActivityStatus::Inactive) return BehaviorState::EXPLORATION;
    if (Outside(activity) && !activity.recurring && features.outsideStreakSeconds >= 45)
        return BehaviorState::DISTRACTION;
    if (activity.recurring || activity.relevance >= 0) return BehaviorState::EXPLORATION;
    return BehaviorState::UNKNOWN;
}
