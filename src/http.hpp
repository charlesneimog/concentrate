#pragma once

#include <string_view>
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
    static std::string Favicon(const std::string &host);
    static std::string GetOnce(const std::string &url);
};

struct DavResponse {
    int status;
    std::string body, etag;
};
using DavRequest = std::function<DavResponse(const std::string &method, const std::string &path,
                                             const std::string &body, const std::string &etag,
                                             int depth)>;
inline constexpr std::string_view NextcloudOrigin = "https://nextcloud.charlesneimog.duckdns.org";
DavRequest NextcloudClient(const std::string &user, const std::string &password);
