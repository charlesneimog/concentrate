#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "behavior.hpp"

inline constexpr size_t kPredictiveStates = static_cast<size_t>(BehaviorState::UNKNOWN);
inline constexpr size_t kMaxModelContexts = 96;

constexpr bool IsPredictiveState(BehaviorState state) {
    return static_cast<size_t>(state) < kPredictiveStates;
}

constexpr bool IsAdmissible(BehaviorState from, BehaviorState to) {
    return IsPredictiveState(from) && IsPredictiveState(to) && from != to;
}

struct MarkovConfig {
    double smoothing = 1;
    double halfLifeDays = 30;
    double learningRate = 1;
    int minimumSamples = 8;
    int contextMinimumSamples = 16;
    bool timeOfDay = true;
    bool weekday = true;
    bool project = true;
    bool category = true;
    bool pomodoro = true;
};

struct ModelContext {
    int timeOfDay = 0;
    int weekday = 0;
    std::string project;
    std::string category;
    bool pomodoro = false;

    bool operator==(const ModelContext &) const = default;
};

std::vector<std::string> ModelContexts(const MarkovConfig &config, const ModelContext &context);
double ForgettingFactor(double halfLifeDays, double sampleAt, double now);

struct ObservationTime {
    double steady;
    double wall;
};

enum class DurationEnding {
    Transition, Uncertain, Disabled, PrivacyPause, Shutdown, Suspend, Locked, Missing, IpcFailure,
    ClockChange, SettingsChange, Historical
};

struct StateDuration {
    BehaviorState state = BehaviorState::UNKNOWN;
    BehaviorState next = BehaviorState::UNKNOWN;
    double startedAt = 0;
    double endedAt = 0;
    double seconds = 0;
    ModelContext context;
    DurationEnding ending = DurationEnding::Uncertain;

    bool Completed() const { return IsAdmissible(state, next); }
};

struct BehaviorTransition {
    BehaviorState from = BehaviorState::UNKNOWN;
    BehaviorState to = BehaviorState::UNKNOWN;
    double at = 0;
    ModelContext context;
};

struct MarkovCount {
    std::string context;
    BehaviorState from = BehaviorState::UNKNOWN;
    BehaviorState to = BehaviorState::UNKNOWN;
    double count = 0;
    double updatedAt = 0;
};

struct MarkovPrediction {
    std::array<double, kPredictiveStates> probabilities{};
    BehaviorState next = BehaviorState::UNKNOWN;
    double samples = 0;
    double contextSamples = 0;
    double confidence = 0;
    double entropy = 0;
    std::string context;
    bool contextFallback = false;
};

class StateSequence {
  public:
    explicit StateSequence(double minimumDwell = 8) : m_MinimumDwell(minimumDwell) {}
    std::optional<StateDuration> Observe(BehaviorState state, const ModelContext &context,
                                         ObservationTime now);
    std::optional<StateDuration> Boundary(ObservationTime now, DurationEnding ending);
    BehaviorState Current() const { return m_Current.state; }
    bool Pending() const { return IsPredictiveState(m_Candidate.state); }
    const ModelContext &Context() const { return m_Current.context; }
    double StartedAt() const { return m_Current.start.wall; }
    double Elapsed(double steadyNow) const;

  private:
    struct StateStart {
        BehaviorState state = BehaviorState::UNKNOWN;
        ObservationTime start{};
        ModelContext context;
    };
    std::optional<StateDuration> Finish(ObservationTime end, BehaviorState next,
                                         DurationEnding ending) const;

    double m_MinimumDwell;
    StateStart m_Current;
    StateStart m_Candidate;
    std::optional<ObservationTime> m_Last;
};

class MarkovChain {
  public:
    explicit MarkovChain(MarkovConfig config = {}) : m_Config(config) {}
    void Configure(const MarkovConfig &config) { m_Config = config; }
    void Reset();
    void Load(const std::vector<MarkovCount> &counts);
    std::vector<MarkovCount> Learn(const BehaviorTransition &transition);
    std::vector<MarkovCount> Counts() const;
    MarkovPrediction Predict(BehaviorState from, const ModelContext &context, double now,
                             unsigned steps = 1) const;
    std::array<MarkovPrediction, kPredictiveStates> Matrix(const ModelContext &context,
                                                          double now) const;
    bool Unusual(const BehaviorTransition &transition) const;

  private:
    struct Count {
        double weight = 0;
        double updatedAt = 0;
    };
    using MatrixCounts = std::array<std::array<Count, kPredictiveStates>, kPredictiveStates>;
    struct ContextCounts {
        // Store only observed edges until there is enough evidence for prediction.
        std::unordered_map<size_t, Count> edges;
    };

    MarkovPrediction Row(BehaviorState from, const std::vector<std::string> &contexts,
                         double now) const;
    double Decayed(const Count &count, double now) const;

    MarkovConfig m_Config;
    MatrixCounts m_Global{};
    std::unordered_map<std::string, ContextCounts> m_Contexts;
};
