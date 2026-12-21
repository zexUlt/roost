#include "roost/qt_workarounds.hpp"

#include <QByteArray>
#include <QtGlobal>

#include <climits>

namespace roost {

void KeepTextOutOfBatchRoots() {
    if (qstrcmp(qVersion(), "6.12.0") != 0) {
        return;
    }
    // Both: a text node turns into a batch root by its children
    // (qsgbatchrenderer.cpp:1440) or by its vertices (:1445).
    for (const char* name : {"QSG_RENDERER_BATCH_NODE_THRESHOLD",
                             "QSG_RENDERER_BATCH_VERTEX_THRESHOLD"}) {
        if (!qEnvironmentVariableIsSet(name)) {
            qputenv(name, QByteArray::number(INT_MAX));
        }
    }
}

}  // namespace roost
