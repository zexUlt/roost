#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>

#include <functional>

namespace roost {

// `Roost.bottomPanel`: which panel the bottom area of the window shows
// (docs/design/06-panels.md). `current` is the full id of the panel
// ("<plugin id>.<id>", as `contributes.bottomPanels` declares it) or empty
// while the area is closed. open(id) shows the panel, close() hides the area,
// toggle(id) opens the panel unless it is the current one, in which case it
// closes the area. An id that no loaded plugin declares, or a panel that cannot
// be made, is a warning in the log and changes nothing.
//
// The object only holds the state and the three calls. What a panel is, and
// the area that shows it, are the window's: roost::BottomPanels (the controller
// made next to the loader) hands over the check that an id can be opened
// (SetPreparer) and follows `currentChanged`. In a window without it every
// open() is a warning. GUI thread only.
class BottomPanel : public QObject {
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(QString current READ current NOTIFY currentChanged)

public:
    // Makes the panel `id` ready to be shown (its instance exists); false if
    // it cannot be: the id is unknown or the panel failed to load.
    using Preparer = std::function<bool(const QString& id)>;

    explicit BottomPanel(QObject* parent = nullptr);

    QString current() const { return Current_; }

    // From C++ only: the check of open(). Empty removes it. The controller
    // sets it before any QML calls open.
    void SetPreparer(Preparer preparer) { Preparer_ = std::move(preparer); }

    // From C++ only: closes the area without a check; the controller calls it
    // when the plugin of the current panel goes away.
    void Reset() { Set({}); }

    Q_INVOKABLE void open(const QString& id);
    Q_INVOKABLE void close();
    Q_INVOKABLE void toggle(const QString& id);

signals:
    void currentChanged();

private:
    void Set(const QString& id);
    // open() and the opening half of toggle(); `call` names the one that was
    // made, for the warning.
    void Open(const QString& id, const char* call);

    QString Current_;
    Preparer Preparer_;
};

}  // namespace roost
