#pragma once

#include <atomic>
#include <functional>
#include <stdexcept>
#include <nlohmann/json.hpp>

struct ModelFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct ModelOptions {
    std::string path;
    int context = 16384;
    bool operator==(const ModelOptions &) const = default;
};

struct Output : std::function<void(const std::string &)> {
    using std::function<void(const std::string &)>::function;
    std::function<void(const nlohmann::json &)> activity;
    // Receives each prompt as it leaves for the model and the raw text it returns.
    std::function<void(const nlohmann::json &)> trace;
    // Answer without reasoning first. A small model can otherwise spend the whole
    // reply limit on it and never reach the JSON.
    bool direct = false;
};
using Chat = std::function<nlohmann::json(const nlohmann::json &, const nlohmann::json &,
                                          const Output &, const std::string &)>;

class EmbeddedModel {
  public:
    // The JSON inside a reply, without reasoning markers or one enclosing Markdown fence.
    static std::string Structured(std::string text);
    static Chat Load(const ModelOptions &options, std::atomic<bool> &cancelled);
};
