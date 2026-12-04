#pragma once

#include <span>

#include "core/vt_key_encoder.hpp"

namespace roost {

// A key of the US main block that is not a letter: the 11 symbol keys and the
// 10 digits, with the Qt key each types without and with Shift (Qt names a
// shifted symbol by the symbol: Shift+1 is Qt::Key_Exclam).
struct SymbolKey {
    EKey Key;
    int Unshifted;
    int Shifted;
};

// The 21 symbol and digit keys, the one table of them: BindingKey, MapQtKey
// and MatchForm read it.
std::span<const SymbolKey> SymbolKeys();

}  // namespace roost
