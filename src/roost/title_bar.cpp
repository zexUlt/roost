#include "roost/title_bar.hpp"

namespace roost {

TitleBar::TitleBar(QObject* parent) : QObject(parent) {}

// The macOS bodies are in title_bar_macos.mm.
#ifndef Q_OS_MACOS
void TitleBar::hideTitle(QWindow* /*window*/) const {}

qreal TitleBar::buttonsRight(QWindow* /*window*/) const { return 0; }

void TitleBar::doubleClick(QWindow* /*window*/) const {}
#endif

}  // namespace roost
