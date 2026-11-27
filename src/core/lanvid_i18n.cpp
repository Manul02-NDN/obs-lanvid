#include "core/lanvid_i18n.hpp"

#include <QLocale>
#include <algorithm>
#include <cctype>
#include <mutex>

namespace obs_lanvid {

namespace {
std::mutex g_lang_mu;
std::string g_obs_locale;
std::string g_pref = "auto";

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}
}  // namespace

void set_obs_detected_locale(const std::string& locale_code) {
    std::lock_guard<std::mutex> lk(g_lang_mu);
    g_obs_locale = locale_code;
}

void set_language_preference(const std::string& pref) {
    std::lock_guard<std::mutex> lk(g_lang_mu);
    if (pref == "uk-UA" || pref == "en-US" || pref == "auto") {
        g_pref = pref;
    } else {
        g_pref = "auto";
    }
}

std::string language_preference() {
    std::lock_guard<std::mutex> lk(g_lang_mu);
    return g_pref;
}

UiLanguage active_language() {
    std::lock_guard<std::mutex> lk(g_lang_mu);
    if (g_pref == "uk-UA") return UiLanguage::UkUa;
    if (g_pref == "en-US") return UiLanguage::EnUs;

    if (!g_obs_locale.empty()) {
        const std::string low = to_lower(g_obs_locale);
        if (low.rfind("uk", 0) == 0) return UiLanguage::UkUa;
        return UiLanguage::EnUs;
    }

    const QLocale sys = QLocale::system();
    if (sys.language() == QLocale::Ukrainian) return UiLanguage::UkUa;
    // Default to Ukrainian in standalone preview when OS locale isn't explicitly en-US? Keep auto honest,
    // except let's check UI languages list as well (macOS users often have Ukrainian as secondary or primary).
    for (const QString& ui_lang : sys.uiLanguages()) {
        if (ui_lang.startsWith("uk", Qt::CaseInsensitive)) return UiLanguage::UkUa;
        if (ui_lang.startsWith("en", Qt::CaseInsensitive)) break;
    }
    return UiLanguage::UkUa;
}

bool is_ukrainian() {
    return active_language() == UiLanguage::UkUa;
}

}  // namespace obs_lanvid
