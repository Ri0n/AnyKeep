#include "backupdocument.h"

#include <QCryptographicHash>
#include <QFile>

namespace AnyKeep {

bool BackupDocument::isUri(const QString &path)
{
    return path.startsWith(QStringLiteral("content://"));
}

QString BackupDocument::copy(const QString &source, const QString &destination, bool verifyDestination,
                             const PortableBackup::Continue &keepGoing, qint64 maximum)
{
    QFile input(source), output(destination);
    if (!input.open(QIODevice::ReadOnly))
        return input.errorString();
    if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return output.errorString();

    QByteArray buffer(64 * 1024, Qt::Uninitialized);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 total = 0;
    for (;;) {
        if (keepGoing && !keepGoing())
            return QStringLiteral("Backup document transfer cancelled");
        const auto count = input.read(buffer.data(), buffer.size());
        if (count < 0)
            return input.errorString();
        if (!count)
            break;
        if (count > maximum - total)
            return QStringLiteral("Backup document exceeds the supported size");
        total += count;
        if (verifyDestination)
            hash.addData(QByteArrayView(buffer.constData(), count));
        qint64 written = 0;
        while (written < count) {
            const auto n = output.write(buffer.constData() + written, count - written);
            if (n <= 0)
                return output.errorString();
            written += n;
        }
    }
    if (!output.flush())
        return output.errorString();
    output.close();
    if (!verifyDestination)
        return {};

    // A successful provider write is not proof of durable, complete contents.
    // Read the document back, including EOF, before reporting success.
    if (!output.open(QIODevice::ReadOnly))
        return output.errorString();
    QCryptographicHash check(QCryptographicHash::Sha256);
    qint64 remaining = total;
    for (;;) {
        if (keepGoing && !keepGoing())
            return QStringLiteral("Backup document verification cancelled");
        const auto count = output.read(buffer.data(), buffer.size());
        if (count < 0)
            return output.errorString();
        if (!count)
            break;
        if (count > remaining)
            return QStringLiteral("Written backup document has unexpected trailing data");
        remaining -= count;
        check.addData(QByteArrayView(buffer.constData(), count));
    }
    if (remaining || check.result() != hash.result())
        return QStringLiteral("Written backup document does not match the verified local archive");
    return {};
}

} // namespace AnyKeep
