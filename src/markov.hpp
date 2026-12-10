#pragma once

#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "behavior.hpp"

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
    std::array<double, kBehaviorStates> probabilities{};
    BehaviorState next = BehaviorState::UNKNOWN;
    double samples = 0;
    double confidence = 0;
    double entropy = 0;
    std::string context;
};

class StateSequence {
  public:
    explicit StateSequence(double minimumDwell = 8) : m_MinimumDwell(minimumDwell) {}
    std::optional<BehaviorTransition> Observe(BehaviorState state, const ModelContext &context,
                                              double now);
    void Boundary();

  private:
    double m_MinimumDwell;
    BehaviorState m_Previous = BehaviorState::UNKNOWN;
    BehaviorState m_Candidate = BehaviorState::UNKNOWN;
    ModelContext m_PreviousContext;
    double m_Since = 0;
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
    std::array<MarkovPrediction, kBehaviorStates> Matrix(const ModelContext &context,
                                                        double now) const;
    bool Unusual(const BehaviorTransition &transition) const;

  private:
    struct Count {
        double weight = 0;
        double updatedAt = 0;
    };
    using MatrixCounts = std::array<std::array<Count, kBehaviorStates>, kBehaviorStates>;
    struct ContextCounts {
        // Store only observed edges until there is enough evidence for prediction.
        std::unordered_map<size_t, Count> edges;
    };

    std::vector<std::string> Contexts(const ModelContext &context) const;
    MarkovPrediction Row(BehaviorState from, const std::vector<std::string> &contexts,
                         double now) const;
    double Decayed(const Count &count, double now) const;

    static constexpr size_t kContextLimit = 96;
    MarkovConfig m_Config;
    MatrixCounts m_Global{};
    std::unordered_map<std::string, ContextCounts> m_Contexts;
};
