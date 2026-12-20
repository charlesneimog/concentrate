#pragma once

#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "semimarkov.hpp"

enum class InterventionKind { ReturnToTask, ProjectSwitching, TakeBreak, StartFocus, ReviseTask, RecognizeFocus };
enum class FeedbackAction { Helpful, NotHelpful, Intentional, RemindLater, Belongs, Ignore };

std::string_view InterventionName(InterventionKind kind);
std::string_view FeedbackName(FeedbackAction feedback);
std::optional<FeedbackAction> ParseFeedback(std::string_view name);

struct DecisionConfig {
    bool enabled = true;
    double minimumConfidence = .55;
    int distractionSeconds = 120;
    int cooldownMinutes = 20;
    int hourlyLimit = 2;
    int dailyLimit = 6;
};

struct Intervention {
    InterventionKind kind = InterventionKind::ReturnToTask;
    double at = 0;
    std::string task;
    std::string category;
    std::string activityKey;
    BehaviorState state = BehaviorState::UNKNOWN;
    double confidence = 0;
};

struct FeedbackRecord {
    Intervention intervention;
    FeedbackAction action = FeedbackAction::Helpful;
    double at = 0;
};

class DecisionEngine {
  public:
    explicit DecisionEngine(DecisionConfig config = {}) : m_Config(config) {}
    void Configure(const DecisionConfig &config) { m_Config = config; }
    std::optional<Intervention> Decide(double now, ActivityStatus status, BehaviorState state,
                                       double stateSeconds, const ActivityContext &activity,
                                       const BehaviorFeatures &features, const BehaviorBaselines &baselines,
                                       const TemporalPrediction &prediction, bool finishedDeepWork) const;
    void Delivered(const Intervention &intervention);
    void Feedback(const FeedbackRecord &feedback);
    bool Postponed(const std::string &key, double now) const;
    ActivityFeedback ActivityRule(const std::string &key) const;

  private:
    struct Response {
        double preference = 0;
    };
    static std::string ResponseKey(InterventionKind kind, const std::string &category);

    DecisionConfig m_Config;
    std::deque<double> m_Delivered;
    std::unordered_map<std::string, Response> m_Responses;
    std::unordered_map<std::string, ActivityFeedback> m_ActivityRules;
    std::unordered_map<std::string, double> m_IntentionalUntil;
    double m_SnoozedUntil = 0;
};
