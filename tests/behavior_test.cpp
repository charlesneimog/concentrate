#include "adaptive.hpp"
#include "behavior.hpp"
#include "markov.hpp"
#include "sqlite.hpp"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <unistd.h>

using B = BehaviorState;
using A = ActivityStatus;

void TestAnytype();

void Check(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

namespace {
void Near(double actual, double expected, const char *message) {
    Check(std::abs(actual - expected) < 1e-7, message);
}

void Markov() {
    MarkovConfig config;
    config.minimumSamples = 2;
    config.contextMinimumSamples = 4;
    config.halfLifeDays = 1;
    MarkovChain model(config);
    ModelContext development{1, 2, "Concentrate", "Development", true};
    ModelContext writing{1, 2, "Article", "Research", false};
    const auto cold = model.Predict(B::FOCUSED_WORK, development, 100);
    Near(cold.confidence, 0, "cold start confidence");
    Near(cold.probabilities[3], 1.0 / 8, "cold start Laplace probability");
    Check(cold.next == B::UNKNOWN, "cold start recommendation");

    for (int i = 0; i < 2; ++i) model.Learn({B::FOCUSED_WORK, B::BREAK, 100, development});
    auto prediction = model.Predict(B::FOCUSED_WORK, development, 100);
    Check(prediction.context.empty() && prediction.next == B::BREAK, "sparse context falls back");
    Near(prediction.probabilities[5], 3.0 / 10, "observed probability uses Laplace smoothing");
    Near(prediction.probabilities[4], 1.0 / 10, "unseen probability uses Laplace smoothing");
    Near(std::accumulate(prediction.probabilities.begin(), prediction.probabilities.end(), 0.0),
         1, "rows normalize");
    for (int i = 0; i < 2; ++i) model.Learn({B::FOCUSED_WORK, B::DEEP_WORK, 100, development});
    for (int i = 0; i < 4; ++i) model.Learn({B::FOCUSED_WORK, B::DISTRACTION, 100, writing});
    auto dev = model.Predict(B::FOCUSED_WORK, development, 100);
    Check(dev.context == "project:Concentrate", "use supported project context");
    auto writer = model.Predict(B::FOCUSED_WORK, writing, 100);
    Check(writer.context == "project:Article" && writer.next == B::DISTRACTION,
        "independent project contexts");
    const auto future = model.Predict(B::FOCUSED_WORK, development, 86500);
    Near(future.samples, 4, "exponential half-life");
    const auto matrix = model.Matrix(development, 100);
    const auto two = model.Predict(B::FOCUSED_WORK, development, 100, 2);
    double calculated = 0;
    for (size_t i = 0; i < kBehaviorStates; ++i) calculated += dev.probabilities[i] * matrix[i].probabilities[4];
    Near(two.probabilities[4], calculated, "two-step probabilities use matrix multiplication");
    Check(two.confidence <= dev.confidence && two.entropy > 0, "forecast uncertainty");
    Check(model.Learn({B::UNKNOWN,B::FOCUSED_WORK,100,{}}).empty(), "skip unknown source");
    Check(model.Learn({B::FOCUSED_WORK,B::FOCUSED_WORK,100,{}}).empty(), "skip scheduler repeats");
    MarkovChain restored(config);
    restored.Load(model.Counts());
    Near(restored.Predict(B::FOCUSED_WORK, writing, 100).probabilities[4],
        writer.probabilities[4], "load the saved effective counts");
    for (int i = 0; i < 30; ++i) model.Learn({B::DEEP_WORK, B::BREAK, 200, development});
    Check(model.Unusual({B::DEEP_WORK, B::DISTRACTION, 200, development}), "unusual learned edge");
}

void SequencesAndIdle() {
    StateSequence seq(5);
    Check(!seq.Observe(B::FOCUSED_WORK, {}, 0), "initial dwell");
    Check(!seq.Observe(B::FOCUSED_WORK, {}, 5), "initial state, no transition");
    Check(!seq.Observe(B::EXPLORATION, {}, 10), "brief excursion");
    Check(!seq.Observe(B::FOCUSED_WORK, {}, 12), "discard brief switch");
    Check(!seq.Observe(B::DISTRACTION, {}, 15), "candidate state");
    const auto transition = seq.Observe(B::DISTRACTION, {}, 20);
    Check(transition && transition->from == B::FOCUSED_WORK && transition->to == B::DISTRACTION,
        "observe settled transition");
    seq.Observe(B::UNKNOWN, {}, 23);
    Check(!seq.Observe(B::BREAK, {}, 30) && !seq.Observe(B::BREAK, {}, 35), "unknown breaks sequence");
    for (const auto gap : {A::Disabled,A::PrivacyPause,A::Locked,A::Suspended,A::NoWindow,A::IpcUnavailable}) {
        Check(IsSequenceBoundary(gap), "missing or paused activity is a boundary");
        seq.Boundary();
        Check(!seq.Observe(B::DEEP_WORK, {}, 50) && !seq.Observe(B::DEEP_WORK, {}, 55),
              "gap cannot learn a resume edge");
    }
    FocusedWindow empty;
    Check(ResolveActivityStatus(false,true,false,false,false,false,empty) == A::IpcUnavailable, "IPC failure");
    empty.status = WindowStatus::NoWindow;
    Check(ResolveActivityStatus(false,true,false,false,false,false,empty) == A::NoWindow, "no window");
    Check(ResolveActivityStatus(false,true,false,false,false,true,empty) == A::Inactive, "inactivity");
    Check(ResolveActivityStatus(false,true,false,true,false,true,empty) == A::Locked, "screen locked");
    Check(ResolveActivityStatus(false,true,true,true,true,true,empty) == A::Suspended, "suspend");
    Check(ResolveActivityStatus(false,true,false,false,true,true,empty) == A::Break, "intentional break");
    Check(ResolveActivityStatus(true,true,false,false,false,false,empty) == A::PrivacyPause, "privacy wins");
    ActivityContext reading;
    reading.app = "firefox";
    reading.relevance = .8;
    reading.passive = true;
    Check(BehaviorTracker::Infer(reading, {}, A::Inactive) == B::FOCUSED_WORK, "passive reading");
    reading.passive = false;
    Check(BehaviorTracker::Infer(reading, {}, A::Inactive) == B::IDLE, "input inactivity");
}

void ClassificationAndFeatures() {
    PlannedTask task;
    task.id = "task";
    task.title = "Markov chain implementation";
    task.project = "Concentrate";
    task.category = "Development";
    task.document = "Laplace smoothing and normalizing probabilities";
    task.rules.appIds = {"kitty"};
    task.Prepare();
    FocusedWindow browser{1, "Laplace smoothing — Markov chain", "firefox", true, "", WindowStatus::Focused};
    const auto doc = ContextAnalyzer::Classify(browser, "docs.example", "", task, {});
    browser.title = "Unrelated video";
    const auto other = ContextAnalyzer::Classify(browser, "video.example", "", task, {});
    auto terminal = ContextAnalyzer::Classify({2, "shell", "kitty", true}, "", "Concentrate", task, {});
    Check(doc.relevance >= .7 && other.relevance < .7 && terminal.project == doc.project, "contextual relevance");
    Check(ContextAnalyzer::Classify(browser, "video.example", "", task, {}, ActivityFeedback::Belongs)
        .relevance > .9, "explicit task feedback");
    Check(ContextAnalyzer::Classify(browser, "video.example", "", task, {}, ActivityFeedback::Ignore)
        .ignored, "ignored activity");
    auto elsewhere = ContextAnalyzer::Classify({2, "shell", "kitty", true}, "", "Other Project", task, {});
    Check(elsewhere.project != terminal.project && elsewhere.relevance < .3, "unrelated editor project");

    BehaviorTracker tracker;
    tracker.Observe(terminal, A::Active, PomodoroPhase::Focus, 100);
    tracker.Observe(doc, A::Active, PomodoroPhase::Focus, 110);
    tracker.Observe(elsewhere, A::Active, PomodoroPhase::Focus, 150);
    tracker.Observe(doc, A::Active, PomodoroPhase::Focus, 170);
    const auto features = tracker.Features(190, {5, 15, 30, 60});
    const auto &window = features.windows.front();
    Check(window.appSwitches == 3 && window.projectSwitches == 2, "app and project switches differ");
    Near(features.plannedTaskSeconds, 70, "aligned time on task");
    Near(window.outsideSeconds, 20, "outside time");
    Near(*features.lastReturnSeconds, 20, "return latency");
    Near(window.medianSeconds, 20, "median interval duration");
    Check(window.projectEntropy > 0 && window.projectEntropy <= 1 && window.shortActivities == 1,
          "fragmentation and short intervals");
    Check(window.repeatedAppTransitions == 2 && features.pomodoro == PomodoroPhase::Focus,
          "repeated transitions and Pomodoro status");
    tracker.Boundary(195);
    tracker.Observe(elsewhere, A::Active, PomodoroPhase::None, 220);
    Check(tracker.Features(221, {5}).windows.front().appSwitches == 3, "do not compare across a gap");

    ExponentialAverage avg;
    for (int i = 0; i < 12; ++i) avg.Add(10, .2);
    Check(avg.Unusual(25, 10) && !avg.Unusual(13, 10), "adaptive anomaly baseline");
}

void DecisionsAndDatabase() {
    char directory[] = "/tmp/concentrate-unit-XXXXXX";
    Check(mkdtemp(directory) != nullptr, "temporary database directory");
    const auto path = std::filesystem::path(directory) / "old.sqlite";
    try {
        sqlite3 *legacy = nullptr;
        Check(sqlite3_open(path.c_str(), &legacy) == SQLITE_OK, "legacy DB opens");
        const auto sql = "CREATE TABLE focus_log(app_id TEXT,title TEXT,state INTEGER,"
              "start_time REAL,end_time REAL,duration REAL);"
              "INSERT INTO focus_log VALUES('editor','Old title',1,1,12,11);"
              "CREATE TABLE recurring_tasks(name TEXT UNIQUE,app_ids TEXT,app_titles TEXT);"
              "INSERT INTO recurring_tasks VALUES('Meeting','[\"call\"]','[]');";
        const auto result = sqlite3_exec(legacy, sql, nullptr, nullptr, nullptr);
        sqlite3_close(legacy);
        Check(result == SQLITE_OK, "populate historical records");

        const double now = static_cast<double>(std::time(nullptr)) - 300;
        {
            SQLite db(path);
            Check(db.BehaviorValue("schema_version") == 1, "additive schema migration");
            Check(db.FetchRecurringTasks().at(0).at("name") == "Meeting", "recurring rule preserved");
            Check(db.FetchHistory().dump().find("Old title") != std::string::npos, "legacy activity preserved");
            db.SetBehaviorValue("monitoring_mode", "privacy_pause");
            AdaptiveMonitor monitor(db, now);
            ActivityContext outside;
            outside.app = "game";
            outside.task = "task";
            outside.feedbackKey = "activity";
            outside.relevance = .1;
            outside.strongEvidence = true;
            BehaviorFeatures features;
            features.outsideStreakSeconds = 160;
            DecisionEngine decisions;
            auto item = decisions.Decide(now, A::Active, B::DISTRACTION, 120, outside, features, {}, {}, false);
            Check(item.has_value(), "strong observed evidence permits cold-start intervention");
            Check(!decisions.Decide(now, A::Active, B::DEEP_WORK, 3600, outside, features, {}, {}, false),
                  "deep work is never interrupted");
            decisions.Delivered(*item);
            Check(!decisions.Decide(now + 30, A::Active, B::DISTRACTION, 150, outside, features, {}, {}, false),
                  "cooldown");
            const auto id = monitor.Delivered(*item);
            Check(monitor.Feedback(id, FeedbackAction::Belongs, now + 1), "feedback stored once");
            Check(!monitor.Feedback(id, FeedbackAction::Ignore, now + 2), "reject duplicate feedback");
            auto aligned = outside;
            aligned.app = "editor";
            aligned.relevance = .95;
            monitor.Observe(aligned, A::Active, PomodoroPhase::None, now + 15);
            monitor.Observe(aligned, A::Active, PomodoroPhase::None, now + 30);
            monitor.Observe({}, A::Break, PomodoroPhase::Break, now + 45);
            monitor.Observe({}, A::Break, PomodoroPhase::Break, now + 60);
            monitor.Boundary(now + 65);
            Check(db.LoadBehaviorTransitions(0).size() == 1, "learn and persist a settled transition");
            Check(db.BehaviorHistory(1)["outcomes"].value("returned", 0) == 1, "observable return outcome");
        }
        {
            SQLite db(path);
            AdaptiveMonitor restored(db, now + 100);
            Check(restored.ActivityRule("activity") == ActivityFeedback::Belongs, "feedback reload");
            Check(db.BehaviorValue("monitoring_mode") == "privacy_pause", "privacy mode persisted");
            Check(!db.LoadMarkovCounts().empty(), "model persisted");
            restored.Maintain("reset", now + 120);
            Check(db.LoadMarkovCounts().empty() && db.LoadBehaviorTransitions(0).size() == 1,
                  "reset leaves retraining history");
            restored.Maintain("retrain", now + 130);
            Check(!db.LoadMarkovCounts().empty(), "retrain reconstructs model");
            restored.Maintain("delete", now + 140);
            Check(db.LoadMarkovCounts().empty() && db.LoadBehaviorTransitions(0).empty() &&
                  db.LoadInterventionFeedback(0).empty(), "separate learned data deletion");
            Check(db.FetchHistory().dump().find("Old title") != std::string::npos, "data deletion leaves history");
        }
    } catch (...) {
        std::filesystem::remove_all(directory);
        throw;
    }
    std::filesystem::remove_all(directory);
}
}

int main() {
    try {
        Markov();
        SequencesAndIdle();
        ClassificationAndFeatures();
        DecisionsAndDatabase();
        TestAnytype();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
