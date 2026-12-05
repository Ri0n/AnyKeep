#ifndef ANYKEEP_ACTIVITYLOG_H
#define ANYKEEP_ACTIVITYLOG_H

#include <QDateTime>
#include <QStringList>

namespace AnyKeep {

// Bounded UI activity history. Owners retain their existing notification and
// thread-affinity policies; this value type has no event loop or shared state.
class ActivityLog {
public:
    explicit ActivityLog(qsizetype capacity = 500) : capacity_(qMax<qsizetype>(1, capacity)) {}

    static QString timestamp()
    {
        return QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    }

    bool append(const QString &message, const QString &time = {})
    {
        if (message.isEmpty())
            return false;
        if (entries_.size() >= capacity_)
            entries_.removeFirst();
        entries_.append(QStringLiteral("[%1] %2").arg(time.isEmpty() ? timestamp() : time, message));
        return true;
    }

    bool clear()
    {
        if (entries_.isEmpty())
            return false;
        entries_.clear();
        return true;
    }

    const QStringList &entries() const { return entries_; }
    QString text() const { return entries_.join(QLatin1Char('\n')); }

private:
    qsizetype capacity_;
    QStringList entries_;
};

} // namespace AnyKeep

#endif
