#include "adaptive.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <stdexcept>

using Json = nlohmann::json;

namespace {
constexpr double daySeconds = 86400;

bool Worked(BehaviorState state) {
    return state == BehaviorState::FOCUSED_WORK || state == BehaviorState::DEEP_WORK;
}

std::tm LocalTime(double now) {
    const auto time = static_cast<std::time_t>(now);
    std::tm local{};
    localtime_r(&time, &local);
    return local;
}

Json Average(const ExponentialAverage &avg) {
    return {{"mean", avg.mean}, {"deviation", avg.deviation}, {"samples", avg.samples}};
}

ExponentialAverage ReadAverage(const Json &data, const char *name) {
    const auto item = data.find(name);
    if (item == data.end() || !item->is_object()) return {};
    return {item->value("mean", 0.0), item->value("deviation", 0.0), item->value("samples", 0U)};
}

nlohmann::json PredictionJson(const MarkovPrediction &prediction) {
    return {{"probabilities", prediction.probabilities}, {"confidence", prediction.confidence},
            {"samples", prediction.samples}, {"entropy_bits", prediction.entropy},
            {"next", kBehaviorNames[static_cast<size_t>(prediction.next)]},
            {"context", prediction.context.empty() ? "global" : prediction.context}};
}
}

BehaviorConfig BehaviorConfig::Parse(const nlohmann::json &data, const BehaviorConfig &defaults) {
    auto result = defaults;
    if (data.is_null()) return result;
    if (!data.is_object()) throw std::invalid_argument("Behavior settings must be a JSON object.");
    const auto bounded = [](const nlohmann::json &in, const char *name, auto current, auto lo, auto hi) {
        using Number = decltype(current);
        if (!in.contains(name)) return current;
        const auto &value = in.at(name);
        if (!value.is_number() || (std::is_integral_v<Number> && !value.is_number_integer()) ||
            value.get<double>() < lo || value.get<double>() > hi)
            throw std::invalid_argument(std::string("Invalid behavior setting ") + name + ".");
        return value.get<Number>();
    };
    const auto model = data.value("model", nlohmann::json::object());
    const auto notify = data.value("notifications", nlohmann::json::object());
    if (!model.is_object() || !notify.is_object())
        throw std::invalid_argument("Model and notification settings must be JSON objects.");
    auto &m = result.model;
    m.smoothing = bounded(model, "smoothing", m.smoothing, .01, 20.);
    m.halfLifeDays = bounded(model, "half_life_days", m.halfLifeDays, 0., 365.);
    m.learningRate = bounded(model, "learning_rate", m.learningRate, .01, 5.);
    m.minimumSamples = bounded(model, "minimum_samples", m.minimumSamples, 1, 1000);
    m.contextMinimumSamples = bounded(model, "context_minimum_samples", m.contextMinimumSamples, 2, 2000);
    m.timeOfDay = model.value("time_of_day", m.timeOfDay);
    m.weekday = model.value("weekday", m.weekday);
    m.project = model.value("project", m.project);
    m.category = model.value("category", m.category);
    m.pomodoro = model.value("pomodoro", m.pomodoro);
    auto &n = result.notifications;
    n.enabled = notify.value("enabled", n.enabled);
    n.minimumConfidence = bounded(notify, "confidence", n.minimumConfidence, .1, .99);
    n.distractionSeconds = bounded(notify, "distraction_seconds", n.distractionSeconds, 30, 3600);
    n.cooldownMinutes = bounded(notify, "cooldown_minutes", n.cooldownMinutes, 1, 180);
    n.hourlyLimit = bounded(notify, "hourly_limit", n.hourlyLimit, 1, 10);
    n.dailyLimit = bounded(notify, "daily_limit", n.dailyLimit, 1, 24);
    result.baselineRate = bounded(data, "baseline_rate", result.baselineRate, .01, 1.);
    result.retentionDays = bounded(data, "retention_days", result.retentionDays, 1, 365);
    result.idleSeconds = bounded(data, "idle_seconds", result.idleSeconds, 30, 3600);
    result.autoResumeMinutes = bounded(data, "auto_resume_minutes", result.autoResumeMinutes, 0, 1440);
    result.learningEnabled = data.value("learning_enabled", result.learningEnabled);
    result.storeWindowTitles = data.value("store_window_titles", result.storeWindowTitles);
    if (data.contains("observation_windows")) {
        auto windows = data.at("observation_windows").get<std::vector<int>>();
        if (windows.empty() || windows.size() > 6 || std::ranges::any_of(windows,
            [](int minutes) { return minutes < 1 || minutes > 60; }))
            throw std::invalid_argument("Choose one to six observation windows between 1 and 60 minutes.");
        std::ranges::sort(windows);
        windows.erase(std::unique(windows.begin(), windows.end()), windows.end());
        result.observationWindows = std::move(windows);
    }
    return result;
}

nlohmann::json BehaviorConfig::Json() const {
    return {{"model", {{"smoothing", model.smoothing}, {"half_life_days", model.halfLifeDays},
             {"learning_rate", model.learningRate}, {"minimum_samples", model.minimumSamples},
             {"context_minimum_samples", model.contextMinimumSamples}, {"time_of_day", model.timeOfDay},
             {"weekday", model.weekday}, {"project", model.project}, {"category", model.category},
             {"pomodoro", model.pomodoro}}},
            {"notifications", {{"enabled", notifications.enabled}, {"confidence", notifications.minimumConfidence},
             {"distraction_seconds", notifications.distractionSeconds}, {"cooldown_minutes", notifications.cooldownMinutes},
             {"hourly_limit", notifications.hourlyLimit}, {"daily_limit", notifications.dailyLimit}}},
            {"observation_windows", observationWindows}, {"baseline_rate", baselineRate},
            {"retention_days", retentionDays}, {"idle_seconds", idleSeconds},
            {"auto_resume_minutes", autoResumeMinutes}, {"learning_enabled", learningEnabled},
            {"store_window_titles", storeWindowTitles}};
}

AdaptiveMonitor::AdaptiveMonitor(SQLite &db, double now) : m_Db(db), m_Last(now), m_LastFlush(now) {
    m_Config = BehaviorConfig::Parse(db.BehaviorValue("config"), {});
    const auto since = db.BehaviorValue("model_since");
    if (since.is_number()) m_ModelSince = since.get<double>();
    m_Markov.Configure(m_Config.model);
    m_Markov.Load(db.LoadMarkovCounts());
    Expire(now);
    m_Tracker.Seed(db.RecentBehavior(now));
    const auto stored = db.BehaviorValue("baselines");
    m_Baselines.sessionSeconds = ReadAverage(stored, "session");
    m_Baselines.projectSwitchesPerHour = ReadAverage(stored, "switches");
    m_Baselines.focusSeconds = ReadAverage(stored, "focus");
    m_Baselines.distractionSeconds = ReadAverage(stored, "distraction");
    m_Baselines.returnSeconds = ReadAverage(stored, "return");
    if (const auto buckets = stored.find("time_of_day"); buckets != stored.end() && buckets->is_array()) {
        for (size_t i = 0; i < std::min(buckets->size(), m_Baselines.timeOfDay.size()); ++i) {
            const auto &bucket = buckets->at(i);
            if (bucket.is_object()) m_Baselines.timeOfDay[i] = {
                bucket.value("focused", 0.0), bucket.value("observed", 0.0)};
        }
    }
    LoadDecisions(now);
    db.RecordOutcome(0, "unobserved", now);
}

void AdaptiveMonitor::LoadDecisions(double now) {
    m_Decision = DecisionEngine(m_Config.notifications);
    for (const auto &item : m_Db.RecentInterventions(now - daySeconds)) m_Decision.Delivered(item);
    for (const auto &item : m_Db.LoadInterventionFeedback(now - m_Config.retentionDays * daySeconds))
        m_Decision.Feedback(item);
}

nlohmann::json AdaptiveMonitor::BaselinesJson() const {
    Json buckets = Json::array();
    for (const auto &bucket : m_Baselines.timeOfDay)
        buckets.push_back({{"focused", bucket.focusedSeconds}, {"observed", bucket.observedSeconds}});
    return {{"session", Average(m_Baselines.sessionSeconds)}, {"switches", Average(m_Baselines.projectSwitchesPerHour)},
            {"focus", Average(m_Baselines.focusSeconds)}, {"distraction", Average(m_Baselines.distractionSeconds)},
            {"return", Average(m_Baselines.returnSeconds)}, {"time_of_day", buckets}};
}

ModelContext AdaptiveMonitor::Context(const ActivityContext &a, PomodoroPhase pomodoro, double now) {
    const auto local = LocalTime(now);
    return {local.tm_hour / 6, local.tm_wday, a.project, a.taskCategory, pomodoro != PomodoroPhase::None};
}

void AdaptiveMonitor::Accumulate(const BehaviorInterval &interval, double until) {
    double from = std::max(interval.start, m_BaselineThrough);
    if (interval.activity.app.empty() || until <= from) return;
    while (from < until) {
        auto local = LocalTime(from);
        const auto bucket = local.tm_hour / 6;
        local.tm_hour = (bucket + 1) * 6;
        local.tm_min = local.tm_sec = 0;
        local.tm_isdst = -1;
        const double next = static_cast<double>(std::mktime(&local));
        const double end = next > from ? std::min(until, next) : until;
        auto &baseline = m_Baselines.timeOfDay[static_cast<size_t>(bucket)];
        baseline.observedSeconds += end - from;
        if (Worked(interval.state)) baseline.focusedSeconds += end - from;
        from = end;
    }
    m_BaselineThrough = until;
    m_BaselinesDirty = true;
}

void AdaptiveMonitor::CloseInterval(double now) {
    if (!m_Open) return;
    m_Open->end = std::max(m_Open->start, now);
    if (m_Open->end > m_Open->start) {
        Accumulate(*m_Open, m_Open->end);
        m_Intervals.push_back(std::move(*m_Open));
    }
    m_Open.reset();
}

void AdaptiveMonitor::UpdateStateBaselines(BehaviorState next, ActivityStatus status, double now) {
    const auto rate = m_Config.baselineRate;
    if (Worked(next) && !Worked(m_State)) m_FocusedSince = now;
    if (!m_Config.learningEnabled) return;
    if (Worked(m_State) && !Worked(next) && now > m_FocusedSince) {
        m_Baselines.focusSeconds.Add(now - m_FocusedSince, rate);
        m_BaselinesDirty = true;
    }
    if (m_State == BehaviorState::DISTRACTION && next != m_State && now > m_StateSince) {
        m_Baselines.distractionSeconds.Add(now - m_StateSince, rate);
        m_BaselinesDirty = true;
    }
    if (m_Status == ActivityStatus::Active && status != ActivityStatus::Active &&
        m_Features.sessionSeconds >= 60) {
        m_Baselines.sessionSeconds.Add(m_Features.sessionSeconds, rate);
        if (!m_Features.windows.empty() && m_Features.windows.back().observedSeconds >= 300) {
            const auto &window = m_Features.windows.back();
            m_Baselines.projectSwitchesPerHour.Add(window.projectSwitches * 3600.0 /
                                                  window.observedSeconds, rate);
        }
        m_BaselinesDirty = true;
    }
}

std::optional<Intervention> AdaptiveMonitor::Observe(const ActivityContext &activity,
                                                     ActivityStatus status, PomodoroPhase pomodoro,
                                                     double now) {
    if (now < m_Last) Boundary(m_Last);
    m_Last = now;
    const bool unavailable = IsSequenceBoundary(status) || activity.ignored;
    if (unavailable) m_Tracker.Boundary(now);
    else m_Tracker.Observe(activity, status, pomodoro, now);

    const auto beforeReturn = m_Features.lastReturnSeconds;
    auto features = unavailable ? BehaviorFeatures{} : m_Tracker.Features(now, m_Config.observationWindows);
    if (features.lastReturnSeconds && m_Config.learningEnabled && m_Activity.relevance < .7 &&
        activity.relevance >= .7 && (features.lastReturnSeconds != beforeReturn ||
                                    m_Features.outsideStreakSeconds > 0)) {
        m_Baselines.returnSeconds.Add(*features.lastReturnSeconds, m_Config.baselineRate);
        m_BaselinesDirty = true;
    }
    const auto state = BehaviorTracker::Infer(activity, features, status);
    const bool finishedDeepWork = m_State == BehaviorState::DEEP_WORK && state == BehaviorState::BREAK;
    UpdateStateBaselines(state, status, now);
    if (m_State != state || status != m_Status) m_StateSince = now;
    m_State = state;
    m_Status = status;
    m_Activity = unavailable ? ActivityContext{} : activity;
    m_Features = std::move(features);
    m_Context = Context(m_Activity, pomodoro, now);

    if (unavailable) {
        m_Sequence.Boundary();
        m_Unusual = false;
    } else if (m_Config.learningEnabled) {
        if (const auto transition = m_Sequence.Observe(state, m_Context, now)) {
            m_Unusual = m_Markov.Unusual(*transition);
            m_Transitions.push_back({*transition, m_Markov.Learn(*transition), m_Unusual});
        } else if (state == BehaviorState::UNKNOWN) {
            m_Unusual = false;
        }
    }

    const bool record = m_Config.learningEnabled && !unavailable;
    if (m_Open && (!record || m_Open->state != state || m_Open->activity != activity ||
                   m_Open->pomodoro != pomodoro)) CloseInterval(now);
    if (record && !m_Open) {
        m_Open = BehaviorInterval{now, now, state, activity, pomodoro};
        m_BaselineThrough = now;
    }
    m_Prediction = m_Markov.Predict(state, m_Context, now);
    ObserveOutcomes(activity, status, now);
    if (now - m_LastFlush >= 30 || m_Intervals.size() >= 32) Flush(now, now - m_LastFlush >= 60);
    if (unavailable || (now < m_NextDecision && !finishedDeepWork)) return std::nullopt;

    auto decision = m_Decision.Decide(now, status, state, now - m_StateSince, activity, m_Features,
                                     m_Baselines, m_Prediction, finishedDeepWork);
    if (decision) m_NextDecision = now + 30;
    return decision;
}

void AdaptiveMonitor::Boundary(double now) {
    UpdateStateBaselines(BehaviorState::UNKNOWN, ActivityStatus::IpcUnavailable, now);
    CloseInterval(now);
    m_Tracker.Boundary(now);
    m_Sequence.Boundary();
    ObserveOutcomes({}, ActivityStatus::IpcUnavailable, now);
    m_State = BehaviorState::UNKNOWN;
    m_Status = ActivityStatus::IpcUnavailable;
    m_StateSince = now;
    m_Unusual = false;
    m_Activity = {};
    m_Features = {};
    m_Prediction = {};
    Flush(now);
}

void AdaptiveMonitor::Flush(double now, bool checkpoint) {
    if (checkpoint && m_Open && now > m_Open->end) {
        Accumulate(*m_Open, now);
        m_Open->end = now;
        m_Intervals.push_back(*m_Open);
    }
    if (m_Intervals.empty() && m_Transitions.empty() && !m_BaselinesDirty) return;
    m_Db.SaveBehavior(m_Intervals, m_Transitions, m_BaselinesDirty ? BaselinesJson() : Json());
    m_Intervals.clear();
    m_Transitions.clear();
    m_BaselinesDirty = false;
    m_LastFlush = now;
    ++m_HistoryVersion;
}

void AdaptiveMonitor::Rebuild(double since, const BehaviorConfig &config,
                               const nlohmann::json &saveConfig, std::optional<double> watermark) {
    MarkovChain rebuilt(config.model);
    for (const auto &event : m_Db.LoadBehaviorTransitions(since)) rebuilt.Learn(event);
    m_Db.ReplaceMarkovCounts(rebuilt.Counts(), saveConfig, watermark);
    m_Markov = std::move(rebuilt);
    m_Sequence.Boundary();
}

void AdaptiveMonitor::ApplyConfig(const BehaviorConfig &config, double now) {
    Flush(now, true);
    const auto oldModel = m_Config.Json().at("model");
    const auto newConfig = config.Json();
    const auto cutoff = now - config.retentionDays * daySeconds;
    if (oldModel != newConfig.at("model") || config.retentionDays != m_Config.retentionDays) {
        m_Db.PruneBehavior(cutoff);
        Rebuild(std::max(cutoff, m_ModelSince), config, newConfig);
    } else {
        m_Db.SetBehaviorValue("config", newConfig);
    }
    if (config.learningEnabled != m_Config.learningEnabled) Boundary(now);
    const bool rebuildFeedback = config.retentionDays != m_Config.retentionDays;
    m_Config = config;
    if (rebuildFeedback) LoadDecisions(now);
    else m_Decision.Configure(config.notifications);
    ++m_HistoryVersion;
}

void AdaptiveMonitor::Maintain(std::string_view operation, double now) {
    if (operation == "delete") {
        m_Db.ClearLearnedBehavior();
        m_Tracker = {};
        m_Sequence.Boundary();
        m_Markov.Reset();
        m_Decision = DecisionEngine(m_Config.notifications);
        m_Baselines = {};
        m_Intervals.clear();
        m_Transitions.clear();
        m_Outcomes.clear();
        m_Open.reset();
        m_ModelSince = 0;
        m_BaselinesDirty = false;
        m_Activity = {};
        m_Features = {};
        m_State = BehaviorState::UNKNOWN;
        m_StateSince = now;
        m_FocusedSince = 0;
        m_NextDecision = 0;
        m_Prediction = {};
        m_Unusual = false;
    } else {
        Flush(now, true);
        if (operation == "reset") {
            m_Db.ReplaceMarkovCounts({}, nullptr, now);
            m_ModelSince = now;
            m_Markov.Reset();
            m_Sequence.Boundary();
        } else if (operation == "retrain") {
            Rebuild(now - m_Config.retentionDays * daySeconds, m_Config, nullptr, 0);
            m_ModelSince = 0;
        } else {
            throw std::invalid_argument("Choose reset, retrain or delete.");
        }
    }
    ++m_HistoryVersion;
}

void AdaptiveMonitor::Expire(double now) {
    if (now - m_LastPrune < daySeconds) return;
    Flush(now, false);
    const auto cutoff = now - m_Config.retentionDays * daySeconds;
    if (m_Db.PruneBehavior(cutoff) || m_Db.BehaviorValue("model_dirty") == true)
        Rebuild(std::max(cutoff, m_ModelSince), m_Config, nullptr);
    if (m_LastPrune > 0) LoadDecisions(now);
    m_LastPrune = now;
}

std::int64_t AdaptiveMonitor::Delivered(const Intervention &item) {
    const bool track = item.kind == InterventionKind::ReturnToTask || item.kind == InterventionKind::ReviseTask;
    m_Decision.Delivered(item);
    const auto id = m_Db.LogIntervention(item, track);
    if (track) m_Outcomes.push_back({id, item.task, item.at});
    ++m_HistoryVersion;
    return id;
}

bool AdaptiveMonitor::Feedback(std::int64_t id, FeedbackAction action, double now) {
    if (const auto feedback = m_Db.RecordFeedback(id, action, now)) {
        m_Decision.Feedback(*feedback);
        ++m_HistoryVersion;
        return true;
    }
    return false;
}

void AdaptiveMonitor::ObserveOutcomes(const ActivityContext &activity, ActivityStatus status,
                                      double now) {
    for (auto it = m_Outcomes.begin(); it != m_Outcomes.end();) {
        std::string_view result;
        if (status != ActivityStatus::Active || activity.task != it->task || activity.ignored)
            result = "unobserved";
        else if (activity.relevance >= .7 && (now <= it->sent + 180 || it->returnedAt > 0)) {
            if (it->returnedAt == 0) it->returnedAt = now;
            else if (now - it->returnedAt >= 10 && it->returnedAt <= it->sent + 180)
                result = "returned";
        } else {
            it->returnedAt = 0;
        }
        if (result.empty() && now >= it->sent + 180 && it->returnedAt == 0) result = "no_return";
        if (!result.empty()) {
            m_Db.RecordOutcome(it->id, result, now);
            it = m_Outcomes.erase(it);
            ++m_HistoryVersion;
        } else {
            ++it;
        }
    }
}

nlohmann::json AdaptiveMonitor::Snapshot() const {
    Json windows = Json::array();
    for (const auto &w : m_Features.windows) {
        windows.push_back({{"minutes", w.minutes}, {"observed_seconds", w.observedSeconds},
            {"aligned_seconds", w.alignedSeconds}, {"outside_seconds", w.outsideSeconds},
            {"unknown_seconds", w.unknownSeconds}, {"average_seconds", w.averageSeconds},
            {"median_seconds", w.medianSeconds}, {"project_entropy", w.projectEntropy},
            {"category_entropy", w.categoryEntropy}, {"app_switches", w.appSwitches},
            {"project_switches", w.projectSwitches}, {"category_switches", w.categorySwitches},
            {"task_switches", w.taskSwitches}, {"short_activities", w.shortActivities},
            {"repeated_app_transitions", w.repeatedAppTransitions}});
    }
    const auto &usual = m_Baselines.timeOfDay[static_cast<size_t>(m_Context.timeOfDay)];
    const auto ratio = usual.observedSeconds > 0 ? Json(usual.focusedSeconds / usual.observedSeconds) : Json();
    const auto recent = std::ranges::min_element(m_Features.windows, {}, &WindowFeatures::minutes);
    const bool unusualSwitching = recent != m_Features.windows.end() &&
        recent->observedSeconds >= 180 && m_Baselines.projectSwitchesPerHour.Unusual(
            recent->projectSwitches * 3600.0 / recent->observedSeconds, 12);
    const bool unusualDuration = m_Baselines.sessionSeconds.samples >= 8 &&
        m_Features.sessionSeconds > m_Baselines.sessionSeconds.mean &&
        m_Baselines.sessionSeconds.Unusual(m_Features.sessionSeconds, 900);
    return {{"state", kBehaviorNames[static_cast<size_t>(m_State)]}, {"status", ActivityStatusName(m_Status)},
            {"state_since", m_StateSince}, {"activity_seconds", m_Features.activitySeconds},
            {"aligned_streak_seconds", m_Features.alignedStreakSeconds},
            {"task_seconds", m_Features.plannedTaskSeconds}, {"session_seconds", m_Features.sessionSeconds},
            {"since_break_seconds", m_Features.sinceBreakSeconds}, {"recent_apps", m_Features.recentApps},
            {"return_latency_seconds", m_Features.lastReturnSeconds ? Json(*m_Features.lastReturnSeconds) : Json()},
            {"pomodoro", static_cast<int>(m_Features.pomodoro)}, {"project", m_Activity.project},
            {"category", m_Activity.category}, {"subject", m_Activity.subject},
            {"evidence", m_Activity.evidence},
            {"alignment", m_Activity.relevance >= 0 ? Json(m_Activity.relevance) : Json()},
            {"prediction", PredictionJson(m_Prediction)}, {"unusual_transition", m_Unusual},
            {"unusual_switching", unusualSwitching}, {"unusual_session_duration", unusualDuration},
            {"historical_focus_ratio", ratio}, {"windows", windows}};
}

nlohmann::json AdaptiveMonitor::Model(unsigned steps, double now) const {
    Json matrix = Json::array();
    for (const auto &row : m_Markov.Matrix(m_Context, now)) matrix.push_back(PredictionJson(row));
    return {{"states", kBehaviorNames}, {"matrix", matrix}, {"steps", steps},
            {"forecast", PredictionJson(m_Markov.Predict(m_State, m_Context, now, steps))},
            {"baselines", BaselinesJson()}};
}
