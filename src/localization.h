#pragma once

#include <cstdint>

namespace fonias {

enum class Language : uint32_t { English, PortugueseBrazil, Spanish, ChineseSimplified, Count };

inline constexpr const wchar_t* LanguageNames[] = {
    L"English", L"Português (Brasil)", L"Español", L"简体中文"
};

enum class Msg {
#define STRING(id, ...) id,
#include "translations.inc"
#undef STRING
    Count,
};

Language ParseLanguage(uint32_t value);
Language CurrentLanguage();
void SelectLanguage(Language language);
const wchar_t* Tr(Msg message);

}
