#include "adaptive.hpp"
#include "semimarkov.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <numeric>
#include <stdexcept>
#include <unistd.h>

void Check(bool condition, const char *message);

namespace {
using B = BehaviorState;
using A = ActivityStatus;
using Json = nlohmann::json;

constexpr auto focused = static_cast<size_t>(B::FOCUSED_WORK);
constexpr auto distracted = static_cast<size_t>(B::DISTRACTION);
constexpr auto rest = static_cast<size_t>(B::BREAK);

void Near(double actual, double expected, const char *message) {
    Check(std::isfinite(actual) && std::abs(actual - expected) < 1e-8, message);
}

double Number(std::optional<double> value) {
    Check(value.has_value(), "expected a supported duration estimate");
    return *value;
}

double Sum(const StateProbabilities &values) {
    return std::accumulate(values.begin(), values.end(), 0.0);
}

StateDuration Sample(B from, B to, double seconds, double at = 10000, ModelContext context = {}) {
    return {from, to, at - seconds, at, seconds, std::move(context),
            to == B::UNKNOWN ? DurationEnding::Missing : DurationEnding::Transition};
}

ObservationTime At(double seconds) { return {seconds, 10000 + seconds}; }

void StateTiming() {
    StateSequence sequence(8);
    ModelContext editor{1, 3, "editor", "development", true};
    ModelContext browser{1, 3, "docs", "research", true};
    Check(!sequence.Observe(B::FOCUSED_WORK, editor, At(0)), "initial candidate");
    Check(sequence.Current() == B::UNKNOWN && sequence.Pending(), "initial state not confirmed");
    Check(!sequence.Observe(B::FOCUSED_WORK, browser, At(8)), "first confirmation has no transition");
    Check(sequence.Current() == B::FOCUSED_WORK && sequence.Context() == editor, "use entry context");
    Near(sequence.StartedAt(), 10000, "retain effective start time");
    Check(!sequence.Observe(B::EXPLORATION, browser, At(20)), "possible transition");
    Near(sequence.Elapsed(24), 20, "bound current duration while state is tentative");
    Check(!sequence.Observe(B::FOCUSED_WORK, editor, At(25)), "short excursion does not split a state");
    Near(sequence.Elapsed(25), 25, "debounced duration is continuous");
    Check(!sequence.Observe(B::BREAK, browser, At(35)), "new candidate");
    const auto duration = sequence.Observe(B::BREAK, browser, At(43));
    Check(duration && duration->Completed() && duration->next == B::BREAK && duration->context == editor,
          "confirmed exit carries prior state and context");
    Near(duration->seconds, 35, "confirmation delay is not charged to the old state");
    Near(duration->endedAt, 10035, "persist the first observation's wall time");
    Near(sequence.Elapsed(43), 8, "candidate time belongs to the next state");

    for (const auto reason : {DurationEnding::Disabled, DurationEnding::PrivacyPause, DurationEnding::Suspend,
                              DurationEnding::Locked, DurationEnding::IpcFailure, DurationEnding::Shutdown}) {
        const auto censored = sequence.Boundary(At(50), reason);
        Check(censored && !censored->Completed() && censored->ending == reason &&
              censored->next == B::UNKNOWN, "interruption is right censored");
        Near(censored->seconds, 15, "record duration through interruption");
        Check(!sequence.Boundary(At(51), reason), "duplicate boundary cannot double-count");
        Check(!sequence.Observe(B::BREAK, editor, At(35)) &&
              !sequence.Observe(B::BREAK, editor, At(43)), "a new observation segment has no incoming edge");
    }
    Check(!sequence.Observe(B::FOCUSED_WORK, editor, At(45)), "unconfirmed exit");
    const auto uncertain = sequence.Observe(B::UNKNOWN, {}, At(47));
    Check(uncertain && !uncertain->Completed() && uncertain->ending == DurationEnding::Uncertain,
          "unknown terminates an eligible observation");
    Near(uncertain->seconds, 10, "censor at pending onset when classification becomes unknown");

    sequence.Observe(B::FOCUSED_WORK, editor, At(100));
    sequence.Observe(B::FOCUSED_WORK, editor, At(108));
    const auto drift = sequence.Observe(B::BREAK, editor, {110, 10110 + 3600});
    Check(drift && drift->ending == DurationEnding::ClockChange && !drift->Completed(),
          "a wall-clock jump never creates an exit");
    Near(drift->seconds, 8, "use steady time before clock adjustment");
    Check(!sequence.Observe(B::BREAK, editor, {118, 10118 + 3600}), "no jump across a clock boundary");
    const auto reversed = sequence.Observe(B::IDLE, {}, {115, 10115 + 3600});
    Check(reversed && reversed->ending == DurationEnding::ClockChange, "backwards steady sample is safely cut");
}

void EmbeddedAndDurations() {
    MarkovConfig markov;
    markov.halfLifeDays = 0;
    markov.minimumSamples = 2;
    MarkovChain chain(markov);
    const auto cold = chain.Matrix({}, 10000);
    for (size_t from = 0; from < cold.size(); ++from) {
        Near(cold[from].probabilities[from], 0, "self transitions are impossible");
        Near(Sum(cold[from].probabilities), 1, "cold valid row is normalized");
        Check(cold[from].next == B::UNKNOWN && cold[from].confidence == 0, "cold row has no trusted state");
    }
    Near(Sum(chain.Predict(B::UNKNOWN, {}, 10000).probabilities), 0, "UNKNOWN is outside the chain");
    chain.Load({{"", B::UNKNOWN, B::BREAK, 12, 10000}, {"", B::FOCUSED_WORK, B::FOCUSED_WORK, 4, 10000}});
    Check(chain.Counts().empty(), "discard impossible legacy aggregate counts");
    DurationConfig timing;
    timing.binEnds = {15, 30, 60, 120, 300, 600};
    timing.minimumSamples = 2;
    timing.contextMinimumSamples = 4;
    timing.edgeMinimumSamples = 4;
    SemiMarkovModel fast(markov, timing), slow(markov, timing);
    for (int i = 0; i < 12; ++i) {
        chain.Learn({B::FOCUSED_WORK, B::BREAK, 10000, {}});
        fast.Learn(Sample(B::FOCUSED_WORK, B::BREAK, 18));
        slow.Learn(Sample(B::FOCUSED_WORK, B::BREAK, 260));
    }
    const auto jump = chain.Predict(B::FOCUSED_WORK, {}, 10000);
    Check(jump.next == B::BREAK, "both traces share the same next-state prediction");
    const auto early = fast.Kernel(B::FOCUSED_WORK, {}, jump, 10000);
    const auto late = slow.Kernel(B::FOCUSED_WORK, {}, jump, 10000);
    const auto minutes = std::array{1, 5};
    const auto fastForecast = fast.Predict(early, 0, .9, minutes);
    const auto slowForecast = slow.Predict(late, 0, .9, minutes);
    Near(Number(fastForecast.horizons.front().remain), 0, "short durations end within a minute");
    Near(Number(slowForecast.horizons.front().remain), 1, "identical jumps with long durations remain");
    Near(Sum(*fastForecast.horizons.front().direct), 1, "conditional exits sum to one minus survival");
    Near(Number(fastForecast.DirectWithin(1, B::BREAK)), jump.probabilities[rest],
         "first-exit incidence agrees with the embedded marginal after complete follow-up");
    Near(Number(fastForecast.DirectWithin(1, B::FOCUSED_WORK)), 0, "direct self transition is impossible");
    Near(Number(early.completedMean), 18, "completed duration mean");
    Near(Number(early.completedVariance), 0, "central variance is numerically stable");
    Check(!fast.Predict(early, 60, .9, minutes).horizons.front().remain, "zero survival does not divide by zero");
    Check(!fast.Predict(fast.Kernel(B::IDLE, {}, cold.back(), 10000), 0, .8, minutes).horizons.front().remain,
          "no duration estimate at cold start");
}

void CensoringAndForgetting() {
    MarkovConfig markov;
    markov.halfLifeDays = 1;
    markov.minimumSamples = 2;
    DurationConfig timing;
    timing.binEnds = {15, 30, 60, 120};
    timing.minimumSamples = 2;
    timing.edgeMinimumSamples = 40;
    SemiMarkovModel model(markov, timing);
    MarkovChain chain(markov);
    const auto learn = [&](B to, double seconds) {
        model.Learn(Sample(B::DISTRACTION, to, seconds));
        chain.Learn({B::DISTRACTION, to, 10000, {}});
    };
    learn(B::BREAK, 15);
    learn(B::UNKNOWN, 10);
    learn(B::FOCUSED_WORK, 30);
    learn(B::UNKNOWN, 70);
    const auto probabilities = chain.Predict(B::DISTRACTION, {}, 10000);
    const auto kernel = model.Kernel(B::DISTRACTION, {}, probabilities, 10000, 15);
    const auto minutes = std::array{1, 5};
    Check(kernel.totals.completed == 2 && kernel.totals.censored == 2, "store both kinds of samples");
    Near(probabilities.samples, 2, "censored durations do not affect jumps");
    Near(Number(model.FailureAt(kernel.duration, 15)), .25, "first Kaplan–Meier event precedes same-bin censor");
    Near(Number(model.FailureAt(kernel.duration, 30)), .625, "second step uses reduced risk set");
    const auto forecast = model.Predict(kernel, 15, .9, minutes);
    Near(Number(forecast.horizons.front().remain), .5, "conditional survival is S(age+h)/S(age)");
    Near(Sum(*forecast.horizons.front().direct), .5, "cause masses sum to the conditional exit probability");
    Near(Sum(*forecast.nextGivenElapsed), 1, "conditional destination probabilities normalize");
    Near(Number(forecast.median), 25, "interpolated Kaplan–Meier median");
    Near(Number(forecast.remainingMedian), 15, "conditional remaining median");
    Near(Number(kernel.completedMean), 22.5, "exclude censoring from completed-duration moments");
    Near(Number(kernel.completedVariance), 56.25, "completed-duration variance");
    Check(!forecast.percentile90 && !forecast.horizons.back().remain,
          "right-censoring leaves the tail and upper quantiles unresolved");

    SemiMarkovModel restored(markov, timing);
    restored.Load(model.Counts());
    const auto restoredKernel = restored.Kernel(B::DISTRACTION, {}, probabilities, 10000);
    Near(Number(restored.FailureAt(restoredKernel.duration, 30)), .625, "histogram restoration");
    const auto aged = model.Kernel(B::DISTRACTION, {}, probabilities, 96400);
    Near(aged.totals.effectiveCompleted, 1, "a half-life halves completed weight");
    Near(aged.totals.effectiveCensored, 1, "a half-life halves censored weight");
    Check(!model.Predict(aged, 0, .9, minutes).median, "old observations can lose support");
}

void ContextAndOccupancy() {
    MarkovConfig markov;
    markov.halfLifeDays = 0;
    markov.minimumSamples = 2;
    markov.contextMinimumSamples = 4;
    markov.smoothing = .01;
    markov.timeOfDay = markov.weekday = markov.pomodoro = markov.category = false;
    DurationConfig timing;
    timing.minimumSamples = 2;
    timing.contextMinimumSamples = 4;
    timing.edgeMinimumSamples = 4;
    timing.binEnds = {15, 30, 60, 120, 300};
    MarkovChain chain(markov);
    SemiMarkovModel model(markov, timing);
    ModelContext coding{0, 0, "code", "", false};
    ModelContext writing{0, 0, "write", "", false};
    ModelContext other;
    auto add = [&](B from, B to, double seconds, const ModelContext &context) {
        model.Learn(Sample(from, to, seconds, 10000, context));
        chain.Learn({from, to, 10000, context});
    };
    for (int i = 0; i < 20; ++i) {
        add(B::FOCUSED_WORK, B::BREAK, 10, coding);
        add(B::BREAK, B::FOCUSED_WORK, 10, coding);
        add(B::FOCUSED_WORK, B::BREAK, 110, writing);
        add(B::DISTRACTION, B::FOCUSED_WORK, 15, other);
        add(B::DISTRACTION, B::BREAK, 110, other);
    }
    add(B::FOCUSED_WORK, B::BREAK, 260, {0, 0, "sparse", "", false});
    const auto kernel = [&](B state, const ModelContext &context, double age = 0) {
        return model.Kernel(state, context, chain.Predict(state, context, 10000), 10000, age);
    };
    const auto typical = [&](const ModelContext &context) {
        return model.Predict(kernel(B::FOCUSED_WORK, context), 0, .9, {});
    };
    Check(typical(coding).context == "project:code" && typical(writing).context == "project:write",
          "supported contextual duration distributions");
    Check(Number(typical(coding).median) < Number(typical(writing).median),
          "same edge can have different durations by project");
    Check(typical({0, 0, "sparse", "", false}).context.empty(), "sparse context uses global duration");
    Check(kernel(B::FOCUSED_WORK, coding).edgeSpecific[rest], "use supported contextual transition duration");
    Check(kernel(B::FOCUSED_WORK, coding, 100).context.empty(), "marginal context falls back for unsupported age");
    const auto competing = model.Predict(kernel(B::DISTRACTION, other), 0, .9, std::array{1});
    Check(Number(competing.DirectWithin(1, B::FOCUSED_WORK)) > Number(competing.DirectWithin(1, B::BREAK)),
          "next-state probability depends on duration");
    Check(competing.directFocusMedian.has_value(), "learn typical direct return from distraction");

    std::array<DurationKernel, kPredictiveStates> fresh;
    for (size_t i = 0; i < fresh.size(); ++i) fresh[i] = kernel(static_cast<B>(i), coding);
    const auto occupancy = model.Occupancy(fresh[focused], 0, fresh, std::array{1, 5});
    const auto firstExit = model.Predict(fresh[focused], 0, .9, std::array{1});
    Near(Number(firstExit.DirectWithin(1, B::FOCUSED_WORK)), 0, "first exit cannot return to its source");
    Check(occupancy.front().probabilities[focused] > .9, "renewal can return to the initial state");
    for (const auto &row : occupancy) {
        Check(row.unresolved >= 0 && row.unresolved <= 1, "bounded unresolved mass");
        for (double p : row.probabilities) Check(p >= 0 && p <= 1, "occupancy bounds");
        Near(Sum(row.probabilities) + row.unresolved, 1, "occupancy conserves modeled and unresolved mass");
    }

    // Capped axes and histograms, even with a stream of unique project names.
    SemiMarkovModel many(markov, timing);
    for (int i = 0; i < 200; ++i)
        many.Learn(Sample(B::FOCUSED_WORK, B::BREAK, 10, 10000, {0, 0, std::to_string(i), "", false}));
    Check(many.Counts().size() == kMaxModelContexts + 1, "context cache stays bounded");
}

void DurationInterventions() {
    DecisionEngine decision;
    ActivityContext distraction;
    distraction.app = "test";
    distraction.task = "work";
    distraction.feedbackKey = "test";
    distraction.relevance = .1;
    distraction.strongEvidence = true;
    BehaviorFeatures features;
    features.outsideStreakSeconds = 220;
    auto choose = [&](const TemporalPrediction &prediction, B state = B::DISTRACTION, double at = 500000) {
        return decision.Decide(at, A::Active, state, 200, distraction, features, {}, prediction, false);
    };
    Check(!choose({}), "unknown duration evidence suppresses strong cold-start interventions");
    TemporalPrediction timing;
    timing.durationConfidence = .85;
    timing.conditionalConfidence = .8;
    timing.transitionConfidence = .85;
    timing.stateReliability = .9;
    timing.median = 70;
    timing.percentile90 = 160;
    StateProbabilities returning{};
    returning[focused] = .65;
    timing.horizons.push_back({5, .2, returning});
    Check(!choose(timing), "likely return soon suppresses intervention");
    timing.horizons[0].direct->at(focused) = .05;
    Check(!choose(timing, B::DEEP_WORK), "deep work is protected regardless of predictions");
    const auto intervention = choose(timing);
    Check(intervention && intervention->kind == InterventionKind::ReturnToTask,
          "a sustained unusual distraction can prompt a return");
    decision.Delivered(*intervention);
    Check(!choose(timing, B::DISTRACTION, 500010), "existing cooldown is preserved");
}

struct TempDatabase {
    TempDatabase() {
        char directory[] = "/tmp/concentrate-smm-XXXXXX";
        if (!mkdtemp(directory)) throw std::runtime_error("cannot create duration test database");
        root = directory;
    }
    ~TempDatabase() { std::filesystem::remove_all(root); }
    std::filesystem::path root;
};

std::vector<StateDuration> Durations(SQLite &db) {
    std::vector<StateDuration> found;
    db.ReplayStateDurations(0, [&](const auto &sample) { found.push_back(sample); });
    return found;
}

void MigrationAndReplay() {
    TempDatabase temporary;
    const auto path = temporary.root / "old.sqlite";
    const double timestamp = std::time(nullptr) - 1000;
    ModelContext context{1, 2, "code", "development", false};
    {
        SQLite db(path);
        ActivityContext editor, browser;
        editor.app = "editor";
        browser.app = "browser";
        auto interval = [&](double start, double end, B state, const auto &app) {
            return BehaviorInterval{timestamp + start, timestamp + end, state, app, PomodoroPhase::None};
        };
        std::vector<BehaviorInterval> history{
            interval(0, 15, B::EXPLORATION, browser), interval(15, 27, B::FOCUSED_WORK, editor),
            interval(27, 49, B::FOCUSED_WORK, browser), interval(49, 70, B::BREAK, editor),
            interval(71, 100, B::DISTRACTION, browser), interval(100, 130, B::IDLE, editor)};
        MarkovChain model;
        const auto edge = [&](B from, B to, double time) {
            const BehaviorTransition sample{from, to, timestamp + time, context};
            return StoredTransition{sample, model.Learn(sample), false};
        };
        db.SaveBehavior(history, {edge(B::EXPLORATION, B::FOCUSED_WORK, 23),
                                  edge(B::FOCUSED_WORK, B::BREAK, 57),
                                  edge(B::BREAK, B::DISTRACTION, 79),
                                  edge(B::DISTRACTION, B::IDLE, 108)}, {}, nullptr);
        db.SetBehaviorValue("schema_version", 1);
        db.SetBehaviorValue("monitoring_mode", "privacy_pause");
        db.InsertEventNew("old", "preserved", "", timestamp, timestamp + 10, 10, FOCUSED);
    }
    {
        sqlite3 *raw = nullptr;
        Check(sqlite3_open(path.c_str(), &raw) == SQLITE_OK, "open pre-temporal schema");
        const auto result = sqlite3_exec(raw, "DROP TABLE behavior_durations; DROP TABLE duration_histograms;",
                                        nullptr, nullptr, nullptr);
        sqlite3_close(raw);
        Check(result == SQLITE_OK, "prepare a v1 database fixture");
    }
    {
        SQLite db(path);
        Check(db.BehaviorValue("schema_version") == 2, "migrate schema version");
        Check(db.BehaviorValue("duration_dirty") == true, "backfill schedules duration model reconstruction");
        const auto old = Durations(db);
        Check(old.size() == 1 && old.front().ending == DurationEnding::Historical &&
              old.front().state == B::FOCUSED_WORK && old.front().next == B::BREAK,
              "backfill only a state bracketed by adjacent, corroborated transitions");
        Near(old.front().seconds, 34, "merge adjacent historical intervals across applications");
        const auto original = db.LoadMarkovCounts();
        AdaptiveMonitor monitor(db, timestamp + 150);
        Check(db.BehaviorValue("duration_dirty").is_null() && !db.LoadDurationCounts().empty(),
              "reconstruct migrated duration histograms");
        const auto counts = db.LoadMarkovCounts();
        Check(original.size() == counts.size(), "migration does not rewrite transition model");
        for (size_t i = 0; i < counts.size(); ++i) Near(counts[i].count, original[i].count, "preserve old weights");
        Check(db.BehaviorValue("monitoring_mode") == "privacy_pause", "preserve user settings");
        monitor.Maintain("reset", timestamp + 170);
        Check(db.LoadDurationCounts().empty() && Durations(db).size() == 1, "reset preserves replay records");
        monitor.Maintain("retrain", timestamp + 180);
        Check(Durations(db).size() == 1 && !db.LoadDurationCounts().empty(), "retrain learns from the same log");
        monitor.Maintain("delete", timestamp + 190);
        Check(Durations(db).empty() && db.LoadDurationCounts().empty(), "delete clears the full temporal model");
        Check(db.FetchHistory().dump().find("preserved") != std::string::npos, "delete preserves legacy activity");
    }
    {
        SQLite db(path);
        Check(Durations(db).empty(), "one-time backfill does not resurrect deleted data");
    }
}

void ContinuousObservation() {
    TempDatabase temporary;
    const auto path = temporary.root / "continuous.sqlite";
    const double now = std::time(nullptr) - 400;
    const auto time = [now](double t) { return ObservationTime{t, now + t}; };
    {
        SQLite db(path);
        AdaptiveMonitor monitor(db, now);
        ActivityContext activity;
        activity.task = "task";
        activity.relevance = .95;
        activity.strongEvidence = true;
        for (int t = 0; t <= 180; t += 3) {
            activity.app = (t % 2) ? "terminal" : "editor";
            monitor.Observe(activity, A::Active, PomodoroPhase::None, time(t));
            if (t % 30 == 0) monitor.Flush(now + t, true);
        }
        Check(Durations(db).empty(), "app switches, scheduler samples and checkpoints do not count open states");
        monitor.Boundary(time(185), DurationEnding::Suspend);
        monitor.Boundary(time(190), DurationEnding::Locked);
        monitor.Observe(activity, A::Active, PomodoroPhase::None, time(200));
        monitor.Observe(activity, A::Active, PomodoroPhase::None, time(210));
        monitor.Boundary(time(220), DurationEnding::PrivacyPause);
        const auto saved = Durations(db);
        Check(saved.size() == 2 && !saved[0].Completed() && !saved[1].Completed(),
              "each interrupted session contributes exactly one censored duration");
        Near(saved[0].seconds, 185, "first censored interval includes original dwell and excludes suspend");
        Near(saved[1].seconds, 20, "second censored interval excludes the pause");
        bool transition = false;
        db.ReplayBehaviorTransitions(0, [&](const auto &) { transition = true; });
        Check(!transition, "resume cannot introduce a learned edge");
        const auto incremental = db.LoadDurationCounts();
        monitor.Maintain("retrain", now + 300);
        const auto replayed = db.LoadDurationCounts();
        Check(incremental.size() == replayed.size(), "replay reconstructs the same contextual bins");
        for (size_t i = 0; i < replayed.size(); ++i) {
            Check(incremental[i].bin == replayed[i].bin && incremental[i].context == replayed[i].context,
                  "replay preserves bins and context");
            Near(incremental[i].weights.censored, replayed[i].weights.censored, "replay preserves decay weights");
        }
    }
    {
        SQLite db(path);
        AdaptiveMonitor monitor(db, now + 310);
        const auto model = monitor.Model(1, now + 310, B::FOCUSED_WORK, true);
        Check(model["duration_profile"]["completed"] == 0 && model["duration_profile"]["censored"] == 2 &&
              model["duration_profile"]["median_seconds"].is_null(), "read persisted counts without inventing exits");
    }
}
}

void TestSemiMarkov() {
    StateTiming();
    EmbeddedAndDurations();
    CensoringAndForgetting();
    ContextAndOccupancy();
    DurationInterventions();
    MigrationAndReplay();
    ContinuousObservation();
}
