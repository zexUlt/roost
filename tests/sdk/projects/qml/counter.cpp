#include "counter.hpp"

#include "state.hpp"

Counter::Counter(QObject* parent) : QObject(parent) { GetState().Live = this; }

Counter::~Counter() {
    State& state = GetState();
    if (state.Live == this) {
        state.Live = nullptr;
    }
}

int Counter::Count() const { return GetState().Hits; }

QString Counter::StateAddress() const {
    return QString::number(reinterpret_cast<quintptr>(&GetState()));
}
