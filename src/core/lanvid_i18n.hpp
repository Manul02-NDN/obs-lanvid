#pragma once
// Bilingual (uk-UA / en-US) UI text helper synced with OBS locale or manual override.

#include <QString>
#include <string>

namespace obs_lanvid {

enum class UiLanguage {
    UkUa = 0,
    EnUs = 1
};

void set_obs_detected_locale(const std::string& locale_code);
void set_language_preference(const std::string& pref);  // "auto", "uk-UA", "en-US"
std::string language_preference();
UiLanguage active_language();
bool is_ukrainian();

// Concise inline bilingual string selector (guarantees zero untranslated keys in both uk-UA & en-US).
inline QString L(const char* uk_utf8, const char* en_utf8) {
    return is_ukrainian() ? QString::fromUtf8(uk_utf8) : QString::fromUtf8(en_utf8);
}

}  // namespace obs_lanvid
