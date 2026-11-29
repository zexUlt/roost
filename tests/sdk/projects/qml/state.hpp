// The state of the library: what the host callback writes and the QML type
// reads. It is a static of this library; it is one object only if roost and the
// QML engine loaded one image of the library.
#pragma once

#include <atomic>

class Counter;

struct State {
    std::atomic<int> Hits{0};
    // The live Counter, if the panel made one. GUI thread only.
    Counter* Live = nullptr;
};

State& GetState();

// A host callback came: counts it and tells the Counter.
void Hit();
