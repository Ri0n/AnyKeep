#pragma once

#include "anykeep_export.h"

#include <QObject>

class QTextDocument;
class QWindow;

namespace AnyKeep {

// The rendering and the OS printing UI are separate. No PrintSupport or
// Qt Widgets, and no private Qt APIs are needed on any of the platforms.
enum class PrintResult { Completed, Cancelled, Unavailable, Failed };

struct PrintOutcome {
    PrintResult result;
    QString error;
};

// Exposed for the focused renderer test, not installed as a public API.
ANYKEEP_EXPORT bool writePrintPdf(QTextDocument &document, const QString &path, QString *error);

class PrintService final : public QObject {
    Q_OBJECT
public:
    explicit PrintService(QObject *parent = nullptr);
    bool print(QTextDocument &document, QWindow *parentWindow);

signals:
    void failed(const QString &error);

private:
    bool offerPdfFallback(const QString &path, QWindow *parentWindow);
};

// Implemented only on the corresponding platform.
#if defined(Q_OS_WIN)
PrintOutcome printNativeDocument(QTextDocument &document, QWindow *parent);
#elif defined(Q_OS_MACOS)
PrintOutcome printNativePdf(const QString &path);
#endif

} // namespace AnyKeep
