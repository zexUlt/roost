#include "state.hpp"

#include "counter.hpp"

State& GetState() {
    static State state;
    return state;
}

void Hit() {
    State& state = GetState();
    ++state.Hits;
    if (state.Live != nullptr) {
        emit state.Live->CountChanged();
    }
}
