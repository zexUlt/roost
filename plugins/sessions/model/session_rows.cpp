#include "sessions/model/session_rows.hpp"

#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <map>
#include <tuple>

#include "sessions/model/directory.hpp"

namespace roost::sessions {

namespace {

const QString DONE = QStringLiteral("done");
const QString WORKING = QStringLiteral("working");
const QString UNCATEGORIZED = QStringLiteral("uncategorized");

Row SessionRow(const SessionEntry& session, const QString& key,
               const QString& opened) {
    Row row;
    row.Kind = ERowKind::Session;
    row.Key = key;
    row.Category = session.Category;
    row.Agent = session.Agent;
    row.Id = session.Id;
    row.Title = TitleOf(session);
    row.AgentTitle = session.AgentTitle;
    row.State = session.State;
    row.Cwd = session.Cwd;
    row.StartedAt = session.StartedAt;
    row.WaitingSince = session.WaitingSince;
    row.Unread = session.Unread;
    row.IsOpen = key == opened;
    row.Archived = session.Archived;
    return row;
}

struct Group {
    std::vector<const SessionEntry*> Members;
    int Unread = 0;
    int Ranked = 0;
};

// The order of the waiting queue: the live ones first, then by the start of
// the wait.
bool WaitsBefore(const SessionEntry* a, const SessionEntry* b) {
    return std::tie(a->Ended, a->WaitingSince) <
           std::tie(b->Ended, b->WaitingSince);
}

}  // namespace

QString TitleOf(const SessionEntry& session) {
    return session.Name.isEmpty() ? session.AgentTitle : session.Name;
}

QString StateWord(const QString& state) {
    return state == QStringLiteral("blocked") ||
                   state == QStringLiteral("needs_input")
               ? QStringLiteral("waiting")
               : state;
}

QString WaitingText(qint64 sinceMs, qint64 nowMs) {
    if (sinceMs <= 0) {
        return QStringLiteral("waiting");
    }
    const qint64 minutes = (nowMs - sinceMs) / 60000;
    if (minutes < 1) {
        return QStringLiteral("waiting < 1 min");
    }
    return minutes < 60 ? QStringLiteral("waiting %1 min").arg(minutes)
                        : QStringLiteral("waiting %1 h").arg(minutes / 60);
}

QString ShortPath(const QString& path, const QString& home) {
    QString rest = path;
    QString result;
    if (home.size() > 1 && IsUnder(path, home)) {
        result = QStringLiteral("~");
        rest = path.mid(home.size());
    } else if (path.startsWith(QLatin1Char('/'))) {
        result = QStringLiteral("/");
        rest = path.mid(1);
    }
    const QStringList parts = rest.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const QString& part = parts[i];
        if (!result.isEmpty() && !result.endsWith(QLatin1Char('/'))) {
            result += QLatin1Char('/');
        }
        if (i + 1 == parts.size()) {
            result += part;
            break;
        }
        // The first character, a hidden folder keeps its dot with it.
        qsizetype keep = part.startsWith(QLatin1Char('.')) ? 2 : 1;
        if (keep <= part.size() && part[keep - 1].isHighSurrogate()) {
            ++keep;
        }
        result += part.left(keep);
    }
    return result;
}

const SessionEntry* OldestWaiting(const std::vector<SessionEntry>& sessions,
                                  const QString& openedKey) {
    std::vector<const SessionEntry*> waiting;
    for (const SessionEntry& session : sessions) {
        if (session.WaitingSince > 0 && !session.Archived) {
            waiting.push_back(&session);
        }
    }
    // Stable: a tie stays in the order of the source.
    std::ranges::stable_sort(waiting, WaitsBefore);
    const auto opened = std::ranges::find_if(waiting, [&](const auto* session) {
        return SessionKey(session->Agent, session->Id) == openedKey;
    });
    if (waiting.empty()) {
        return nullptr;
    }
    return opened == waiting.end()
               ? waiting.front()
               : waiting[(opened - waiting.begin() + 1) % waiting.size()];
}

QStringList QueryWords(const QString& query) {
    return query.toLower().split(
        QRegularExpression(QStringLiteral("\\s+"),
                           QRegularExpression::UseUnicodePropertiesOption),
        Qt::SkipEmptyParts);
}

bool Matches(const SessionEntry& session, const QStringList& words) {
    // The word the row shows beside the raw state: a search finds what the
    // user reads, and what it found before.
    const QString word = StateWord(session.State);
    const QString haystack =
        (TitleOf(session) + QLatin1Char(' ') + session.State +
         (word == session.State ? QString() : QLatin1Char(' ') + word) +
         QLatin1Char(' ') +
         (session.Category.isEmpty() ? UNCATEGORIZED : session.Category))
            .toLower();
    return std::ranges::all_of(
        words, [&](const QString& word) { return haystack.contains(word); });
}

QString SessionKey(const QString& agent, const QString& id) {
    return agent + QLatin1Char('/') + id;
}

RowsResult BuildRows(const std::vector<SessionEntry>& sessions,
                     const ViewState& view) {
    RowsResult result;
    const QStringList words = QueryWords(view.Query);

    std::map<QString, Group> groups;
    std::vector<const SessionEntry*> flat;
    for (const SessionEntry& session : sessions) {
        if (session.Archived != view.ViewArchive) {
            continue;
        }
        const QString key = SessionKey(session.Agent, session.Id);
        const bool opened = key == view.Opened;
        const bool active = session.State != DONE;

        ++result.Counts.All;
        result.Counts.Active += active ? 1 : 0;
        result.Counts.Unread += session.Unread ? 1 : 0;

        if (view.Tab == ETab::Active && !active && !opened) {
            continue;
        }
        if (view.Tab == ETab::Unread && !session.Unread && !opened) {
            continue;
        }
        if (!Matches(session, words)) {
            continue;
        }
        if (view.Sort != ESort::Category) {
            flat.push_back(&session);
            continue;
        }
        Group& group = groups[session.Category];
        group.Members.push_back(&session);
        group.Unread += session.Unread ? 1 : 0;
        group.Ranked += session.Ranked ? 1 : 0;
    }

    if (view.Sort != ESort::Category) {
        const auto lastActive = [](const SessionEntry* s) {
            return s->ActiveAt > 0 ? s->ActiveAt : s->StartedAt;
        };
        // Stable: ties stay in the order of the source.
        if (view.Sort == ESort::Waiting) {
            std::ranges::stable_sort(flat, [](const auto* a, const auto* b) {
                const bool aWaits = a->WaitingSince > 0;
                const bool bWaits = b->WaitingSince > 0;
                if (aWaits || bWaits) {
                    return aWaits && (!bWaits || WaitsBefore(a, b));
                }
                return a->Ranked && !b->Ranked;
            });
        } else {
            std::ranges::stable_sort(flat, [&](const auto* a, const auto* b) {
                return lastActive(a) > lastActive(b);
            });
        }
        for (const SessionEntry* session : flat) {
            result.Rows.push_back(
                SessionRow(*session, SessionKey(session->Agent, session->Id),
                           view.Opened));
        }
        return result;
    }

    // As a dict built from enumerate: a repeated category takes its last place.
    std::map<QString, int> pins;
    for (int i = 0; i < view.Pinned.size(); ++i) {
        pins.insert_or_assign(view.Pinned[i], i);
    }
    const int unpinned = static_cast<int>(pins.size());

    std::vector<const std::pair<const QString, Group>*> order;
    for (const auto& group : groups) {
        order.push_back(&group);
    }
    auto sortKey = [&](const auto* group) {
        const auto pin = pins.find(group->first);
        const bool pinned = pin != pins.end();
        return std::make_tuple(pinned ? pin->second : unpinned,
                               pinned ? 0 : -group->second.Ranked,
                               group->first.isEmpty(), group->first);
    };
    std::ranges::stable_sort(order, [&](const auto* a, const auto* b) {
        return sortKey(a) < sortKey(b);
    });

    bool afterPinned = false;
    for (const auto* entry : order) {
        const QString& category = entry->first;
        const Group& group = entry->second;
        const bool folded = view.Folded.contains(category);

        Row header;
        header.Kind = ERowKind::Header;
        header.Key = QStringLiteral("header:") + category;
        header.Category = category;
        header.Count = static_cast<int>(group.Members.size());
        header.UnreadCount = group.Unread;
        header.Folded = folded;
        header.Pinned = pins.contains(category);
        header.StartsUnpinned = afterPinned && !header.Pinned;
        afterPinned = header.Pinned;
        result.Rows.push_back(std::move(header));

        if (folded) {
            continue;
        }
        // Stable: the ranked first, the rest in the order given.
        std::vector<const SessionEntry*> members = group.Members;
        std::ranges::stable_partition(
            members, [](const SessionEntry* s) { return s->Ranked; });
        for (const SessionEntry* session : members) {
            result.Rows.push_back(
                SessionRow(*session, SessionKey(session->Agent, session->Id),
                           view.Opened));
        }
    }
    return result;
}

}  // namespace roost::sessions
