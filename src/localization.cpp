#include "localization.h"

#include <iterator>

namespace fonias {
namespace {

constexpr const wchar_t* Strings[][static_cast<unsigned>(Language::Count)] = {
#define STRING(id, english, portuguese, spanish, chinese) {english, portuguese, spanish, chinese},
#include "translations.inc"
#undef STRING
};

static_assert(std::size(Strings) == static_cast<unsigned>(Msg::Count));
static_assert(std::size(LanguageNames) == static_cast<unsigned>(Language::Count));
Language selected = Language::English;

}

Language ParseLanguage(uint32_t value) {
    return value < static_cast<uint32_t>(Language::Count) ? static_cast<Language>(value) : Language::English;
}

Language CurrentLanguage() { return selected; }

void SelectLanguage(Language language) { selected = ParseLanguage(static_cast<uint32_t>(language)); }

const wchar_t* Tr(Msg message) { return Strings[static_cast<unsigned>(message)][static_cast<unsigned>(selected)]; }

}
