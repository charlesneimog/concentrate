#include "markov.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
size_t Index(BehaviorState state) { return static_cast<size_t>(state); }

double Entropy(const std::array<double, kPredictiveStates> &probabilities) {
    double entropy = 0;
    for (const auto p : probabilities) {
        if (p > 0) entropy -= p * std::log2(p);
    }
    return entropy;
}
}

std::optional<StateDuration> StateSequence::Finish(ObservationTime end, BehaviorState next,
                                                      DurationEnding ending) const {
    const auto seconds = end.steady - m_Current.start.steady;
    if (!IsPredictiveState(m_Current.state) || !(seconds > 0) || !std::isfinite(seconds))
        return std::nullopt;
    return StateDuration{m_Current.state, next, m_Current.start.wall, end.wall, seconds,
                         m_Current.context, ending};
}

double StateSequence::Elapsed(double steadyNow) const {
    if (!IsPredictiveState(m_Current.state)) return 0;
    const double through = Pending() ? std::min(steadyNow, m_Candidate.start.steady) : steadyNow;
    return std::max(0.0, through - m_Current.start.steady);
}

std::optional<StateDuration> StateSequence::Observe(BehaviorState state, const ModelContext &context,
                                                     ObservationTime now) {
    if (!std::isfinite(now.steady) || !std::isfinite(now.wall) || !IsPredictiveState(state))
        return Boundary(now, DurationEnding::Uncertain);

    std::optional<StateDuration> interrupted;
    if (m_Last && (now.steady < m_Last->steady || now.wall < m_Last->wall ||
                   std::abs((now.steady - m_Last->steady) - (now.wall - m_Last->wall)) > 2))
        interrupted = Boundary(*m_Last, DurationEnding::ClockChange);
    m_Last = now;
    if (state == m_Current.state) {
        m_Candidate = {};
        return interrupted;
    }
    if (state != m_Candidate.state) m_Candidate = {state, now, context};
    if (now.steady - m_Candidate.start.steady < m_MinimumDwell) return interrupted;

    auto completed = Finish(m_Candidate.start, state, DurationEnding::Transition);
    m_Current = std::exchange(m_Candidate, {});
    return completed ? std::move(completed) : std::move(interrupted);
}

std::optional<StateDuration> StateSequence::Boundary(ObservationTime now, DurationEnding ending) {
    // A tentative state change already ends the period we can confidently attribute to the old state.
    if (m_Last && (!std::isfinite(now.steady) || !std::isfinite(now.wall) ||
                   now.steady < m_Last->steady || now.wall < m_Current.start.wall))
        now = *m_Last;
    if (Pending() && m_Candidate.start.steady < now.steady) now = m_Candidate.start;
    auto observation = Finish(now, BehaviorState::UNKNOWN, ending);
    m_Current = {};
    m_Candidate = {};
    m_Last.reset();
    return observation;
}

std::vector<std::string> ModelContexts(const MarkovConfig &config, const ModelContext &context) {
    std::vector<std::string> keys;
    keys.reserve(5);
    if (config.project && !context.project.empty())
        keys.push_back("project:" + context.project);
    if (config.category && !context.category.empty())
        keys.push_back("category:" + context.category);
    if (config.pomodoro) keys.push_back(context.pomodoro ? "pomodoro:on" : "pomodoro:off");
    if (config.timeOfDay) keys.push_back("time:" + std::to_string(context.timeOfDay));
    if (config.weekday) keys.push_back("weekday:" + std::to_string(context.weekday));
    return keys;
}

double ForgettingFactor(double halfLifeDays, double sampleAt, double now) {
    if (halfLifeDays <= 0) return 1;
    return std::exp2(-std::max(0.0, now - sampleAt) / (86400 * halfLifeDays));
}

double MarkovChain::Decayed(const Count &count, double now) const {
    return count.weight * ForgettingFactor(m_Config.halfLifeDays, count.updatedAt, now);
}

void MarkovChain::Reset() {
    m_Global = {};
    m_Contexts.clear();
}

void MarkovChain::Load(const std::vector<MarkovCount> &counts) {
    Reset();
    for (const auto &value : counts) {
        const auto from = Index(value.from), to = Index(value.to);
        if (!IsAdmissible(value.from, value.to) || !std::isfinite(value.count) ||
            value.count <= 0 || !std::isfinite(value.updatedAt)) continue;
        const Count count{value.count, value.updatedAt};
        if (value.context.empty()) {
            m_Global[from][to] = count;
        } else if (m_Contexts.size() < kMaxModelContexts || m_Contexts.contains(value.context)) {
            m_Contexts[value.context].edges[from * kPredictiveStates + to] = count;
        }
    }
}

std::vector<MarkovCount> MarkovChain::Learn(const BehaviorTransition &transition) {
    const auto from = Index(transition.from), to = Index(transition.to);
    if (!IsAdmissible(transition.from, transition.to) || !std::isfinite(transition.at)) return {};
    const auto keys = ModelContexts(m_Config, transition.context);
    std::vector<MarkovCount> updates;
    updates.reserve(1 + keys.size());
    auto add = [&](const std::string &key, Count &count) {
        const double at = std::max(count.updatedAt, transition.at);
        const Count increment{m_Config.learningRate, transition.at};
        count.weight = Decayed(count, at) + Decayed(increment, at);
        count.updatedAt = at;
        updates.push_back({key, transition.from, transition.to, count.weight, at});
    };
    add({}, m_Global[from][to]);
    // The bounded time bin, weekday and Pomodoro counters have priority over free-form context.
    for (auto key = keys.rbegin(); key != keys.rend(); ++key) {
        if (m_Contexts.size() < kMaxModelContexts || m_Contexts.contains(*key))
            add(*key, m_Contexts[*key].edges[from * kPredictiveStates + to]);
    }
    return updates;
}

std::vector<MarkovCount> MarkovChain::Counts() const {
    std::vector<MarkovCount> counts;
    auto push = [&](const std::string &key, size_t from, size_t to, const Count &count) {
        if (count.weight > 0) counts.push_back({key, static_cast<BehaviorState>(from),
            static_cast<BehaviorState>(to), count.weight, count.updatedAt});
    };
    for (size_t from = 0; from < kPredictiveStates; ++from)
        for (size_t to = 0; to < kPredictiveStates; ++to) push({}, from, to, m_Global[from][to]);
    for (const auto &[key, countsByContext] : m_Contexts)
        for (const auto &[edge, count] : countsByContext.edges)
            push(key, edge / kPredictiveStates, edge % kPredictiveStates, count);
    return counts;
}

MarkovPrediction MarkovChain::Row(BehaviorState from, const std::vector<std::string> &contexts,
                                 double now) const {
    MarkovPrediction result;
    const auto index = Index(from);
    if (index >= kPredictiveStates) return result;
    int minimum = std::max(1, m_Config.minimumSamples);
    for (size_t to = 0; to < kPredictiveStates; ++to) {
        if (to == index) continue;
        result.probabilities[to] = Decayed(m_Global[index][to], now);
        result.samples += result.probabilities[to];
    }
    result.contextFallback = !contexts.empty();
    for (const auto &key : contexts) {
        const auto match = m_Contexts.find(key);
        if (match == m_Contexts.end()) continue;
        std::array<double, kPredictiveStates> values{};
        double samples = 0;
        for (size_t to = 0; to < kPredictiveStates; ++to) {
            if (to == index) continue;
            const auto edge = match->second.edges.find(index * kPredictiveStates + to);
            if (edge == match->second.edges.end()) continue;
            values[to] = Decayed(edge->second, now);
            samples += values[to];
        }
        const double effective = samples / m_Config.learningRate;
        result.contextSamples = std::max(result.contextSamples, effective);
        if (effective >= std::max(minimum, m_Config.contextMinimumSamples)) {
            result.samples = samples;
            result.probabilities = values;
            result.context = key;
            result.contextSamples = effective;
            result.contextFallback = false;
            minimum = std::max(minimum, m_Config.contextMinimumSamples);
            break;
        }
    }
    const double smoothing = std::max(.001, m_Config.smoothing);
    const double denominator = result.samples + smoothing * (kPredictiveStates - 1);
    for (size_t to = 0; to < kPredictiveStates; ++to) {
        if (to != index) result.probabilities[to] = (result.probabilities[to] + smoothing) / denominator;
    }
    result.samples /= m_Config.learningRate;
    result.entropy = Entropy(result.probabilities);
    if (result.samples >= minimum) {
        result.confidence = result.samples / (result.samples + minimum);
        result.next = static_cast<BehaviorState>(std::ranges::max_element(result.probabilities) -
                                                result.probabilities.begin());
    }
    return result;
}

std::array<MarkovPrediction, kPredictiveStates> MarkovChain::Matrix(const ModelContext &context,
                                                                 double now) const {
    const auto keys = ModelContexts(m_Config, context);
    std::array<MarkovPrediction, kPredictiveStates> matrix;
    for (size_t i = 0; i < matrix.size(); ++i) matrix[i] = Row(static_cast<BehaviorState>(i), keys, now);
    return matrix;
}

MarkovPrediction MarkovChain::Predict(BehaviorState from, const ModelContext &context, double now,
                                      unsigned steps) const {
    if (steps <= 1) return Row(from, ModelContexts(m_Config, context), now);
    const auto matrix = Matrix(context, now);
    if (Index(from) >= matrix.size()) return {};
    auto result = matrix[Index(from)];
    for (unsigned step = 1; step < std::min(64U, steps); ++step) {
        std::array<double, kPredictiveStates> probabilities{};
        double confidence = 0;
        for (size_t i = 0; i < kPredictiveStates; ++i) {
            confidence += result.probabilities[i] * matrix[i].confidence;
            for (size_t j = 0; j < kPredictiveStates; ++j)
                probabilities[j] += result.probabilities[i] * matrix[i].probabilities[j];
        }
        result.probabilities = probabilities;
        result.confidence *= confidence;
    }
    result.entropy = Entropy(result.probabilities);
    result.next = result.confidence > 0
        ? static_cast<BehaviorState>(std::ranges::max_element(result.probabilities) -
                                     result.probabilities.begin())
        : BehaviorState::UNKNOWN;
    return result;
}

bool MarkovChain::Unusual(const BehaviorTransition &transition) const {
    const auto prediction = Predict(transition.from, transition.context, transition.at);
    return IsAdmissible(transition.from, transition.to) && prediction.confidence >= .6 &&
           prediction.probabilities[Index(transition.to)] < .07;
}
