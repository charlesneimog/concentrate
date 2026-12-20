#include "secrets.hpp"
#include <iostream>
#include <cctype>
#include <spdlog/spdlog.h>

// ─────────────────────────────────────
Secrets::Secrets()
    : m_Schema{"io.Concentrate.Secret",
               SECRET_SCHEMA_NONE,
               {{"key", SECRET_SCHEMA_ATTRIBUTE_STRING},
                {nullptr, static_cast<SecretSchemaAttributeType>(0)}}} {}

// ─────────────────────────────────────
bool Secrets::SaveSecret(const std::string &key, const std::string &value) {
    if (key.empty() || value.empty()) {
        return false;
    }

    GError *error = nullptr;

    gboolean ok =
        secret_password_store_sync(&m_Schema, SECRET_COLLECTION_DEFAULT, "Concentrate secret",
                                   value.c_str(), nullptr, &error, "key", key.c_str(), nullptr);

    if (error) {
        spdlog::error("failed to store secret: {}", error->message);
        g_clear_error(&error);
        return false;
    }

    return ok;
}

// ─────────────────────────────────────
std::string Secrets::LoadSecret(const std::string &key) {
    if (key.empty()) {
        return "";
    }

    GError *error = nullptr;

    gchar *secret =
        secret_password_lookup_sync(&m_Schema, nullptr, &error, "key", key.c_str(), nullptr);

    if (error) {
        spdlog::error("failed to lookup secret: {}", error->message);
        g_clear_error(&error);
        return "";
    }

    if (!secret) {
        return "";
    }

    std::string value(secret);
    secret_password_free(secret);
    return value;
}

// Keep access to existing My Own AI keys without copying credentials into SQLite.
namespace {
const SecretSchema researchSchema = {
    "io.myownai.Anytype", SECRET_SCHEMA_NONE,
    {{"service", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}};
}

std::string Secrets::ResearchKey(const char *service) {
    GError *error = nullptr;
    auto *key = secret_password_lookup_sync(&researchSchema, nullptr, &error, "service", service, nullptr);
    if (error) {
        g_clear_error(&error);
        return {};
    }
    std::string result = key ? key : "";
    if (key) secret_password_free(key);
    return result;
}

bool Secrets::SetResearchKey(const char *service, const std::string &key) {
    if (key.empty())
        return secret_password_clear_sync(&researchSchema, nullptr, nullptr, "service", service, nullptr);
    return secret_password_store_sync(&researchSchema, SECRET_COLLECTION_DEFAULT,
        "Concentrate research", key.c_str(), nullptr, nullptr, "service", service, nullptr);
}

// Reject recognizable credentials in free text as well as structured tool arguments.
bool Secrets::Sensitive(std::string_view text) {
    std::string lower(text);
    for (char &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const char *prefix : {"bearer ", "sk-proj-", "github_pat_", "ghp_", "xoxb-",
                               "-----begin private key", "x-subscription-token:"}) {
        if (lower.contains(prefix)) return true;
    }
    for (std::string_view label : {"brave_key", "scholar_key", "api_key", "api-key", "apikey", "api key", "password",
                                   "access_token", "authorization", "client_secret", "refresh_token"}) {
        auto pos = lower.find(label);
        while (pos != lower.npos) {
            pos += label.size();
            const auto end = lower.find_first_not_of(" \t\"'", pos);
            if (end != lower.npos && (lower[end] == ':' || lower[end] == '=')) return true;
            pos = lower.find(label, pos);
        }
    }
    return false;
}
