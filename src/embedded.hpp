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
};
using Chat = std::function<nlohmann::json(const nlohmann::json &, const nlohmann::json &,
                                          const Output &, const std::string &)>;

class EmbeddedModel {
  public:
    static Chat Load(const ModelOptions &options, std::atomic<bool> &cancelled);
};
