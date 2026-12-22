#pragma once

#include "http.hpp"
#include <ctime>
#include <nlohmann/json.hpp>

namespace Agenda {
using Json = nlohmann::json;
using Time = std::time_t;
std::string Local(Time at, const char *format = "%Y-%m-%dT%H:%M");
std::string Utc(Time at);
Time ParseLocal(const std::string &value);
Time Midnight(Time at, int days = 0);

Json Expand(const std::string &ical, Time from, Time to);
std::string Serialize(const std::string &original, const Json &event, const std::string &operation);

class CalDav {
  public:
    explicit CalDav(DavRequest request) : m_Request(std::move(request)) {}
    Json Discover() const;
    Json Events(const std::string &calendar, Time from, Time to) const;
    DavResponse Get(const std::string &href) const;
    void Write(const std::string &href, const std::string &body, const std::string &etag) const;

  private:
    DavResponse Send(const std::string &method, const std::string &path,
                     const std::string &body = {}, const std::string &etag = {}, int depth = -1) const;
    DavRequest m_Request;
};
}
