#include "session_stats.hpp"

#include "stats.hpp"

SessionStats::SessionStats(QObject* parent) : QObject(parent) {
    session_stats::GetStats().Watch(this, [this] { emit Changed(); });
}

SessionStats::~SessionStats() { session_stats::GetStats().Unwatch(this); }

QVariantMap SessionStats::Counts() const {
    QVariantMap counts;
    for (const auto& [state, count] : session_stats::GetStats().Counts()) {
        counts.insert(QString::fromStdString(state), count);
    }
    return counts;
}

int SessionStats::Total() const { return session_stats::GetStats().Total(); }

bool SessionStats::Loaded() const { return session_stats::GetStats().Loaded(); }

QStringList SessionStats::Unavailable() const {
    QStringList agents;
    for (const std::string& agent : session_stats::GetStats().Unavailable()) {
        agents.append(QString::fromStdString(agent));
    }
    return agents;
}
