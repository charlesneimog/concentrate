#include "semimarkov.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace {
constexpr double kEpsilon = 1e-10;
constexpr int kOccupancyStep = 30;

size_t Index(BehaviorState state) { return static_cast<size_t>(state); }

double Sum(const StateProbabilities &p) {
    return std::accumulate(p.begin(), p.end(), 0.0);
}

double Probability(double value) { return std::clamp(value, 0.0, 1.0); }

void Decay(DurationWeights &bin, double factor) {
    for (auto &weight : bin.exits) weight *= factor;
    bin.censored *= factor;
    bin.completedSeconds *= factor;
    bin.completedSquaredSeconds *= factor;
}
}

std::optional<double> TemporalPrediction::DirectWithin(int minutes, BehaviorState to) const {
    if (!IsPredictiveState(to)) return std::nullopt;
    const auto match = std::ranges::find(horizons, minutes, &TimedTransition::minutes);
    if (match == horizons.end() || !match->direct) return std::nullopt;
    return (*match->direct)[Index(to)];
}

SemiMarkovModel::SemiMarkovModel(MarkovConfig markov, DurationConfig duration)
    : m_Markov(markov), m_Config(std::move(duration)) {
    const auto &edges = m_Config.binEnds;
    if (edges.empty() || edges.size() > kMaxDurationBins || edges.front() <= 0 ||
        edges.back() > 86400 || std::adjacent_find(edges.begin(), edges.end(), std::greater_equal<>()) != edges.end())
        throw std::invalid_argument("Duration bins need increasing bounds in seconds (maximum 24).");
}

void SemiMarkovModel::ConfigureThresholds(const DurationConfig &config) {
    m_Config.minimumSamples = config.minimumSamples;
    m_Config.contextMinimumSamples = config.contextMinimumSamples;
    m_Config.edgeMinimumSamples = config.edgeMinimumSamples;
}

void SemiMarkovModel::Load(const std::vector<DurationCount> &counts) {
    m_Global = {};
    m_Contexts.clear();
    for (const auto &count : counts) {
        if (!IsPredictiveState(count.state) || count.bin > m_Config.binEnds.size() ||
            !std::isfinite(count.weights.updatedAt) || !std::isfinite(count.weights.censored) ||
            count.weights.censored < 0 || count.weights.completedCount < 0 || count.weights.censoredCount < 0 ||
            !std::isfinite(count.weights.completedSeconds) ||
            !std::isfinite(count.weights.completedSquaredSeconds) ||
            std::ranges::any_of(count.weights.exits, [](double weight) {
                return !std::isfinite(weight) || weight < 0;
            })) continue;
        const auto state = Index(count.state);
        if (count.weights.exits[state] > 0) continue;
        if (count.context.empty()) {
            m_Global[state].push_back({count.bin, count.weights});
        } else if (m_Contexts.size() < kMaxModelContexts || m_Contexts.contains(count.context)) {
            m_Contexts[count.context][state].push_back({count.bin, count.weights});
        }
    }
}

std::vector<DurationCount> SemiMarkovModel::Counts() const {
    std::vector<DurationCount> counts;
    const auto append = [&](const std::string &key, const StateHistograms &group) {
        for (size_t state = 0; state < group.size(); ++state)
            for (const auto &bin : group[state])
                counts.push_back({key, static_cast<BehaviorState>(state), bin.index, bin.weights});
    };
    append({}, m_Global);
    for (const auto &[key, group] : m_Contexts) append(key, group);
    return counts;
}

std::vector<DurationCount> SemiMarkovModel::Learn(const StateDuration &observation) {
    if (!IsPredictiveState(observation.state) ||
        !(observation.next == BehaviorState::UNKNOWN || observation.Completed()) ||
        !std::isfinite(observation.endedAt) || !std::isfinite(observation.seconds) ||
        observation.seconds <= 0) return {};
    const auto state = Index(observation.state);
    const auto &edges = m_Config.binEnds;
    const auto index = static_cast<size_t>(std::lower_bound(edges.begin(), edges.end(), observation.seconds)
                                           - edges.begin());
    const auto contexts = ModelContexts(m_Markov, observation.context);
    std::vector<DurationCount> counts;
    counts.reserve(contexts.size() + 1);
    const auto add = [&](const std::string &key, Histogram &histogram) {
        auto found = std::ranges::find(histogram, index, &Bin::index);
        if (found == histogram.end()) {
            histogram.push_back({index, {}});
            found = std::prev(histogram.end());
        }
        auto &bin = found->weights;
        const auto at = std::max(bin.updatedAt, observation.endedAt);
        const auto weight = m_Markov.learningRate *
            ForgettingFactor(m_Markov.halfLifeDays, observation.endedAt, at);
        Decay(bin, ForgettingFactor(m_Markov.halfLifeDays, bin.updatedAt, at));
        bin.updatedAt = at;
        if (observation.Completed()) {
            bin.exits[Index(observation.next)] += weight;
            bin.completedSeconds += weight * observation.seconds;
            bin.completedSquaredSeconds += weight * observation.seconds * observation.seconds;
            ++bin.completedCount;
        } else {
            bin.censored += weight;
            ++bin.censoredCount;
        }
        counts.push_back({key, observation.state, index, bin});
    };

    add({}, m_Global[state]);
    for (auto key = contexts.rbegin(); key != contexts.rend(); ++key) {
        if (m_Contexts.size() < kMaxModelContexts || m_Contexts.contains(*key))
            add(*key, m_Contexts[*key][state]);
    }
    return counts;
}

SemiMarkovModel::EvaluatedHistogram SemiMarkovModel::Evaluate(const Histogram &histogram,
                                                             double now) const {
    EvaluatedHistogram result;
    const size_t finiteBins = m_Config.binEnds.size();
    std::array<StateProbabilities, kMaxDurationBins + 1> exits{};
    double sumSeconds = 0, sumSquares = 0;
    const auto scale = 1.0 / m_Markov.learningRate;
    for (const auto &bin : histogram) {
        const auto &weights = bin.weights;
        const double factor = scale * ForgettingFactor(m_Markov.halfLifeDays, weights.updatedAt, now);
        auto &endings = exits[bin.index];
        for (size_t j = 0; j < endings.size(); ++j) {
            endings[j] = weights.exits[j] * factor;
            if (bin.index < finiteBins) result.edgeSamples[j] += endings[j];
        }
        auto &bucket = result.buckets[bin.index];
        bucket = {weights.completedCount, weights.censoredCount, Sum(endings), weights.censored * factor};
        result.totals.completed += bucket.completed;
        result.totals.censored += bucket.censored;
        result.totals.effectiveCompleted += bucket.effectiveCompleted;
        result.totals.effectiveCensored += bucket.effectiveCensored;
        sumSeconds += weights.completedSeconds * factor;
        sumSquares += weights.completedSquaredSeconds * factor;
        if (bucket.effectiveCompleted + bucket.effectiveCensored > kEpsilon)
            result.overall.supportedBins = std::max(result.overall.supportedBins, std::min(bin.index + 1, finiteBins));
    }
    if (result.totals.effectiveCompleted > kEpsilon) {
        const double mean = sumSeconds / result.totals.effectiveCompleted;
        result.mean = mean;
        result.variance = std::max(0.0, sumSquares / result.totals.effectiveCompleted - mean * mean);
    }

    // Grouped product limit. Complete events leave the risk set before censoring in the same bin.
    double risk = 0;
    for (size_t i = finiteBins + 1; i-- > 0;) {
        risk += result.buckets[i].effectiveCompleted + result.buckets[i].effectiveCensored;
        result.atRisk[i] = risk;
    }
    double survival = 1;
    StateProbabilities incidence{};
    for (size_t i = 0; i < result.overall.supportedBins; ++i) {
        if (result.atRisk[i] > kEpsilon) {
            const double factor = survival / result.atRisk[i];
            for (size_t to = 0; to < kPredictiveStates; ++to) incidence[to] += factor * exits[i][to];
            survival *= 1 - Probability(result.buckets[i].effectiveCompleted / result.atRisk[i]);
        }
        result.overall.cdf[i] = Probability(1 - survival);
        for (size_t to = 0; to < kPredictiveStates; ++to)
            result.incidence[to].cdf[i] = Probability(incidence[to]);
    }
    for (auto &curve : result.incidence) curve.supportedBins = result.overall.supportedBins;
    return result;
}

std::optional<double> SemiMarkovModel::FailureAt(const DurationCurve &curve, double seconds) const {
    if (curve.supportedBins == 0 || !std::isfinite(seconds) || seconds < 0) return std::nullopt;
    if (seconds == 0) return 0;
    const auto &edges = m_Config.binEnds;
    const auto last = curve.supportedBins - 1;
    if (seconds > edges[last]) return curve.cdf[last] >= 1 - kEpsilon
        ? std::optional<double>(1) : std::nullopt;
    const auto i = static_cast<size_t>(std::lower_bound(edges.begin(), edges.end(), seconds) - edges.begin());
    const double previousTime = i == 0 ? 0 : edges[i - 1];
    const double previousValue = i == 0 ? 0 : curve.cdf[i - 1];
    const double fraction = (seconds - previousTime) / (edges[i] - previousTime);
    return Probability(std::lerp(previousValue, curve.cdf[i], fraction));
}

bool SemiMarkovModel::SupportsAge(const DurationCurve &curve, double age) const {
    const auto cdf = FailureAt(curve, age);
    return cdf && *cdf < 1 - kEpsilon;
}

std::optional<double> SemiMarkovModel::Quantile(const DurationCurve &curve, double probability) const {
    double previousTime = 0, previousValue = 0;
    for (size_t i = 0; i < curve.supportedBins; ++i) {
        const double value = curve.cdf[i];
        const double time = m_Config.binEnds[i];
        if (value >= probability && value > previousValue)
            return std::lerp(previousTime, time, (probability - previousValue) / (value - previousValue));
        previousTime = time;
        previousValue = value;
    }
    return std::nullopt;
}

DurationKernel SemiMarkovModel::Kernel(BehaviorState from, const ModelContext &context,
                                      const MarkovPrediction &embedded, double now, double age) const {
    DurationKernel kernel;
    kernel.state = from;
    kernel.embedded = embedded;
    if (!IsPredictiveState(from)) return kernel;

    const auto state = Index(from);
    const auto global = Evaluate(m_Global[state], now);
    struct Candidate {
        std::string key;
        EvaluatedHistogram histogram;
    };
    std::vector<Candidate> contextual;
    const auto keys = ModelContexts(m_Markov, context);
    kernel.contextFallback = !keys.empty();
    for (const auto &key : keys) {
        auto it = m_Contexts.find(key);
        if (it == m_Contexts.end() || it->second[state].empty()) continue;
        auto histogram = Evaluate(it->second[state], now);
        kernel.contextSamples = std::max(kernel.contextSamples, histogram.totals.effectiveCompleted);
        if (histogram.totals.effectiveCompleted >=
            std::max(m_Config.contextMinimumSamples, m_Config.minimumSamples))
            contextual.push_back({key, std::move(histogram)});
    }

    const auto contextState = std::ranges::find_if(contextual, [&](const Candidate &item) {
        return SupportsAge(item.histogram.overall, age);
    });
    const auto *display = contextState != contextual.end() ? &contextState->histogram : &global;
    if (contextState != contextual.end()) {
        kernel.context = contextState->key;
        kernel.contextSamples = display->totals.effectiveCompleted;
        kernel.contextFallback = false;
    }
    kernel.histogram = display->buckets;
    kernel.atRisk = display->atRisk;
    kernel.totals = display->totals;
    kernel.completedMean = display->mean;
    kernel.completedVariance = display->variance;

    if (display->totals.effectiveCompleted < m_Config.minimumSamples) return kernel;

    const auto edge = [&](const EvaluatedHistogram &histogram, size_t to) -> std::optional<DurationCurve> {
        if (histogram.edgeSamples[to] < m_Config.edgeMinimumSamples) return std::nullopt;
        auto curve = histogram.incidence[to];
        if (curve.supportedBins == 0) return std::nullopt;
        const size_t last = curve.supportedBins - 1;
        const double identified = histogram.overall.cdf[last];
        const double cause = curve.cdf[last];
        if (cause <= kEpsilon) return std::nullopt;

        // Keep the unresolved tail. Allocate it in the same proportions as the observed exits.
        // Regularize sparse edge curves toward their parent state's duration distribution.
        const double shrinkage = histogram.edgeSamples[to] /
            (histogram.edgeSamples[to] + m_Config.edgeMinimumSamples);
        for (size_t i = 0; i <= last; ++i) {
            curve.cdf[i] = Probability(std::lerp(histogram.overall.cdf[i],
                                                curve.cdf[i] * identified / cause, shrinkage));
        }
        if (!SupportsAge(curve, age)) return std::nullopt;
        return curve;
    };

    if (embedded.confidence <= 0) {
        // Marginal duration can be supported with a different threshold than next-state prediction.
        kernel.duration = display->overall;
        return kernel;
    }
    const bool globalReady = global.totals.effectiveCompleted >= m_Config.minimumSamples;
    for (size_t to = 0; to < kPredictiveStates; ++to) {
        if (to == state) continue;
        for (const auto &item : contextual) {
            if (auto fitted = edge(item.histogram, to)) {
                kernel.conditional[to] = *fitted;
                kernel.conditionalContext[to] = item.key;
                kernel.edgeSpecific[to] = true;
                break;
            }
        }
        if (kernel.edgeSpecific[to]) continue;
        if (contextState != contextual.end()) {
            kernel.conditional[to] = contextState->histogram.overall;
            kernel.conditionalContext[to] = contextState->key;
            continue;
        }
        if (globalReady) {
            if (auto fitted = edge(global, to)) {
                kernel.conditional[to] = *fitted;
                kernel.edgeSpecific[to] = true;
                continue;
            }
        }
        kernel.conditional[to] = global.overall;
    }
    for (size_t i = 0; i < m_Config.binEnds.size(); ++i) {
        const auto mass = IncidenceAt(kernel, m_Config.binEnds[i]);
        if (!mass) break;
        kernel.duration.cdf[i] = Probability(Sum(*mass));
        ++kernel.duration.supportedBins;
    }
    return kernel;
}

std::optional<StateProbabilities> SemiMarkovModel::IncidenceAt(const DurationKernel &kernel,
                                                               double seconds) const {
    if (kernel.embedded.confidence <= 0) return std::nullopt;
    StateProbabilities mass{};
    for (size_t to = 0; to < mass.size(); ++to) {
        if (!IsAdmissible(kernel.state, static_cast<BehaviorState>(to))) continue;
        const auto value = FailureAt(kernel.conditional[to], seconds);
        if (!value) return std::nullopt;
        mass[to] = kernel.embedded.probabilities[to] * *value;
    }
    return mass;
}

TemporalPrediction SemiMarkovModel::Predict(const DurationKernel &kernel, double age,
                                            double stateReliability, std::span<const int> minutes) const {
    TemporalPrediction output;
    output.state = kernel.state;
    output.elapsed = age;
    output.context = kernel.context;
    output.contextFallback = kernel.contextFallback;
    output.contextSamples = kernel.contextSamples;
    output.stateReliability = Probability(stateReliability);
    output.transitionConfidence = kernel.embedded.confidence;
    output.percentile10 = Quantile(kernel.duration, .1);
    output.median = Quantile(kernel.duration, .5);
    output.percentile90 = Quantile(kernel.duration, .9);
    if (kernel.edgeSpecific[Index(BehaviorState::FOCUSED_WORK)])
        output.directFocusMedian = Quantile(kernel.conditional[Index(BehaviorState::FOCUSED_WORK)], .5);

    const auto bin = static_cast<size_t>(std::upper_bound(m_Config.binEnds.begin(),
        m_Config.binEnds.end(), age) - m_Config.binEnds.begin());
    output.atRisk = kernel.atRisk[bin];
    output.unusuallyLong = output.percentile90 && age >= *output.percentile90 &&
        kernel.totals.effectiveCompleted >= m_Config.minimumSamples;
    const auto first = FailureAt(kernel.duration, age);
    const auto incidence = IncidenceAt(kernel, age);
    double survival = first ? 1 - *first : 0;
    if (kernel.duration.supportedBins > 0)
        output.durationConfidence = kernel.totals.effectiveCompleted /
            (kernel.totals.effectiveCompleted + m_Config.minimumSamples);
    if (survival > kEpsilon && output.atRisk >= 1) {
        output.conditionalConfidence = output.durationConfidence *
            std::sqrt(std::min(1.0, output.atRisk / m_Config.minimumSamples));
        if (const auto absolute = Quantile(kernel.duration, 1 - survival * .5))
            output.remainingMedian = std::max(0.0, *absolute - age);
        if (incidence) {
            StateProbabilities destinations{};
            for (size_t i = 0; i < destinations.size(); ++i)
                destinations[i] = Probability((kernel.embedded.probabilities[i] - (*incidence)[i]) / survival);
            output.nextGivenElapsed = destinations;
        }
    } else {
        survival = 0;
    }
    output.horizons.reserve(minutes.size());
    for (const int horizon : minutes) {
        TimedTransition forecast{horizon, {}, {}};
        const double until = age + horizon * 60.0;
        if (survival > kEpsilon && horizon > 0) {
            if (const auto later = FailureAt(kernel.duration, until)) {
                forecast.remain = Probability((1 - *later) / survival);
                if (incidence) {
                    if (const auto future = IncidenceAt(kernel, until)) {
                        StateProbabilities direct{};
                        for (size_t i = 0; i < direct.size(); ++i)
                            direct[i] = Probability(((*future)[i] - (*incidence)[i]) / survival);
                        forecast.direct = direct;
                    }
                }
            }
        }
        output.horizons.push_back(forecast);
    }
    return output;
}

std::vector<OccupancyEstimate> SemiMarkovModel::Occupancy(
    const DurationKernel &current, double age, const std::array<DurationKernel, kPredictiveStates> &fresh,
    std::span<const int> minutes) const {
    if (minutes.empty() || !IsPredictiveState(current.state)) return {};
    const int steps = std::min(120, std::ranges::max(minutes)) * 60 / kOccupancyStep;
    if (steps <= 0) return {};
    struct Timing {
        std::vector<std::optional<double>> remain;
        std::vector<StateProbabilities> exits;
    };
    const auto discretize = [&](const DurationKernel &kernel, double elapsed) {
        Timing result{std::vector<std::optional<double>>(steps + 1),
                      std::vector<StateProbabilities>(steps + 1)};
        result.remain[0] = 1;
        const auto initial = FailureAt(kernel.duration, elapsed);
        if (!initial || *initial >= 1 - kEpsilon) return result;
        const double survival = 1 - *initial;
        auto then = IncidenceAt(kernel, elapsed);
        for (int i = 1; i <= steps; ++i) {
            const double time = elapsed + i * kOccupancyStep;
            const auto cdf = FailureAt(kernel.duration, time);
            if (!cdf) break;
            result.remain[i] = Probability((1 - *cdf) / survival);
            const auto now = IncidenceAt(kernel, time);
            if (now && then) {
                for (size_t to = 0; to < kPredictiveStates; ++to)
                    result.exits[i][to] = Probability(((*now)[to] - (*then)[to]) / survival);
            }
            then = now;
        }
        return result;
    };
    const auto first = discretize(current, age);
    std::array<Timing, kPredictiveStates> onward;
    for (size_t i = 0; i < onward.size(); ++i) onward[i] = discretize(fresh[i], 0);
    // Each first-exit mass becomes an entry in the new state. Iterate the renewal in time order.
    auto entries = first.exits;
    for (int entered = 1; entered <= steps; ++entered) {
        for (size_t state = 0; state < kPredictiveStates; ++state) {
            const double entry = entries[entered][state];
            if (entry <= kEpsilon) continue;
            for (int step = 1; step <= steps - entered; ++step) {
                for (size_t to = 0; to < kPredictiveStates; ++to)
                    entries[entered + step][to] += entry * onward[state].exits[step][to];
            }
        }
    }

    std::vector<OccupancyEstimate> result;
    for (const int minutesAhead : minutes) {
        const int step = minutesAhead * 60 / kOccupancyStep;
        if (step <= 0 || step > steps) continue;
        OccupancyEstimate estimate{minutesAhead};
        estimate.probabilities[Index(current.state)] = first.remain[step].value_or(0);
        for (int entered = 1; entered <= step; ++entered)
            for (size_t state = 0; state < kPredictiveStates; ++state)
                estimate.probabilities[state] += entries[entered][state] *
                    onward[state].remain[step - entered].value_or(0);
        const double represented = Sum(estimate.probabilities);
        if (represented > 1) for (auto &p : estimate.probabilities) p /= represented;
        estimate.unresolved = Probability(1 - represented);
        result.push_back(estimate);
    }
    return result;
}
