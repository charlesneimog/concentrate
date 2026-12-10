#pragma once

#include <chrono>
#include <optional>
#include <stop_token>
#include <string>

struct LocalActivityRequest {
    std::string application;
    std::string windowTitle;
    std::string taskTitle;
    std::string taskDescription;
};

// An optional local-only adapter can implement this with Ollama or another inference engine.
// Implementations must honor the deadline and stop token and return no result on failure.
class LocalActivityInference {
  public:
    virtual ~LocalActivityInference() = default;
    virtual std::optional<double> Relevance(const LocalActivityRequest &request,
        std::chrono::steady_clock::time_point deadline, std::stop_token stop) = 0;
};
