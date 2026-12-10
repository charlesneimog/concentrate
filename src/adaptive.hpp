#pragma once

#include "sqlite.hpp"

struct BehaviorConfig {
    MarkovConfig model;
    DecisionConfig notifications;
    std::vector<int> observationWindows{5, 15, 30, 60};
    double baselineRate = .15;
    int retentionDays = 90;
    int idleSeconds = 300;
    int autoResumeMinutes = 0;
    bool learningEnabled = true;
    bool storeWindowTitles = true;

    static BehaviorConfig Parse(const nlohmann::json &json, const BehaviorConfig &defaults);
    nlohmann::json Json() const;
};

class AdaptiveMonitor {
  public:
    AdaptiveMonitor(SQLite &db, double now);
    std::optional<Intervention> Observe(const ActivityContext &activity, ActivityStatus status,
                                       PomodoroPhase pomodoro, double now);
    void Boundary(double now);
    void Flush(double now, bool checkpoint = false);
    void ApplyConfig(const BehaviorConfig &config, double now);
    void Maintain(std::string_view operation, double now);
    ActivityFeedback ActivityRule(const std::string &key) const { return m_Decision.ActivityRule(key); }
    std::int64_t Delivered(const Intervention &intervention);
    bool Feedback(std::int64_t id, FeedbackAction action, double now);
    nlohmann::json Snapshot() const;
    nlohmann::json Model(unsigned steps, double now) const;
    const BehaviorConfig &Config() const { return m_Config; }
    BehaviorState State() const { return m_State; }
    std::uint64_t HistoryVersion() const { return m_HistoryVersion; }
    void Expire(double now);

  private:
    void CloseInterval(double now);
    void Accumulate(const BehaviorInterval &interval, double until);
    void Rebuild(double since, const BehaviorConfig &config, const nlohmann::json &saveConfig,
                 std::optional<double> watermark = std::nullopt);
    void LoadDecisions(double now);
    void ObserveOutcomes(const ActivityContext &activity, ActivityStatus status, double now);
    void UpdateStateBaselines(BehaviorState next, ActivityStatus status, double now);
    static ModelContext Context(const ActivityContext &activity, PomodoroPhase pomodoro, double now);
    nlohmann::json BaselinesJson() const;

    struct PendingOutcome {
        std::int64_t id;
        std::string task;
        double sent;
        double returnedAt = 0;
    };
    SQLite &m_Db;
    BehaviorConfig m_Config;
    BehaviorTracker m_Tracker;
    StateSequence m_Sequence;
    MarkovChain m_Markov;
    DecisionEngine m_Decision;
    BehaviorBaselines m_Baselines;
    BehaviorFeatures m_Features;
    MarkovPrediction m_Prediction;
    ModelContext m_Context;
    ActivityContext m_Activity;
    ActivityStatus m_Status = ActivityStatus::IpcUnavailable;
    BehaviorState m_State = BehaviorState::UNKNOWN;
    std::optional<BehaviorInterval> m_Open;
    std::vector<BehaviorInterval> m_Intervals;
    std::vector<StoredTransition> m_Transitions;
    std::vector<PendingOutcome> m_Outcomes;
    double m_Last = 0;
    double m_StateSince = 0;
    double m_FocusedSince = 0;
    double m_BaselineThrough = 0;
    double m_LastFlush = 0;
    double m_LastPrune = 0;
    double m_ModelSince = 0;
    double m_NextDecision = 0;
    bool m_BaselinesDirty = false;
    bool m_Unusual = false;
    std::uint64_t m_HistoryVersion = 0;
};
