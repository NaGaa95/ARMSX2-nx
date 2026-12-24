#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

// The launcher's own texts in seven languages. What has no translation is shown as it is.
class LauncherLocalization
{
public:
  void SetLanguage(std::string_view preference);
  std::string_view Translate(std::string_view source) const;
  std::string_view Preference() const { return m_preference; }
  std::string_view ResolvedCode() const { return m_resolved; }

private:
  std::string m_preference{"system"};
  std::string m_resolved{"en"};
  std::unordered_map<std::string_view, std::string_view> m_catalog;
};

