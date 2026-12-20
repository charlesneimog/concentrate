#pragma once

#include <string>
#include <string_view>
#include <libsecret/secret.h>

class Secrets {
  public:
    Secrets();
    static bool Sensitive(std::string_view text);
    static std::string ResearchKey(const char *service);
    static bool SetResearchKey(const char *service, const std::string &key);

    bool SaveSecret(const std::string &key, const std::string &value);
    std::string LoadSecret(const std::string &key);

  private:
    SecretSchema m_Schema;
};
