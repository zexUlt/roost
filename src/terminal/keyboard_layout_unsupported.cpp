// The platforms whose layout roost does not ask: the letters judge it
// (ObserveLayout).

#include "terminal/keyboard_layout.hpp"

namespace roost {

ELayoutScript QueryOsLayout() { return ELayoutScript::Unknown; }

struct OsLayoutWatch::Impl {};

OsLayoutWatch::OsLayoutWatch() { SetOsLayout(ELayoutScript::Unknown); }

OsLayoutWatch::~OsLayoutWatch() { SetOsLayout(ELayoutScript::Unknown); }

}  // namespace roost
