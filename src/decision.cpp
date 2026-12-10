#include "decision.hpp"

#include <algorithm>

namespace {
constexpr std::array<std::string_view, 6> kinds{
    "return_to_task", "project_switching", "take_break", "start_focus", "revise_task",
    "recognize_focus"
};
constexpr std::array<std::string_view, 6> actions{
    "helpful", "not_helpful", "intentional", "remind_later", "belongs", "ignore"
};
}

std::string_view InterventionName(InterventionKind kind) {
    return kinds[static_cast<size_t>(kind)];
}

std::string_view FeedbackName(FeedbackAction action) {
    return actions[static_cast<size_t>(action)];
}

std::optional<FeedbackAction> ParseFeedback(std::string_view name) {
    const auto match = std::ranges::find(actions, name);
    if (match == actions.end()) return std::nullopt;
    return static_cast<FeedbackAction>(match - actions.begin());
}

std::string DecisionEngine::ResponseKey(InterventionKind kind, const std::string &category) {
    return std::string(InterventionName(kind)) + ":" + category;
}

void DecisionEngine::Delivered(const Intervention &intervention) {
    while (!m_Delivered.empty() && m_Delivered.front() <= intervention.at - 86400)
        m_Delivered.pop_front();
    m_Delivered.push_back(intervention.at);
}

void DecisionEngine::Feedback(const FeedbackRecord &feedback) {
    const auto &item = feedback.intervention;
    if (feedback.action == FeedbackAction::Belongs || feedback.action == FeedbackAction::Ignore) {
        m_ActivityRules[item.activityKey] = feedback.action == FeedbackAction::Belongs
            ? ActivityFeedback::Belongs : ActivityFeedback::Ignore;
    } else if (feedback.action == FeedbackAction::Intentional) {
        m_IntentionalUntil[item.activityKey] = feedback.at + 3600;
    } else if (feedback.action == FeedbackAction::RemindLater) {
        m_SnoozedUntil = std::max(m_SnoozedUntil, feedback.at + 600);
    } else {
        const double score = feedback.action == FeedbackAction::Helpful ? 1 : -1;
        auto &general = m_Responses[ResponseKey(item.kind, "")].preference;
        general += .15 * (score - general);
        if (!item.category.empty()) {
            auto &specific = m_Responses[ResponseKey(item.kind, item.category)].preference;
            specific += .25 * (score - specific);
        }
    }
}

ActivityFeedback DecisionEngine::ActivityRule(const std::string &key) const {
    const auto it = m_ActivityRules.find(key);
    return it == m_ActivityRules.end() ? ActivityFeedback::None : it->second;
}

std::optional<Intervention> DecisionEngine::Decide(
    double now, ActivityStatus status, BehaviorState state, double stateSeconds,
    const ActivityContext &activity, const BehaviorFeatures &features,
    const BehaviorBaselines &baselines, const MarkovPrediction &prediction,
    bool finishedDeepWork) const {
    if (!m_Config.enabled || state == BehaviorState::DEEP_WORK || activity.ignored ||
        now < m_SnoozedUntil || (status != ActivityStatus::Active && status != ActivityStatus::Break))
        return std::nullopt;
    const auto intentional = m_IntentionalUntil.find(activity.feedbackKey);
    if (intentional != m_IntentionalUntil.end() && intentional->second > now) return std::nullopt;
    const auto inLast = [&](double seconds) {
        return std::ranges::count_if(m_Delivered, [&](double at) { return at > now - seconds; });
    };
    if (inLast(3600) >= m_Config.hourlyLimit || inLast(86400) >= m_Config.dailyLimit)
        return std::nullopt;

    const auto &category = activity.taskCategory.empty() ? activity.category : activity.taskCategory;
    const auto preference = [&](InterventionKind kind) {
        double value = 0;
        if (auto it = m_Responses.find(ResponseKey(kind, "")); it != m_Responses.end())
            value += .4 * it->second.preference;
        if (!category.empty()) {
            if (auto it = m_Responses.find(ResponseKey(kind, category)); it != m_Responses.end())
                value += .6 * it->second.preference;
        }
        return value;
    };
    const auto make = [&](InterventionKind kind, double confidence,
                          double duration, double minimum) -> std::optional<Intervention> {
        const double learned = preference(kind);
        const double cool = m_Config.cooldownMinutes * 60 * (1 - .3 * learned);
        if ((!m_Delivered.empty() && now - m_Delivered.back() < cool) ||
            confidence < std::clamp(m_Config.minimumConfidence - .12 * learned, .1, .99) ||
            duration < minimum * (1 - .4 * learned)) return std::nullopt;
        return Intervention{kind, now, activity.task, category, activity.feedbackKey,
                            state, confidence};
    };

    if (finishedDeepWork && status == ActivityStatus::Break)
        return make(InterventionKind::RecognizeFocus, .95, 0, 0);

    if (status == ActivityStatus::Break || state == BehaviorState::UNKNOWN ||
        (activity.passive && activity.relevance < 0)) return std::nullopt;
    const bool pomodoro = features.pomodoro == PomodoroPhase::Focus;
    const auto recent = std::ranges::min_element(features.windows, {}, &WindowFeatures::minutes);
    const bool trusted = prediction.confidence >= m_Config.minimumConfidence;
    const double risk = prediction.probabilities[static_cast<size_t>(BehaviorState::DISTRACTION)];

    if (state == BehaviorState::DISTRACTION && !activity.recurring && !activity.task.empty()) {
        const double confidence = std::max(prediction.confidence,
            activity.strongEvidence ? .9 : (activity.hasTaskRules && !activity.passive ? .66 : 0.0));
        const double usualReturn = baselines.returnSeconds.samples >= 8
            ? std::min(180.0, baselines.returnSeconds.mean + baselines.returnSeconds.deviation) : 0;
        if (!pomodoro && features.outsideStreakSeconds >= 12 * 60)
            return make(InterventionKind::ReviseTask, confidence, features.outsideStreakSeconds, 12 * 60);
        const double threshold = std::max<double>(usualReturn, m_Config.distractionSeconds) *
                                 (pomodoro || (trusted && risk >= .35) ? .8 : 1);
        return make(InterventionKind::ReturnToTask, confidence, features.outsideStreakSeconds, threshold);
    }

    if (state == BehaviorState::CONTEXT_SWITCHING && recent != features.windows.end() &&
        recent->projectSwitches >= 3) {
        const double rate = recent->projectSwitches * 60.0 / recent->minutes;
        if (recent->projectSwitches >= 4 || baselines.projectSwitchesPerHour.Unusual(rate, 12))
            return make(InterventionKind::ProjectSwitching, .82, stateSeconds, 60);
    }

    if (!pomodoro && features.sinceBreakSeconds >= 50 * 60 &&
        state != BehaviorState::FOCUSED_WORK) {
        const double usualSession = baselines.sessionSeconds.samples >= 8
            ? std::clamp(baselines.sessionSeconds.mean, 50 * 60.0, 100 * 60.0) : 50 * 60.0;
        return make(InterventionKind::TakeBreak, .83, features.sinceBreakSeconds, usualSession);
    }

    if (!pomodoro && trusted && risk >= .30 && state == BehaviorState::EXPLORATION &&
        activity.relevance >= .5 && !activity.recurring)
        return make(InterventionKind::StartFocus, prediction.confidence, stateSeconds, 180);

    return std::nullopt;
}
