#pragma once

#include <atomic>
#include <functional>
#include <nlohmann/json.hpp>

struct ModelOptions {
    std::string path;
    int context = 16384;
    int threads = 4;
    int gpuLayers = 0;
    double temperature = .7;
    double topP = .95;
    int topK = 40;
    bool operator==(const ModelOptions &) const = default;
};

using Output = std::function<void(const std::string &)>;
using Chat = std::function<nlohmann::json(const nlohmann::json &, const nlohmann::json &,
                                          const Output &, const std::string &)>;

class EmbeddedModel {
  public:
    static Chat Load(const ModelOptions &options, std::atomic<bool> &cancelled);
};
