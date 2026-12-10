#include "markov.hpp"

#include <algorithm>
#include <cmath>

namespace {
size_t Index(BehaviorState state) { return static_cast<size_t>(state); }

double Entropy(const std::array<double, kBehaviorStates> &probabilities) {
    double entropy = 0;
    for (const auto p : probabilities) {
        if (p > 0) entropy -= p * std::log2(p);
    }
    return entropy;
}
}

std::optional<BehaviorTransition> StateSequence::Observe(BehaviorState state,
                                                         const ModelContext &context, double now) {
    if (state == BehaviorState::UNKNOWN) {
        Boundary();
        return std::nullopt;
    }
    if (state != m_Candidate || now < m_Since) {
        m_Candidate = state;
        m_Since = now;
    }
    if (state == m_Previous) {
        m_PreviousContext = context;
        return std::nullopt;
    }
    if (now - m_Since < m_MinimumDwell) return std::nullopt;

    std::optional<BehaviorTransition> transition;
    if (m_Previous != BehaviorState::UNKNOWN)
        transition = BehaviorTransition{m_Previous, state, now, m_PreviousContext};
    m_Previous = state;
    m_PreviousContext = context;
    return transition;
}

void StateSequence::Boundary() {
    m_Previous = m_Candidate = BehaviorState::UNKNOWN;
    m_Since = 0;
    m_PreviousContext = {};
}

std::vector<std::string> MarkovChain::Contexts(const ModelContext &context) const {
    std::vector<std::string> keys;
    keys.reserve(5);
    if (m_Config.project && !context.project.empty())
        keys.push_back("project:" + context.project);
    if (m_Config.category && !context.category.empty())
        keys.push_back("category:" + context.category);
    if (m_Config.pomodoro) keys.push_back(context.pomodoro ? "pomodoro:on" : "pomodoro:off");
    if (m_Config.timeOfDay) keys.push_back("time:" + std::to_string(context.timeOfDay));
    if (m_Config.weekday) keys.push_back("weekday:" + std::to_string(context.weekday));
    return keys;
}

double MarkovChain::Decayed(const Count &count, double now) const {
    if (count.weight == 0 || m_Config.halfLifeDays <= 0) return count.weight;
    const double elapsed = std::max(0.0, now - count.updatedAt);
    return count.weight * std::exp2(-elapsed / (86400 * m_Config.halfLifeDays));
}

void MarkovChain::Reset() {
    m_Global = {};
    m_Contexts.clear();
}

void MarkovChain::Load(const std::vector<MarkovCount> &counts) {
    Reset();
    for (const auto &value : counts) {
        const auto from = Index(value.from), to = Index(value.to);
        if (from >= kBehaviorStates || to >= kBehaviorStates || !std::isfinite(value.count) ||
            value.count <= 0 || !std::isfinite(value.updatedAt)) continue;
        const Count count{value.count, value.updatedAt};
        if (value.context.empty()) {
            m_Global[from][to] = count;
        } else if (m_Contexts.size() < kContextLimit || m_Contexts.contains(value.context)) {
            m_Contexts[value.context].edges[from * kBehaviorStates + to] = count;
        }
    }
}

std::vector<MarkovCount> MarkovChain::Learn(const BehaviorTransition &transition) {
    const auto from = Index(transition.from), to = Index(transition.to);
    if (from >= kBehaviorStates || to >= kBehaviorStates || transition.from == transition.to ||
        transition.from == BehaviorState::UNKNOWN || transition.to == BehaviorState::UNKNOWN ||
        !std::isfinite(transition.at)) return {};
    const auto keys = Contexts(transition.context);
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
        if (m_Contexts.size() < kContextLimit || m_Contexts.contains(*key))
            add(*key, m_Contexts[*key].edges[from * kBehaviorStates + to]);
    }
    return updates;
}

std::vector<MarkovCount> MarkovChain::Counts() const {
    std::vector<MarkovCount> counts;
    auto push = [&](const std::string &key, size_t from, size_t to, const Count &count) {
        if (count.weight > 0) counts.push_back({key, static_cast<BehaviorState>(from),
            static_cast<BehaviorState>(to), count.weight, count.updatedAt});
    };
    for (size_t from = 0; from < kBehaviorStates; ++from)
        for (size_t to = 0; to < kBehaviorStates; ++to) push({}, from, to, m_Global[from][to]);
    for (const auto &[key, countsByContext] : m_Contexts)
        for (const auto &[edge, count] : countsByContext.edges)
            push(key, edge / kBehaviorStates, edge % kBehaviorStates, count);
    return counts;
}

MarkovPrediction MarkovChain::Row(BehaviorState from, const std::vector<std::string> &contexts,
                                 double now) const {
    MarkovPrediction result;
    const auto index = Index(from);
    if (index >= kBehaviorStates) return result;
    int minimum = std::max(1, m_Config.minimumSamples);
    for (size_t to = 0; to < kBehaviorStates; ++to) {
        result.probabilities[to] = Decayed(m_Global[index][to], now);
        result.samples += result.probabilities[to];
    }
    for (const auto &key : contexts) {
        const auto match = m_Contexts.find(key);
        if (match == m_Contexts.end()) continue;
        std::array<double, kBehaviorStates> values{};
        double samples = 0;
        for (size_t to = 0; to < kBehaviorStates; ++to) {
            const auto edge = match->second.edges.find(index * kBehaviorStates + to);
            if (edge == match->second.edges.end()) continue;
            values[to] = Decayed(edge->second, now);
            samples += values[to];
        }
        if (samples >= std::max(minimum, m_Config.contextMinimumSamples)) {
            result.samples = samples;
            result.probabilities = values;
            result.context = key;
            minimum = std::max(minimum, m_Config.contextMinimumSamples);
            break;
        }
    }
    const double smoothing = std::max(.001, m_Config.smoothing);
    const double denominator = result.samples + smoothing * kBehaviorStates;
    for (auto &p : result.probabilities) p = (p + smoothing) / denominator;
    result.entropy = Entropy(result.probabilities);
    if (from != BehaviorState::UNKNOWN && result.samples >= minimum) {
        result.confidence = result.samples / (result.samples + minimum);
        result.next = static_cast<BehaviorState>(std::ranges::max_element(result.probabilities) -
                                                result.probabilities.begin());
    }
    return result;
}

std::array<MarkovPrediction, kBehaviorStates> MarkovChain::Matrix(const ModelContext &context,
                                                                 double now) const {
    const auto keys = Contexts(context);
    std::array<MarkovPrediction, kBehaviorStates> matrix;
    for (size_t i = 0; i < matrix.size(); ++i) matrix[i] = Row(static_cast<BehaviorState>(i), keys, now);
    return matrix;
}

MarkovPrediction MarkovChain::Predict(BehaviorState from, const ModelContext &context, double now,
                                      unsigned steps) const {
    if (steps <= 1) return Row(from, Contexts(context), now);
    const auto matrix = Matrix(context, now);
    if (Index(from) >= matrix.size()) return {};
    auto result = matrix[Index(from)];
    for (unsigned step = 1; step < std::min(64U, steps); ++step) {
        std::array<double, kBehaviorStates> probabilities{};
        double confidence = 0;
        for (size_t i = 0; i < kBehaviorStates; ++i) {
            confidence += result.probabilities[i] * matrix[i].confidence;
            for (size_t j = 0; j < kBehaviorStates; ++j)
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
    return Index(transition.to) < kBehaviorStates && prediction.confidence >= .6 &&
           prediction.probabilities[Index(transition.to)] < .07;
}
