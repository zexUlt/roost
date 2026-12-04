#include "core/symbol_keys.hpp"

#include <Qt>

#include <array>

namespace roost {

namespace {

constexpr std::array<SymbolKey, 21> SYMBOLS = {{
    {EKey::Backquote, Qt::Key_QuoteLeft, Qt::Key_AsciiTilde},
    {EKey::Backslash, Qt::Key_Backslash, Qt::Key_Bar},
    {EKey::BracketLeft, Qt::Key_BracketLeft, Qt::Key_BraceLeft},
    {EKey::BracketRight, Qt::Key_BracketRight, Qt::Key_BraceRight},
    {EKey::Comma, Qt::Key_Comma, Qt::Key_Less},
    {EKey::Equal, Qt::Key_Equal, Qt::Key_Plus},
    {EKey::Minus, Qt::Key_Minus, Qt::Key_Underscore},
    {EKey::Period, Qt::Key_Period, Qt::Key_Greater},
    {EKey::Quote, Qt::Key_Apostrophe, Qt::Key_QuoteDbl},
    {EKey::Semicolon, Qt::Key_Semicolon, Qt::Key_Colon},
    {EKey::Slash, Qt::Key_Slash, Qt::Key_Question},
    {EKey::Digit0, Qt::Key_0, Qt::Key_ParenRight},
    {EKey::Digit1, Qt::Key_1, Qt::Key_Exclam},
    {EKey::Digit2, Qt::Key_2, Qt::Key_At},
    {EKey::Digit3, Qt::Key_3, Qt::Key_NumberSign},
    {EKey::Digit4, Qt::Key_4, Qt::Key_Dollar},
    {EKey::Digit5, Qt::Key_5, Qt::Key_Percent},
    {EKey::Digit6, Qt::Key_6, Qt::Key_AsciiCircum},
    {EKey::Digit7, Qt::Key_7, Qt::Key_Ampersand},
    {EKey::Digit8, Qt::Key_8, Qt::Key_Asterisk},
    {EKey::Digit9, Qt::Key_9, Qt::Key_ParenLeft},
}};

}  // namespace

std::span<const SymbolKey> SymbolKeys() { return SYMBOLS; }

}  // namespace roost
