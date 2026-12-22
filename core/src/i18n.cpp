#include "ktm/i18n.hpp"

#include <atomic>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ktm::i18n {

namespace {

// 每条记录：key(英文原文) + 8 个翻译（简中/繁中/日/韩/法/德/西/俄）
// 英文直接返回 key，因此不单独存储。
struct Entry {
    const char* key;
    const char* v[8];
};

static const Entry kEntries[] = {
#include "i18n/i18n_table_common.inc"
#include "i18n/i18n_table_settings.inc"
#include "i18n/i18n_table_processes.inc"
#include "i18n/i18n_table_details.inc"
#include "i18n/i18n_table_perf.inc"
#include "i18n/i18n_table_tabs.inc"
#include "i18n/i18n_table_wsl.inc"
#include "i18n/i18n_table_extra.inc"
};

std::atomic<int> g_lang{static_cast<int>(Language::System)};

// 返回 v[] 下标；英文与 System 返回 -1（直接使用 key）
int translation_index(Language lang) noexcept {
    switch (lang) {
        case Language::ChineseSimplified:  return 0;
        case Language::ChineseTraditional: return 1;
        case Language::Japanese:           return 2;
        case Language::Korean:             return 3;
        case Language::French:             return 4;
        case Language::German:             return 5;
        case Language::Spanish:            return 6;
        case Language::Russian:            return 7;
        default:                           return -1;
    }
}

} // namespace

Language system_language() noexcept {
    const LANGID langid = ::GetUserDefaultUILanguage();
    switch (PRIMARYLANGID(langid)) {
        case LANG_CHINESE: {
            const WORD sub = SUBLANGID(langid);
            if (sub == SUBLANG_CHINESE_TRADITIONAL ||
                sub == SUBLANG_CHINESE_HONGKONG ||
                sub == SUBLANG_CHINESE_MACAU) {
                return Language::ChineseTraditional;
            }
            return Language::ChineseSimplified;
        }
        case LANG_JAPANESE: return Language::Japanese;
        case LANG_KOREAN:   return Language::Korean;
        case LANG_FRENCH:   return Language::French;
        case LANG_GERMAN:   return Language::German;
        case LANG_SPANISH:  return Language::Spanish;
        case LANG_RUSSIAN:  return Language::Russian;
        default:            return Language::English;
    }
}

Language effective_language(Language lang) noexcept {
    return (lang == Language::System) ? system_language() : lang;
}

void set_language(Language lang) noexcept {
    g_lang.store(static_cast<int>(lang), std::memory_order_relaxed);
}

Language language() noexcept {
    return effective_language(static_cast<Language>(g_lang.load(std::memory_order_relaxed)));
}

const char* tr(const char* key) noexcept {
    if (!key) return "";
    const Language lang = language();
    if (lang == Language::English) return key;

    const int idx = translation_index(lang);
    if (idx < 0) return key;

    for (const auto& e : kEntries) {
        if (std::strcmp(e.key, key) == 0) {
            if (e.v[idx]) return e.v[idx];
            return key;
        }
    }
    return key;
}

const char* language_name(Language lang) noexcept {
    switch (lang) {
        case Language::System:             return tr("Follow system");
        case Language::English:            return "English";
        case Language::ChineseSimplified:  return "简体中文";
        case Language::ChineseTraditional: return "繁體中文";
        case Language::Japanese:           return "日本語";
        case Language::Korean:             return "한국어";
        case Language::French:             return "Français";
        case Language::German:             return "Deutsch";
        case Language::Spanish:            return "Español";
        case Language::Russian:            return "Русский";
    }
    return "English";
}

} // namespace ktm::i18n
