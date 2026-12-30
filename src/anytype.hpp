#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "secrets.hpp"

struct Registry;

class AnytypeError : public std::runtime_error {
  public:
    AnytypeError(int status, const std::string &message)
        : std::runtime_error(message), m_Status(status) {}
    int Status() const { return m_Status; }

  private:
    int m_Status;
};

class Anytype {
  public:
    using LoadSecret = std::function<std::string(const std::string &)>;
    using SaveSecret = std::function<bool(const std::string &, const std::string &)>;

    explicit Anytype(const std::string &endpoint = "http://127.0.0.1:31009",
                     LoadSecret load = {}, SaveSecret save = {});

    std::string LoginChallengeId();
    void CreateApiKey(const std::string &challengeId, const std::string &code);
    nlohmann::json WhoAmI();
    std::string GetSpaceID();
    void SetDefaultSpace(const std::string &spaceId);
    void Configure(const std::string &apiKey, const std::string &spaceId);

    std::string ExportExchange(const std::string &space, const std::string &title,
                               const std::string &object, const std::string &markdown,
                               const std::string &replay);
    void RegisterTools(Registry &registry, std::function<void()> check = {});
    nlohmann::json GetSpaces();
    nlohmann::json GetTasks(bool refresh = false);
    nlohmann::json GetCategoriesOfTasks();
    nlohmann::json GetPage(const std::string &id);
    std::string CreateTask(const std::string &space, const std::string &title,
                           const std::string &replay, const std::string &day = {});
    std::string CreateDailyTask(const std::string &space, const std::string &day,
                                const std::string &title, int slot);

  private:
    using Json = nlohmann::json;
    using Options = std::unordered_map<std::string, Json>;

    Json Request(const std::string &path, const std::string &key, const Json *body = nullptr,
                 const std::string &replay = {}, bool patch = false);
    Json ReadPages(const std::string &path, const std::string &key, const Json *body = nullptr);
    Json ValidateKey(const std::string &key);
    std::string SpacePath(const std::string &key, const std::string &space);
    std::string WritableSpace(const std::string &key, const std::string &space);
    std::string ResolveSpace(const std::string &key, const std::string &space);
    const Json &TaskProperties(const std::string &path, const std::string &key);
    const Json &PropertyOptions(const std::string &path, const std::string &key,
                                const std::string &property);
    void Invalidate();
    static const Json &GetAnytypeObjects(const Json &payload);
    static const Json &PropertyByKey(const Json &properties, const std::string &key);
    static Json ExtractArray(const Json &property);
    static Json NormalizeTask(const Json &object, const Options &options = {});

    std::mutex m_Mutex;
    Secrets m_Secrets;
    LoadSecret m_Load;
    SaveSecret m_Save;
    httplib::Client m_Client;
    std::string m_ValidatedKey;
    Json m_Identity;
    std::chrono::steady_clock::time_point m_ValidatedAt{};
    std::string m_SchemaPath;
    std::chrono::steady_clock::time_point m_SchemaAt{};
    Json m_Properties;
    Options m_Options;
    std::string m_TaskPath;
    Json m_Tasks;
    std::chrono::steady_clock::time_point m_TasksAt{};
};
