#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <nlohmann/json.hpp>

#include "common.hpp"

struct ActivityRules {
    std::vector<std::string> appIds;
    std::vector<std::string> titles;
};

struct PlannedTask {
    std::string id;
    std::string title;
    std::string description;
    std::string document;
    std::string project;
    std::string category;
    std::string priority;
    ActivityRules rules;
    std::vector<std::string> titleTerms;
    std::vector<std::string> contextTerms;

    static PlannedTask FromTask(const nlohmann::json &task);
    void Prepare();
};

struct RecurringActivity {
    std::string name;
    ActivityRules rules;
};

struct ActivityContext {
    std::string app;
    std::string subject; // Browser domain or an explicit editor project when available.
    std::string route;   // Coarse browser category only.
    std::string project;
    std::string category;
    std::string task;
    std::string taskCategory;
    std::string feedbackKey;
    double relevance = -1;
    bool recurring = false;
    bool passive = false;
    bool ignored = false;
    bool strongEvidence = false;
    bool hasTaskRules = false;
    std::string_view evidence = "insufficient context";

    bool operator==(const ActivityContext &) const = default;
};

enum class ActivityFeedback { None, Belongs, Ignore };

class ContextAnalyzer {
  public:
    static ActivityContext Classify(const FocusedWindow &window, const std::string &subject,
                                    const std::string &editorProject, const PlannedTask &task,
                                    const std::vector<RecurringActivity> &recurring,
                                    ActivityFeedback feedback = ActivityFeedback::None,
                                    const ActivityContext *previous = nullptr);
    static std::string FeedbackKey(const FocusedWindow &window, const std::string &subject,
                                   const std::string &editorProject, const std::string &task);
    static bool IsBrowser(const std::string &app);
};
