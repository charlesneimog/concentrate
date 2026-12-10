#pragma once

#include <array>
#include <span>

#include "markov.hpp"

inline constexpr size_t kMaxDurationBins = 24;

struct DurationConfig {
    std::vector<int> binEnds{15, 30, 60, 120, 300, 600, 1200, 1800, 2700, 3600, 5400, 7200, 10800};
    std::vector<int> horizons{1, 5, 10, 15, 30, 60}; // Minutes
    int minimumSamples = 8;
    int contextMinimumSamples = 16;
    int edgeMinimumSamples = 6;
};

using StateProbabilities = std::array<double, kPredictiveStates>;

struct DurationWeights {
    StateProbabilities exits{};
    double censored = 0;
    double completedSeconds = 0;
    double completedSquaredSeconds = 0;
    std::int64_t completedCount = 0;
    std::int64_t censoredCount = 0;
    double updatedAt = 0;
};

struct DurationCount {
    std::string context;
    BehaviorState state;
    size_t bin;
    DurationWeights weights;
};

struct DurationBucket {
    std::int64_t completed = 0;
    std::int64_t censored = 0;
    double effectiveCompleted = 0;
    double effectiveCensored = 0;
};

struct DurationCurve {
    std::array<double, kMaxDurationBins> cdf{};
    size_t supportedBins = 0;
};

struct DurationKernel {
    BehaviorState state = BehaviorState::UNKNOWN;
    MarkovPrediction embedded;
    DurationCurve duration;
    std::array<DurationCurve, kPredictiveStates> conditional;
    std::array<std::string, kPredictiveStates> conditionalContext;
    std::array<bool, kPredictiveStates> edgeSpecific{};
    std::array<double, kMaxDurationBins + 1> atRisk{};
    std::array<DurationBucket, kMaxDurationBins + 1> histogram{};
    DurationBucket totals;
    std::optional<double> completedMean;
    std::optional<double> completedVariance;
    std::string context;
    double contextSamples = 0;
    bool contextFallback = false;
};

struct TimedTransition {
    int minutes = 0;
    std::optional<double> remain;
    std::optional<StateProbabilities> direct;
};

struct TemporalPrediction {
    BehaviorState state = BehaviorState::UNKNOWN;
    double elapsed = 0;
    double durationConfidence = 0;
    double conditionalConfidence = 0;
    double transitionConfidence = 0;
    double stateReliability = 0;
    double atRisk = 0;
    std::optional<double> median;
    std::optional<double> percentile10;
    std::optional<double> percentile90;
    std::optional<double> remainingMedian;
    std::optional<double> directFocusMedian;
    std::optional<StateProbabilities> nextGivenElapsed;
    bool unusuallyLong = false;
    std::string context;
    double contextSamples = 0;
    bool contextFallback = false;
    std::vector<TimedTransition> horizons;

    std::optional<double> DirectWithin(int minutes, BehaviorState to) const;
};

struct OccupancyEstimate {
    int minutes;
    StateProbabilities probabilities{};
    double unresolved = 1;
};

class SemiMarkovModel {
  public:
    SemiMarkovModel(MarkovConfig markov = {}, DurationConfig duration = {});
    void ConfigureThresholds(const DurationConfig &config);
    void Load(const std::vector<DurationCount> &counts);
    std::vector<DurationCount> Counts() const;
    std::vector<DurationCount> Learn(const StateDuration &observation);
    DurationKernel Kernel(BehaviorState from, const ModelContext &context,
                          const MarkovPrediction &embedded, double now, double age = 0) const;
    TemporalPrediction Predict(const DurationKernel &kernel, double age, double stateReliability,
                               std::span<const int> minutes) const;
    std::vector<OccupancyEstimate> Occupancy(
        const DurationKernel &current, double age,
        const std::array<DurationKernel, kPredictiveStates> &fresh,
        std::span<const int> minutes) const;
    std::optional<double> FailureAt(const DurationCurve &curve, double seconds) const;

  private:
    struct Bin {
        size_t index;
        DurationWeights weights;
    };
    using Histogram = std::vector<Bin>;
    using StateHistograms = std::array<Histogram, kPredictiveStates>;

    struct EvaluatedHistogram {
        DurationCurve overall;
        std::array<DurationCurve, kPredictiveStates> incidence;
        std::array<double, kMaxDurationBins + 1> atRisk{};
        std::array<DurationBucket, kMaxDurationBins + 1> buckets{};
        DurationBucket totals;
        StateProbabilities edgeSamples{};
        std::optional<double> mean;
        std::optional<double> variance;
    };

    EvaluatedHistogram Evaluate(const Histogram &histogram, double now) const;
    std::optional<double> Quantile(const DurationCurve &curve, double probability) const;
    std::optional<StateProbabilities> IncidenceAt(const DurationKernel &kernel, double seconds) const;
    bool SupportsAge(const DurationCurve &curve, double age) const;

    MarkovConfig m_Markov;
    DurationConfig m_Config;
    StateHistograms m_Global;
    std::unordered_map<std::string, StateHistograms> m_Contexts;
};
