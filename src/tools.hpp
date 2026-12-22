#pragma once

#include <utility>
#include <nlohmann/json.hpp>
#include <functional>
#include <string>
#include <vector>

using Approve = std::function<bool(const std::string &, const nlohmann::json &)>;

struct Tool {
    std::string name, description;
    nlohmann::json parameters;
    std::function<nlohmann::json(const nlohmann::json &)> handler;
    bool external = false;
};

struct Registry {
    static nlohmann::json Parameters(nlohmann::json properties,
                                     std::vector<std::string> required = {});
    static void Validate(const nlohmann::json &schema, const nlohmann::json &args);
    static nlohmann::json StringArg(int bytes = 512);
    static nlohmann::json LimitArg(int maximum);
    std::vector<Tool> tools;
    void Add(Tool tool);
    const Tool *Find(const std::string &name) const;
    nlohmann::json Definitions() const;
    nlohmann::json Execute(const std::string &name, const nlohmann::json &args,
                           const Approve &approve = {}) const;
};
