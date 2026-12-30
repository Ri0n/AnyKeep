#include "desktop/printservice.h"

#include <QFile>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QTextDocument>
#include <QtTest>

using namespace AnyKeep;

class PrintServiceTest : public QObject {
    Q_OBJECT
private slots:
    void writesCompleteMultipagePdf()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QTextDocument document;
        document.setMarkdown(QStringLiteral("# Test note\n\n") + QStringLiteral("A paragraph for printing.\n\n").repeated(200));
        const auto path = directory.filePath(QStringLiteral("note.pdf"));
        QString error;
        QVERIFY2(writePrintPdf(document, path, &error), qPrintable(error));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray pdf = file.readAll();
        QVERIFY(pdf.startsWith("%PDF-"));
        QVERIFY(pdf.trimmed().endsWith("%%EOF"));
        const QRegularExpression countPattern(QStringLiteral("/Count\\s+(\\d+)"));
        const auto match = countPattern.match(QString::fromLatin1(pdf));
        QVERIFY(match.hasMatch());
        QVERIFY(match.captured(1).toInt() > 1);
    }

    void reportsUnwritableDestination()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QTextDocument document;
        document.setPlainText(QStringLiteral("A note"));
        QString error;
        QVERIFY(!writePrintPdf(document, directory.filePath(QStringLiteral("missing/note.pdf")), &error));
        QVERIFY(!error.isEmpty());
    }
};

QTEST_MAIN(PrintServiceTest)
#include "printservice_test.moc"
