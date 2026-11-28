#pragma once

#include <QString>
#include <QStringList>

namespace roost::testing {

struct Result {
    bool Ok = false;
    // What the program printed, errors included.
    QString Output;
};

constexpr int DEFAULT_RUN_TIMEOUT_MS = 120000;

// Runs a program to the end: Ok when it exited normally with 0. A program that
// is still running after timeoutMs is killed and its Output starts with
// "timed out".
Result Run(const QString& program, const QStringList& arguments,
           int timeoutMs = DEFAULT_RUN_TIMEOUT_MS);

}  // namespace roost::testing
