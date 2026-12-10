#include "context_analyzer.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <string_view>

namespace {
std::string Lower(std::string_view text) {
    std::string result(text);
    for (char &c : result) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return result;
}

std::vector<std::string> Terms(std::string_view text, size_t limit) {
    static constexpr std::string_view stop[] = {
        "about", "after", "also", "before", "from", "into", "need", "only", "should",
        "task", "that", "their", "them", "these", "this", "those", "using", "what", "when",
        "where", "which", "will", "with", "work", "para", "sobre", "como", "cada"
    };
    std::vector<std::string> words;
    std::string word;
    auto addWord = [&] {
        if (word.size() >= 3 && std::ranges::find(stop, word) == std::end(stop) &&
            std::ranges::find(words, word) == words.end()) words.push_back(word);
        word.clear();
    };
    for (const unsigned char c : text) {
        if (std::isalnum(c) || c >= 128) {
            if (word.size() < 64) word += static_cast<char>(std::tolower(c));
        } else {
            addWord();
            if (words.size() == limit) return words;
        }
    }
    addWord();
    return words;
}

bool Matches(const std::vector<std::string> &rules, std::string_view value) {
    return std::ranges::any_of(rules, [&](const auto &rule) {
        // Manual rules historically use substring matches.
        return !rule.empty() && value.find(rule) != std::string_view::npos;
    });
}

std::vector<std::string> StringList(const nlohmann::json &value) {
    std::vector<std::string> list;
    if (value.is_array()) for (const auto &item : value) {
        if (item.is_string() && item.get_ref<const std::string &>().size() <= 512 && item != "")
            list.push_back(item.get<std::string>());
    }
    return list;
}

std::string StringField(const nlohmann::json &object, const char *key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
}
}

PlannedTask PlannedTask::FromTask(const nlohmann::json &task) {
    PlannedTask result;
    result.id = StringField(task, "id");
    result.title = StringField(task, "title");
    result.description = StringField(task, "description");
    result.document = StringField(task, "markdown");
    result.project = StringField(task, "project");
    if (auto category = task.find("category"); category != task.end() && category->is_object()) {
        const auto option = category->find("select");
        if (option != category->end()) result.category = StringField(*option, "name");
    }
    if (auto priority = task.find("priority"); priority != task.end())
        result.priority = StringField(*priority, "name");
    if (auto apps = task.find("allowed_app_ids"); apps != task.end())
        result.rules.appIds = StringList(*apps);
    if (auto titles = task.find("allowed_titles"); titles != task.end())
        result.rules.titles = StringList(*titles);
    result.Prepare();
    return result;
}

void PlannedTask::Prepare() {
    titleTerms = Terms(title + " " + project, 20);
    contextTerms = Terms(description.substr(0, 2048) + " " + document.substr(0, 4096), 64);
}

bool ContextAnalyzer::IsBrowser(const std::string &app) {
    const auto lower = Lower(app);
    constexpr std::string_view browsers[]{"firefox", "chromium", "chrome", "brave", "vivaldi",
                                          "librewolf", "zen-browser", "zen_browser", "qutebrowser", "floorp"};
    return std::ranges::any_of(browsers, [&](auto name) { return lower.contains(name); });
}

std::string ContextAnalyzer::FeedbackKey(const FocusedWindow &window, const std::string &subject,
                                         const std::string &project, const std::string &task) {
    uint64_t hash = 14695981039346656037ULL;
    for (const auto &part : {std::string_view(task), std::string_view(window.app_id),
                             std::string_view(subject), std::string_view(project),
                             std::string_view(project.empty() ? window.title : project)}) {
        for (unsigned char c : part) {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        hash ^= 255;
        hash *= 1099511628211ULL;
    }
    char buf[16];
    const auto end = std::to_chars(buf, buf + sizeof(buf), hash, 16).ptr;
    return {buf, end};
}

ActivityContext ContextAnalyzer::Classify(const FocusedWindow &window, const std::string &subject,
                                           const std::string &editorProject, const PlannedTask &task,
                                           const std::vector<RecurringActivity> &recurring,
                                           ActivityFeedback feedback, const ActivityContext *previous) {
    ActivityContext activity;
    activity.app = Lower(window.app_id);
    activity.subject = subject;
    activity.task = task.id;
    activity.taskCategory = task.category;
    activity.project = editorProject;
    activity.feedbackKey = FeedbackKey(window, subject, editorProject, task.id);
    const auto text = Lower(window.title + " " + subject + " " + editorProject);
    const bool browser = IsBrowser(activity.app);
    const bool reading = browser && (text.contains("documentation") || text.contains(".pdf") ||
        text.contains("docs.") || text.contains("arxiv.org") || text.contains("wikipedia.org") ||
        text.contains("doi.org") || text.contains("lecture") || text.contains("article"));
    activity.passive = reading || (browser && (text.contains("youtube") || text.contains("vimeo"))) ||
        activity.app.contains("pdf") || activity.app.contains("zathura") ||
        activity.app.contains("evince") || activity.app.contains("vlc") ||
        activity.app.contains("mpv") || activity.app.contains("spotify");
    const bool hasTask = !task.id.empty() || !task.title.empty() ||
                         !task.rules.appIds.empty() || !task.rules.titles.empty();
    const bool manualApp = Matches(task.rules.appIds, window.app_id) ||
                           Matches(task.rules.appIds, subject);
    const bool manualTitle = Matches(task.rules.titles, window.title) ||
                             Matches(task.rules.titles, editorProject);
    activity.hasTaskRules = !task.rules.appIds.empty() || !task.rules.titles.empty();
    const auto observedWords = Terms(text, 48);
    auto overlap = [&](const auto &terms) {
        return std::ranges::count_if(observedWords, [&](const auto &term) {
            return std::ranges::find(terms, term) != terms.end();
        });
    };
    const auto titleMatches = overlap(task.titleTerms);
    const auto relatedWords = overlap(task.contextTerms);
    const bool projectMatch = !editorProject.empty() && !task.project.empty() &&
                              Lower(task.project) == Lower(editorProject);
    const bool differentProject = !editorProject.empty() && !task.project.empty() && !projectMatch;

    if (feedback == ActivityFeedback::Ignore) {
        activity.ignored = true;
        activity.evidence = "ignored by you";
    } else if (feedback == ActivityFeedback::Belongs && hasTask) {
        activity.relevance = .99;
        activity.strongEvidence = true;
        activity.evidence = "belongs to the task";
    } else if (manualTitle || projectMatch) {
        activity.relevance = .96;
        activity.strongEvidence = true;
        activity.evidence = manualTitle ? "window title rule" : "matches the planned project";
    } else if (differentProject && titleMatches == 0) {
        activity.relevance = .12;
        activity.strongEvidence = true;
        activity.evidence = "different project";
    } else if (titleMatches >= 2 || (titleMatches == 1 && relatedWords > 0)) {
        activity.relevance = .87;
        activity.evidence = "task and activity share terms";
    } else if (manualApp) {
        // A website-specific rule is stronger than a generic browser app rule.
        activity.relevance = browser && !Matches(task.rules.appIds, subject) ? .74 : .9;
        activity.strongEvidence = true;
        activity.evidence = "allowed application or site";
    } else if (titleMatches > 0 || relatedWords >= 2) {
        activity.relevance = .64;
        activity.evidence = "some task terms match";
    } else if (reading && previous && !task.id.empty() && previous->task == task.id &&
               previous->relevance >= .8 && !previous->project.empty() &&
               !IsBrowser(previous->app)) {
        activity.relevance = .72;
        activity.evidence = "reading after task-aligned work";
    }

    if (activity.relevance < .7 && !activity.ignored) {
        for (const auto &item : recurring) {
            if (Matches(item.rules.appIds, window.app_id) || Matches(item.rules.appIds, subject) ||
                Matches(item.rules.titles, window.title)) {
                activity.category = item.name;
                activity.recurring = true;
                activity.evidence = "recurring activity rule";
                if (hasTask && activity.relevance < 0) activity.relevance = .25;
                break;
            }
        }
    }
    if (hasTask && activity.relevance < 0 && !activity.ignored && activity.hasTaskRules) {
        activity.relevance = browser ? .45 : .28;
        activity.evidence = "outside the current task rules";
    }
    if (activity.relevance >= .7) {
        if (activity.project.empty())
            activity.project = task.project.empty() ? task.title : task.project;
        activity.category = task.category;
    }
    if (browser && activity.relevance >= .7) activity.passive = true;
    return activity;
}
