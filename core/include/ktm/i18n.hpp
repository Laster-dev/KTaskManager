#pragma once

// ============================================================================
// KTaskManager 轻量 i18n 内核
// - 以英文原文作为翻译键，调用点用 KTMT("English") 包裹即可
// - 支持 9 种语言 + 「跟随系统」；运行时切换无需重启
// - 零异常、零 RTTI，纯静态表查找
// ============================================================================

namespace ktm::i18n {

enum class Language : int {
    System = 0,          // 跟随系统
    English = 1,
    ChineseSimplified = 2,
    ChineseTraditional = 3,
    Japanese = 4,
    Korean = 5,
    French = 6,
    German = 7,
    Spanish = 8,
    Russian = 9,
};

inline constexpr int kLanguageCount = 10; // 含 System

// 从 Windows 用户界面语言推断，永不返回 System
Language system_language() noexcept;

// 将 System 解析为具体语言
Language effective_language(Language lang) noexcept;

// 设置当前语言（System 表示跟随系统）
void set_language(Language lang) noexcept;

// 当前生效语言（已解析 System）
Language language() noexcept;

// 翻译：key 为英文原文；缺失时回退 key 本身
const char* tr(const char* key) noexcept;

// 语言在设置下拉框中的显示名（System 项会随当前语言本地化）
const char* language_name(Language lang) noexcept;

} // namespace ktm::i18n

// 调用点简写：KTMT("Processes") -> ktm::i18n::tr("Processes")
#define KTMT(key) ::ktm::i18n::tr(key)
