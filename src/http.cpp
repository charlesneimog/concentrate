#include <cctype>
#include "http.hpp"

#include <httplib.h>
#include <arpa/inet.h>
#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <vector>

namespace {
constexpr size_t maxBytes = 4 * 1024 * 1024;

// ─────────────────────────────────────
httplib::detail::UrlComponents Parse(const std::string &url) {
    httplib::detail::UrlComponents parts;
    int port;
    if (url.size() > 8192 ||
        std::any_of(url.begin(), url.end(),
                    [](unsigned char c) { return c <= 32 || c == 127 || c == '\\'; }) ||
        !httplib::detail::parse_url(url, parts) ||
        (parts.scheme != "http" && parts.scheme != "https") || parts.host.empty() ||
        parts.host.find('%') != std::string::npos ||
        (!parts.port.empty() && !httplib::detail::parse_port(parts.port, port))) {
        throw std::invalid_argument("Expected an HTTP(S) URL without credentials or spaces");
    }
    return parts;
}

// ─────────────────────────────────────
bool PublicAddress(const std::string &ip) {
    unsigned char b[16];
    if (inet_pton(AF_INET, ip.c_str(), b) == 1) {
        return !(b[0] == 0 || b[0] == 10 || b[0] == 127 || b[0] >= 224 ||
                 (b[0] == 100 && b[1] >= 64 && b[1] <= 127) || (b[0] == 169 && b[1] == 254) ||
                 (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
                 (b[0] == 192 && (b[1] == 168 || (b[1] == 0 && b[2] == 0))) ||
                 (b[0] == 198 && (b[1] == 18 || b[1] == 19)));
    }
    // Global unicast only. Exclude transition prefixes (6to4 and Teredo).
    return inet_pton(AF_INET6, ip.c_str(), b) == 1 && (b[0] & 0xe0) == 0x20 &&
           !(b[0] == 0x20 && (b[1] == 2 || (b[1] == 1 && b[2] == 0 && b[3] == 0)));
}

// ─────────────────────────────────────
std::string PublicIp(const std::string &host) {
    std::vector<std::string> addresses;
    httplib::hosted_at(host, addresses);
    if (addresses.empty()) {
        throw std::runtime_error("Cannot resolve " + host);
    }
    for (const auto &ip : addresses) {
        if (!PublicAddress(ip)) {
            throw std::runtime_error("Blocked non-public address for " + host);
        }
    }
    return addresses.front();
}

// ─────────────────────────────────────
std::string Request(std::string url, const UrlCheck &check = {}, std::string *finalUrl = nullptr,
                    bool follow = false, const std::string &braveKey = {}, bool icon = false) {
    const auto limit = icon ? 128 * 1024 : maxBytes;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(icon ? 4 : 25);
    for (int hop = 0; hop <= 5; ++hop) {
        const auto parts = Parse(url);
        if (check) {
            check(url);
        }
        httplib::Client client(url);
        if (!client.is_valid()) {
            throw std::runtime_error("Invalid HTTP client configuration");
        }
        {
            // Pin the checked IP, keeping the original hostname for Host and TLS.
            client.set_hostname_addr_map({{parts.host, PublicIp(parts.host)}});
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            throw std::runtime_error("HTTP request timed out");
        }
        client.set_connection_timeout(5);
        client.set_read_timeout(15);
        client.set_write_timeout(15);
        client.set_max_timeout(remaining);
        client.set_payload_max_length(limit);
        client.set_follow_location(false);
        client.enable_server_certificate_verification(true);
        client.enable_server_hostname_verification(true);

        httplib::Request req;
        req.method = "GET";
        req.path = (parts.path.empty() ? "/" : parts.path) + parts.query;
        req.set_header("User-Agent", "Concentrate/1.0 (local research assistant, cpp-httplib)");
        if (!braveKey.empty()) {
            if (parts.scheme != "https" || parts.host != "api.search.brave.com" || follow) {
                throw std::invalid_argument("Invalid Brave endpoint");
            }
            req.set_header("Accept", "application/json");
            req.set_header("X-Subscription-Token", braveKey);
        }
        std::string result;
        req.content_receiver = [&](const char *data, size_t size, size_t, size_t) {
            if (size > limit - result.size()) {
                return false;
            }
            result.append(data, size);
            return true;
        };

        auto res = client.send(req);
        if (!res) {
            throw std::runtime_error(parts.host + ": " + httplib::to_string(res.error()));
        }
        const int status = res->status;

        if (status >= 200 && status < 300) {
            if (finalUrl) {
                *finalUrl = url;
            }
            return result;
        }
        if (!follow) {
            throw std::runtime_error("Provider HTTP " + std::to_string(status));
        }
        auto location = res->get_header_value("Location");
        if (location.empty() ||
            (status != 301 && status != 302 && status != 303 && status != 307 && status != 308)) {
            throw std::runtime_error(parts.host + " HTTP " + std::to_string(status));
        }
        location = httplib::detail::resolve_relative_location(location, req.path);
        if (location.compare(0, 2, "//") == 0) {
            url = parts.scheme + ":" + location;
        } else if (location.front() == '/') {
            url = url.substr(0, url.find_first_of("/?#", parts.scheme.size() + 3)) + location;
        } else {
            url = location;
        }
    }
    throw std::runtime_error("Too many HTTP redirects");
}

}

// ─────────────────────────────────────
std::string Http::Encode(const std::string &value) {
    return httplib::encode_uri_component(value);
}
// ─────────────────────────────────────
std::string Http::Decode(const std::string &value) {
    return httplib::decode_uri_component(value);
}
// ─────────────────────────────────────
void Http::ValidateUrl(const std::string &url) {
    Parse(url);
}
// ─────────────────────────────────────
std::string Http::Host(const std::string &url) {
    auto name = Parse(url).host;
    while (!name.empty() && name.back() == '.') {
        name.pop_back();
    }
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return name;
}
// ─────────────────────────────────────
std::string Http::Page(std::string &url, const UrlCheck &check) {
    return Request(url, check, &url, true);
}
// Public DNS, pinned IP and TLS verification as for research. No arbitrary
// paths, ports, redirects, provider tokens, cookies or page referrers.
std::string Http::Favicon(const std::string &host) {
    const auto dot = host.rfind('.');
    if (host.size() > 253 || dot == host.npos || dot == 0 || dot + 2 >= host.size() ||
        host.front() == '.' || host.contains("..") ||
        host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != host.npos ||
        host.find_first_not_of("abcdefghijklmnopqrstuvwxyz", dot + 1) != host.npos ||
        host.ends_with(".local") || host.ends_with(".localhost") || host.ends_with(".internal"))
        throw std::invalid_argument("Expected a public website hostname");
    return Request("https://" + host + "/favicon.ico", {}, nullptr, false, {}, true);
}

std::string Http::GetOnce(const std::string &url) {
    return Request(url);
}
std::string Http::Brave(const std::string &query, int count, const std::string &key) {
    if (key.empty() || key.size() > 256 ||
        key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
            key.npos) {
        throw std::invalid_argument("Invalid Brave API key");
    }
    return Request("https://api.search.brave.com/res/v1/web/search?q=" + Encode(query) +
                       "&count=" + std::to_string(std::clamp(count, 1, 20)),
                   {}, nullptr, false, key);
}

// Credentials are confined to this origin. DAV hrefs never select a host or a redirect.
DavRequest NextcloudClient(const std::string &user, const std::string &password) {
    auto client = std::make_shared<httplib::Client>(std::string(NextcloudOrigin));
    client->set_connection_timeout(5);
    client->set_read_timeout(12);
    client->set_write_timeout(12);
    client->set_max_timeout(std::chrono::seconds(20));
    client->set_payload_max_length(4 * maxBytes);
    client->set_follow_location(false);
    client->set_path_encode(false);
    client->set_keep_alive(true);
    client->enable_server_certificate_verification(true);
    client->enable_server_hostname_verification(true);
    client->set_basic_auth(user, password);
    return [client](const std::string &method, const std::string &path, const std::string &body,
                    const std::string &etag, int depth) -> DavResponse {
        httplib::Request req;
        req.method = method;
        req.path = path;
        req.body = body;
        if (depth >= 0) req.set_header("Depth", std::to_string(depth));
        if (!body.empty())
            req.set_header("Content-Type", method == "PUT" ? "text/calendar; charset=utf-8"
                                                          : "application/xml; charset=utf-8");
        if (!etag.empty()) req.set_header(etag == "*" ? "If-None-Match" : "If-Match", etag);
        auto result = client->send(req);
        if (!result) throw std::runtime_error("Nextcloud unavailable. Check connectivity and TLS.");
        return {result->status, std::move(result->body), result->get_header_value("ETag")};
    };
}
