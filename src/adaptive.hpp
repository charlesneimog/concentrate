#pragma once

#include "sqlite.hpp"

struct BehaviorConfig {
    MarkovConfig model;
    DurationConfig duration;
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
                                       PomodoroPhase pomodoro, ObservationTime time);
    void Boundary(ObservationTime time, DurationEnding ending);
    void Flush(double now, bool checkpoint = false);
    void ApplyConfig(const BehaviorConfig &config, ObservationTime time);
    void Maintain(std::string_view operation, double now);
    bool Postponed(const std::string &key, double now) const { return m_Decision.Postponed(key, now); }
    ActivityFeedback ActivityRule(const std::string &key) const { return m_Decision.ActivityRule(key); }
    std::int64_t Delivered(const Intervention &intervention);
    bool Feedback(std::int64_t id, FeedbackAction action, double now);
    nlohmann::json Snapshot() const;
    nlohmann::json AssessmentContext() const;
    nlohmann::json Model(unsigned steps, double now, std::optional<BehaviorState> durationState,
                         bool includeOccupancy) const;
    const BehaviorConfig &Config() const { return m_Config; }
    BehaviorState State() const { return m_State; }
    std::uint64_t HistoryVersion() const { return m_HistoryVersion; }
    void Expire(double now);

  private:
    void CloseInterval(double now);
    void RecordDuration(StateDuration duration);
    void UpdatePrediction(ObservationTime time);
    void ClearPrediction();
    void RebuildDurations(double since);
    void Accumulate(const BehaviorInterval &interval, double until);
    void Rebuild(double since, const BehaviorConfig &config, const nlohmann::json &saveConfig,
                 std::optional<double> watermark = std::nullopt);
    void LoadDecisions(double now);
    void ObserveOutcomes(const ActivityContext &activity, ActivityStatus status, double now);
    void UpdateSessionBaseline(ActivityStatus status);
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
    SemiMarkovModel m_Durations;
    DecisionEngine m_Decision;
    BehaviorBaselines m_Baselines;
    BehaviorFeatures m_Features;
    MarkovPrediction m_Prediction;
    DurationKernel m_Kernel;
    TemporalPrediction m_Temporal;
    ModelContext m_Context;
    ActivityContext m_Activity;
    ActivityStatus m_Status = ActivityStatus::IpcUnavailable;
    BehaviorState m_State = BehaviorState::UNKNOWN;
    std::optional<BehaviorInterval> m_Open;
    std::vector<BehaviorInterval> m_Intervals;
    std::vector<StoredTransition> m_Transitions;
    std::vector<StoredDuration> m_DurationUpdates;
    std::vector<PendingOutcome> m_Outcomes;
    std::optional<ObservationTime> m_Last;
    double m_KernelAt = 0;
    bool m_PredictionDirty = true;
    double m_StateSince = 0;
    double m_BaselineThrough = 0;
    double m_LastFlush = 0;
    double m_LastPrune = 0;
    double m_ModelSince = 0;
    double m_NextDecision = 0;
    bool m_BaselinesDirty = false;
    bool m_Unusual = false;
    std::uint64_t m_HistoryVersion = 0;
};
