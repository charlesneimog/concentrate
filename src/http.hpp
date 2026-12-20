#pragma once

#include <string>
#include <functional>

using UrlCheck = std::function<void(const std::string &)>;
class Http {
  public:
    static std::string Encode(const std::string &value);
    static std::string Decode(const std::string &value);
    static void ValidateUrl(const std::string &url);
    static std::string Host(const std::string &url);

    static std::string Page(std::string &url, const UrlCheck &check);
    static std::string Brave(const std::string &query, int count, const std::string &key);
    static std::string GetOnce(const std::string &url);
};
