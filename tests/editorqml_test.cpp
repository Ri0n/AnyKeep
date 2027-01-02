#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFont>
#include <QImage>
#include <QInputMethodEvent>
#include <QJSValue>
#include <QMimeData>
#include <QMimeDatabase>
#include <QMimeType>
#include <QPalette>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickView>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QUrl>
#include <QtTest>

#include <algorithm>
#include <cstring>
#include <memory>

#include "desktopeditorplatformbackend.h"
#include "desktopnoteeditorhost.h"
#include "draftmanager.h"
#include "localmediaimageprovider.h"
#include "localmediastore.h"
#include "mediasource.h"
#include "mediasyncservice.h"
#include "noteblockmodel.h"
#include "noteeditor.h"
#include "notehighlighter.h"
#include "notestorage.h"
#include "notetransfercontroller.h"
#include "secureenvelope.h"
#include "spellcheckprovider.h"
#include "textdroputils.h"
#include "themediconimageprovider.h"
#include "videothumbnailgenerator.h"

#include "editortestsupport.h"
#include "quicktestsupport.h"

using namespace AnyKeep;
using namespace AnyKeep::TestSupport;

namespace {

class FavoriteEditorStorage final : public NoteStorage {
public:
    using NoteStorage::NoteStorage;

    bool                init() override { return true; }
    const QString       systemName() const override { return QStringLiteral("favorite-editor-test"); }
    const QString       name() const override { return QStringLiteral("Favorite editor test"); }
    QIcon               storageIcon() const override { return {}; }
    QIcon               noteIcon() const override { return {}; }
    bool                isAccessible() const override { return true; }
    QList<Note::Format> availableFormats() const override { return { Note::Markdown, Note::PlainText }; }
    bool                supportsFavorite() const override { return true; }
    bool                supportsMedia() const override { return true; }
    QList<Note>         noteList(int = 0) override { return {}; }
    Note                note(const QString &) override { return {}; }
    Note                createNote() override { return Note(new NoteData(this)); }
    bool                saveNote(const Note &) override { return true; }
    void                removeNote(const QString &) override {}
};

class RejectAllEditorSpellCheckProvider final : public SpellCheckProvider {
public:
    QString     id() const override { return QStringLiteral("editor-qml-test"); }
    QString     displayName() const override { return QStringLiteral("Editor QML Test"); }
    bool        isValid() const override { return true; }
    bool        isCorrect(const QString &) const override { return false; }
    QStringList suggestions(const QString &) const override { return {}; }
    void        addToDictionary(const QString &) override {}

protected:
    void onDisabled(DisableMode) override {}
};

QList<QQuickItem *> textEditors(QQuickItem *root)
{
    QList<QQuickItem *> result;
    if (!root)
        return result;
    if (root->objectName() == QLatin1String("noteBlockTextArea"))
        result.append(root);
    for (QQuickItem *child : root->childItems())
        result.append(textEditors(child));
    return result;
}

QQuickItem *textEditorForBlock(QQuickItem *root, int blockIndex)
{
    for (QQuickItem *editor : textEditors(root))
        if (editor->property("blockIndex").toInt() == blockIndex && editor->property("tableCellIndex").toInt() < 0
            && editor->property("listItemIndex").toInt() < 0) {
            return editor;
        }
    return nullptr;
}

// Alternates headings and paragraphs so that every section boundary is a
// real inter-block gap in a document much taller than the viewport.
QString longSectionedMarkdown()
{
    QStringList sections;
    for (int section = 1; section <= 40; ++section)
        sections << QStringLiteral("## Section %1\n\nParagraph %1").arg(section);
    return sections.join(QStringLiteral("\n\n"));
}

// Scrolls a freshly opened long note well below its title and returns a
// paragraph editor whose top lies in the upper middle of the viewport.
QQuickItem *scrollToMiddleParagraph(const NoteBlockModel *model, QQuickItem *root, QQuickItem *blockEditor)
{
    const qreal scrollRange = blockEditor->property("contentHeight").toReal() - blockEditor->height();
    if (scrollRange <= blockEditor->height())
        return nullptr;
    blockEditor->setProperty("contentY", scrollRange * 0.6);
    QQuickItem *paragraph = nullptr;
    const bool  found     = QTest::qWaitFor([&]() {
        for (int row = 2; row + 1 < model->rowCount(); row += 2) {
            QQuickItem *candidate = textEditorForBlock(root, row);
            if (!candidate || !candidate->isVisible())
                continue;
            const qreal top = candidate->mapToItem(blockEditor, QPointF()).y();
            if (top > blockEditor->height() / 3 && top < blockEditor->height() / 2) {
                paragraph = candidate;
                return true;
            }
        }
        return false;
    });
    return found ? paragraph : nullptr;
}

QQuickItem *listItemRow(QQuickItem *root, int block, int item)
{
    return quickItemByName(root, QStringLiteral("listRow-%1-%2").arg(block).arg(item));
}

QQuickItem *listItemEditor(QQuickItem *root, int block, int item)
{
    auto *row = listItemRow(root, block, item);
    return row ? qobject_cast<QQuickItem *>(row->property("listEditor").value<QObject *>()) : nullptr;
}

qreal bottomContentY(QQuickItem *view)
{
    return view->property("originY").toReal() + view->property("contentHeight").toReal()
        + view->property("bottomMargin").toReal() - view->height();
}

class MemoryMediaSource final : public MediaSource {
public:
    explicit MemoryMediaSource(QByteArray bytes) : bytes_(std::move(bytes)) {}

    bool open(QString *error) override
    {
        if (error)
            error->clear();
        return true;
    }
    void   close() override {}
    qint64 size() const override { return bytes_.size(); }
    qint64 read(qint64 offset, char *data, qint64 maxSize, QString *error) override
    {
        if (offset < 0 || maxSize < 0 || offset > bytes_.size() || (!data && maxSize)) {
            if (error)
                *error = QStringLiteral("Invalid cached read");
            return -1;
        }
        const qint64 count = qMin<qint64>(maxSize, bytes_.size() - offset);
        if (count > 0)
            std::memcpy(data, bytes_.constData() + offset, count);
        return count;
    }

private:
    QByteArray bytes_;
};

// A synthetic remote image whose complete decrypted content is available from
// a registered media-store cache factory. Tests can publish MediaSyncService
// completion separately to exercise the Copy visibility gate.
class CachedImageFixture {
public:
    explicit CachedImageFixture(const QColor &color = Qt::blue)
    {
        QImage image(120, 60, QImage::Format_RGB32);
        image.fill(color);
        QBuffer buffer(&bytes);
        if (buffer.open(QIODevice::WriteOnly))
            image.save(&buffer, "PNG");
        reference.id           = QUuid::createUuid();
        reference.originalName = QStringLiteral("cached.png");
        reference.portableName = QStringLiteral("cached.png");
        reference.mediaType    = QStringLiteral("image/png");
        reference.size         = bytes.size();
        reference.checksum     = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        reference.remoteData.insert(QStringLiteral("test.cache"), true);
        LocalMediaStore::registerCachedMediaFactory(
            QStringLiteral("test.cache.") + reference.id.toString(QUuid::WithoutBraces), &owner,
            [id = reference.id, payload = bytes](const MediaReference &candidate) -> std::unique_ptr<MediaSource> {
                if (candidate.id != id)
                    return {};
                return std::make_unique<MemoryMediaSource>(payload);
            });
    }

    void markComplete() const
    {
        MediaSyncSnapshot snapshot;
        snapshot.totalBytes    = reference.size;
        snapshot.verifiedBytes = reference.size;
        snapshot.state         = MediaSyncSnapshot::Complete;
        MediaSyncService::instance()->publish(reference, snapshot);
    }

    QByteArray     bytes;
    MediaReference reference;
    QObject        owner;
};

QList<QQuickItem *> tableCellEditors(QQuickItem *root, int blockIndex)
{
    QList<QQuickItem *> result;
    for (QQuickItem *editor : textEditors(root))
        if (editor->property("blockIndex").toInt() == blockIndex && editor->property("tableCellIndex").toInt() >= 0) {
            result.append(editor);
        }
    std::sort(result.begin(), result.end(), [](QQuickItem *left, QQuickItem *right) {
        return left->property("tableCellIndex").toInt() < right->property("tableCellIndex").toInt();
    });
    return result;
}

} // namespace

// Records every scroll position of the editor view, including intermediate
// ones that a later event-loop turn corrects again.
class ContentYRecorder final : public QObject {
    Q_OBJECT
public:
    explicit ContentYRecorder(QQuickItem *view) : view_(view)
    {
        connect(view, SIGNAL(contentYChanged()), this, SLOT(record()));
    }

    QList<qreal> values;

    bool within(qreal initialY, qreal maximumScroll) const
    {
        return std::ranges::all_of(values, [=](qreal y) { return qAbs(y - initialY) < maximumScroll; });
    }

    QString trace() const
    {
        QStringList positions;
        for (const qreal value : values)
            positions << QString::number(value);
        return positions.join(QLatin1Char(' '));
    }

private slots:
    void record() { values << view_->property("contentY").toReal(); }

private:
    QQuickItem *view_;
};

class EditorQmlTest : public QObject {
    Q_OBJECT

private slots:
    void loadsSharedQmlShell()
    {
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(plainNote(), drafts);
        DesktopNoteEditorHost host(&editor);

        auto *quick = host.quickView();
        QVERIFY(quick);
        QCOMPARE(quick->status(), QQuickView::Ready);
        QVERIFY(quick->rootObject());
        QVariant viewState;
        QVERIFY(
            QMetaObject::invokeMethod(quick->rootObject(), "captureEditorState", Q_RETURN_ARG(QVariant, viewState)));
        QVERIFY(viewState.canConvert<QVariantMap>());
        QCOMPARE(host.model(), editor.model());
    }

    void dictationKeepsTrailingParagraphAndCapturedCursor()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("alpha"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();
        auto *view = host.quickView();
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(view->rootObject(), 1)));
        auto *pane = ancestorWithProperty(body, "microphoneHoldToRecord");
        QVERIFY(pane);
        body->forceActiveFocus();
        QTRY_VERIFY(body->hasActiveFocus());
        body->setProperty("cursorPosition", 5);
        QInputMethodEvent input;
        input.setCommitString(QStringLiteral("x"));
        QCoreApplication::sendEvent(body, &input);
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_COMPARE(body->property("cursorPosition").toInt(), 7);
        QVERIFY(body->property("sourceTextPending").toBool());
        QVERIFY(QMetaObject::invokeMethod(pane, "captureSpeechInsertionTarget"));
        body->setProperty("cursorPosition", 0);
        QVariant inserted;
        QVERIFY(QMetaObject::invokeMethod(pane, "insertRecognizedText", Q_RETURN_ARG(QVariant, inserted),
                                          Q_ARG(QVariant, QVariant(QStringLiteral("second")))));
        QVERIFY(inserted.toBool());
        QVariant plain;
        QVERIFY(QMetaObject::invokeMethod(body, "currentPlainText", Q_RETURN_ARG(QVariant, plain)));
        QCOMPARE(plain.toString().replace(QChar::ParagraphSeparator, QLatin1Char('\n')), QStringLiteral("alphax\nsecond"));
        QCOMPARE(body->property("cursorPosition").toInt(), 13);
        QVERIFY(editor.model()->contents().contains(QStringLiteral("alphax\n\nsecond")));
    }

    void touchTextFocusTransfersDirectly()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Paragraph\n\n## Heading\n\n- List item"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 580);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto       *root      = view.rootObject();
        QQuickItem *paragraph = nullptr;
        QQuickItem *heading   = nullptr;
        QQuickItem *item      = nullptr;
        QTRY_VERIFY((paragraph = textEditorForBlock(root, 1)));
        QTRY_VERIFY((heading = textEditorForBlock(root, 2)));
        QTRY_VERIFY((item = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 0)));
        auto      *device = QTest::createTouchDevice();
        const auto tap    = [&view, device](QQuickItem *target) {
            const QPoint point = target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint();
            QTest::touchEvent(&view, device).press(0, point);
            QTest::touchEvent(&view, device).release(0, point);
        };

        // The mobile pointer handler, not TextEdit's FocusIn event, owns the
        // software panel. Every handoff must go straight to the next editor.
        tap(paragraph);
        QTRY_COMPARE(view.activeFocusItem(), paragraph);
        QSignalSpy focusChanges(&view, &QWindow::focusObjectChanged);
        for (auto *target : { heading, item, paragraph }) {
            QVERIFY(!target->property("activeFocusOnPress").toBool());
            focusChanges.clear();
            tap(target);
            QTRY_COMPARE(view.activeFocusItem(), target);
            QCOMPARE(focusChanges.count(), 1);
            QCOMPARE(focusChanges.first().first().value<QObject *>(), static_cast<QObject *>(target));
            QInputMethodQueryEvent query(Qt::ImEnabled);
            QCoreApplication::sendEvent(target, &query);
            QVERIFY(query.value(Qt::ImEnabled).toBool());
        }

        // Tapping the same field again must not churn the input target.
        focusChanges.clear();
        tap(paragraph);
        QCOMPARE(view.activeFocusItem(), paragraph);
        QCOMPARE(focusChanges.count(), 0);
    }

    void touchSelectionExtendsAcrossMediaAndListItems()
    {
        FavoriteEditorStorage storage;
        Note                  note(new NoteData(&storage));
        note.setTitle(QStringLiteral("Touch selection"));
        QTemporaryDir assets;
        QVERIFY(assets.isValid());
        QImage image(16, 16, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        const auto imagePath = assets.filePath(QStringLiteral("selection.png"));
        QVERIFY(image.save(imagePath));
        note.setText(QStringLiteral("alpha bravo charlie\n\n"
                                    "![Picture](%1)\n\n"
                                    "- first item\n  - nested item\n- last item\n\n"
                                    "unrelated paragraph")
                         .arg(QUrl::fromLocalFile(imagePath).toString()),
                     Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(450, 800);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto       *root      = view.rootObject();
        QQuickItem *paragraph = nullptr;
        QTRY_VERIFY(
            (paragraph = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "blockIndex", 1)));
        QQuickItem *nested = nullptr;
        QTRY_VERIFY(
            (nested = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1)));

        QRectF rect;
        QVERIFY(QMetaObject::invokeMethod(paragraph, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, 8)));
        const QPoint press  = paragraph->mapToScene(rect.center()).toPoint();
        auto        *device = QTest::createTouchDevice();
        QTest::touchEvent(&view, device).press(0, press);
        QTRY_VERIFY(root->property("touchSelectionActive").toBool());
        QTest::touchEvent(&view, device).release(0, press);
        QTRY_COMPARE(paragraph->property("selectedText").toString(), QStringLiteral("bravo"));

        // Repeated touch selection in the same delegate must recreate both
        // document-selection handles, not just a local TextArea selection.
        QVERIFY(QMetaObject::invokeMethod(paragraph, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, 2)));
        const QPoint nearby = paragraph->mapToScene(rect.center()).toPoint();
        QTest::touchEvent(&view, device).press(0, nearby);
        QTest::touchEvent(&view, device).release(0, nearby);
        QTRY_VERIFY(!root->property("touchSelectionActive").toBool());
        QTRY_VERIFY(!quickVisibleItemByName(root, QStringLiteral("selectionStartHandle")));
        QTest::touchEvent(&view, device).press(0, nearby);
        QTRY_VERIFY(root->property("touchSelectionActive").toBool());
        QTest::touchEvent(&view, device).release(0, nearby);
        QTRY_COMPARE(paragraph->property("selectedText").toString(), QStringLiteral("alpha"));
        QTRY_VERIFY(quickVisibleItemByName(root, QStringLiteral("selectionStartHandle")));
        QTRY_VERIFY(quickVisibleItemByName(root, QStringLiteral("selectionEndHandle")));

        QVERIFY(QMetaObject::invokeMethod(root, "selectCurrentLine"));
        QTRY_COMPARE(paragraph->property("selectedText").toString(), QStringLiteral("alpha bravo charlie"));
        QVERIFY(QMetaObject::invokeMethod(root, "selectCurrentBlock"));
        QTRY_VERIFY(root->property("touchSelectionActive").toBool());
        QTRY_COMPARE(paragraph->property("selectedText").toString(), QStringLiteral("alpha bravo charlie"));
        QVERIFY(QMetaObject::invokeMethod(root, "clearDocumentSelection"));
        QTest::touchEvent(&view, device).press(0, press);
        QTRY_VERIFY(root->property("touchSelectionActive").toBool());
        QTest::touchEvent(&view, device).release(0, press);
        QTRY_COMPARE(paragraph->property("selectedText").toString(), QStringLiteral("bravo"));

        auto *handle = quickVisibleItemByName(root, QStringLiteral("selectionEndHandle"));
        QVERIFY(handle);
        QVERIFY(QMetaObject::invokeMethod(nested, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, 6)));
        const QPoint from   = handle->mapToScene(QPointF(handle->width() / 2, 14)).toPoint();
        const QPoint target = nested->mapToScene(rect.center() + QPointF(0, 8)).toPoint();
        QVERIFY(target.y() < view.height() - 24);
        const auto                  before = editor.model()->contents();
        const QPersistentModelIndex stable(editor.model()->index(4));
        const auto                  drag = [&](const QPoint &start, const QPoint &end) {
            QTest::touchEvent(&view, device).press(0, start);
            for (int step = 1; step <= 8; ++step)
                QTest::touchEvent(&view, device).move(0, start + (end - start) * step / 8);
            QTest::touchEvent(&view, device).release(0, end);
        };
        drag(from, target);
        QTRY_VERIFY(root->property("selectionSpansEditors").toBool());
        QTRY_VERIFY(quickVisibleItemByName(root, QStringLiteral("blockRangeReorderHandle")));
        QVERIFY(!root->property("touchSelectionCanCut").toBool());
        QCOMPARE(paragraph->property("selectedText").toString(), QStringLiteral("bravo charlie"));
        QCOMPARE(nested->property("selectedText").toString(), QStringLiteral("nested"));
        QCOMPARE(editor.model()->contents(), before);
        QInputMethodEvent ime;
        ime.setCommitString(QStringLiteral("accidental replacement"));
        QCoreApplication::sendEvent(&view, &ime);
        QCOMPARE(editor.model()->contents(), before);
        QVERIFY(root->property("touchSelectionActive").toBool());
        QVERIFY(QMetaObject::invokeMethod(root, "copyDocumentSelection"));
        const auto *clipboard = QGuiApplication::clipboard()->mimeData();
        QVERIFY(clipboard->text().contains(QStringLiteral("bravo charlie")));
        QVERIFY(clipboard->text().contains(QStringLiteral("nested")));
        QVERIFY(!clipboard->text().contains(QStringLiteral("last item")));
        QVERIFY(clipboard->data(QStringLiteral("text/markdown")).contains("![Picture]"));
        QVariant selectedRanges;
        QVERIFY(QMetaObject::invokeMethod(root, "structuredSelectionRanges", Q_RETURN_ARG(QVariant, selectedRanges),
                                          Q_ARG(QVariant, false)));
        const auto ranges = selectedRanges.toList();
        QVERIFY(std::any_of(ranges.begin(), ranges.end(), [](const QVariant &value) {
            return value.toMap().value(QStringLiteral("structural")).toBool();
        }));

        editor.model()->setBlockText(4, QStringLiteral("unrelated edit"));
        QVERIFY(root->property("touchSelectionActive").toBool());
        QVERIFY(stable.isValid());
        const auto unformatted = editor.model()->contents();
        QVariant   formatted;
        QVERIFY(QMetaObject::invokeMethod(root, "applyInlineFormattingStyle", Q_RETURN_ARG(QVariant, formatted),
                                          Q_ARG(QVariant, QStringLiteral("bold")), Q_ARG(QVariant, QVariant())));
        QVERIFY(formatted.toBool());
        QVERIFY(editor.model()->contents().contains(QStringLiteral("alpha **bravo charlie**")));
        QVERIFY(editor.model()->contents().contains(QStringLiteral("**nested** item")));
        QVERIFY(editor.model()->contents().contains(QStringLiteral("unrelated edit")));
        QVERIFY(root->property("touchSelectionActive").toBool());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->contents(), unformatted);
        QTRY_VERIFY(root->property("touchSelectionActive").toBool());

        // Pull the same end back into the first editor. Neither the image
        // nor anything in the list remains in the selection.
        QTRY_VERIFY(
            (paragraph = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "blockIndex", 1)));
        QTRY_VERIFY(
            (nested = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1)));
        handle = quickVisibleItemByName(root, QStringLiteral("selectionEndHandle"));
        QVERIFY(handle);
        QVERIFY(
            QMetaObject::invokeMethod(paragraph, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, 11)));
        drag(handle->mapToScene(QPointF(handle->width() / 2, 14)).toPoint(),
             paragraph->mapToScene(rect.center() + QPointF(0, 8)).toPoint());
        QTRY_VERIFY(!root->property("selectionSpansEditors").toBool());
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("blockRangeReorderHandle")));
        QVERIFY(root->property("touchSelectionCanCut").toBool());
        QCOMPARE(paragraph->property("selectedText").toString(), QStringLiteral("bravo"));
        QCOMPARE(nested->property("selectedText").toString(), QString());
    }

    void touchBlockHandleFollowsFocus_data()
    {
        QTest::addColumn<bool>("rightToLeft");
        QTest::newRow("ltr") << false;
        QTest::newRow("rtl") << true;
    }

    void touchBlockHandleFollowsFocus()
    {
        QFETCH(bool, rightToLeft);
        const auto direction        = QGuiApplication::layoutDirection();
        const auto restoreDirection = qScopeGuard([direction] { QGuiApplication::setLayoutDirection(direction); });
        QGuiApplication::setLayoutDirection(rightToLeft ? Qt::RightToLeft : Qt::LeftToRight);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Tap here\n\n## Heading\n\n- Parent\n    - Child"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(4, QStringLiteral("qrc:/svg/anykeep"), QStringLiteral("Picture"),
                                    QStringLiteral("image/*"));
        editor.model()->setMediaDisplayWidth(4, 80);
        editor.model()->insertAttachment(5, QStringLiteral("anykeep-media:/missing/file"), QStringLiteral("File"),
                                         QStringLiteral("application/pdf"), 0);
        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 580);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto      *root   = view.rootObject();
        auto      *device = QTest::createTouchDevice();
        const auto tap    = [&view, device](QQuickItem *item) {
            const QPoint point = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
            QTest::touchEvent(&view, device).press(0, point);
            QTest::touchEvent(&view, device).release(0, point);
        };
        QQuickItem *paragraph = nullptr;
        QQuickItem *heading   = nullptr;
        QTRY_VERIFY((paragraph = textEditorForBlock(root, 1)));
        QTRY_VERIFY((heading = textEditorForBlock(root, 2)));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-1")));
        tap(paragraph);
        QTRY_VERIFY(paragraph->hasActiveFocus());
        QQuickItem *handle = nullptr;
        QTRY_VERIFY((handle = quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-1"))));
        const QRectF gutter = handle->mapRectToItem(root, QRectF(0, 0, handle->width(), handle->height()));
        const QRectF text   = paragraph->mapRectToItem(root, QRectF(0, 0, paragraph->width(), paragraph->height()));
        QVERIFY(rightToLeft ? gutter.left() >= text.right() : gutter.right() <= text.left());

        QTest::keyClick(&view, Qt::Key_Down);
        QTRY_VERIFY(heading->hasActiveFocus());
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-1")));
        QVERIFY(quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-2")));

        QQuickItem *nested = nullptr;
        QTRY_VERIFY(
            (nested = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1)));
        tap(nested);
        QTRY_VERIFY(nested->hasActiveFocus());
        QTRY_VERIFY(quickVisibleItemByName(root, QStringLiteral("listLevelReorderHandle-3-1-1")));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-3")));

        QQuickItem *media = nullptr;
        QTRY_VERIFY((media = quickVisibleItemByName(root, QStringLiteral("mediaVisualHitLayer-4"))));
        tap(media);
        auto *menu = media->parentItem()->findChild<QObject *>(QStringLiteral("mediaContextMenu-4"));
        QVERIFY(menu);
        QVERIFY(!menu->property("visible").toBool());
        QTRY_COMPARE(root->property("selectedMediaIndex").toInt(), 4);
        QTRY_VERIFY(quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-4")));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("listLevelReorderHandle-3-1-1")));

        QQuickItem *attachment = nullptr;
        QTRY_VERIFY((attachment = quickVisibleItemByName(root, QStringLiteral("attachmentBlockEditor-5"))));
        tap(attachment);
        QTRY_COMPARE(root->property("selectedAttachmentIndex").toInt(), 5);
        QTRY_VERIFY(quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-5")));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-4")));

        tap(media);
        QTRY_VERIFY((handle = quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-4"))));
        const QPoint from = handle->mapToScene(QPointF(handle->width() / 2, handle->height() / 2)).toPoint();
        const QPoint to(from.x(), paragraph->mapToScene(QPointF(0, handle->height() / 2)).toPoint().y());
        QTest::touchEvent(&view, device).press(0, from);
        QTRY_VERIFY_WITH_TIMEOUT(handle->property("dragging").toBool(), 2500);
        for (int step = 1; step <= 8; ++step)
            QTest::touchEvent(&view, device).move(0, from + (to - from) * step / 8);
        QTest::touchEvent(&view, device).release(0, to);
        QTRY_COMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Media));
    }

    void touchChecklistGripDistinguishesScrollHoldAndTap()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        QStringList items;
        for (int index = 0; index < 24; ++index)
            items.append(QStringLiteral("- [ ] Item %1").arg(index));
        note.setText(items.join(QLatin1Char('\n')), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(360, 500);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *root = view.rootObject();
        auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
        QVERIFY(controller);
        const QString handleName = QStringLiteral("listReorderHandle-1-3");
        QQuickItem *handle = nullptr;
        QTRY_VERIFY((handle = quickVisibleItemByName(root, handleName)));
        const auto center = [](QQuickItem *item) {
            return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
        };
        const QPoint start = center(handle);
        QVERIFY(start.y() > 100 && start.y() < view.height());
        const auto initialY = root->property("contentY").toReal();
        const auto before = editor.model()->contents();
        auto *device = QTest::createTouchDevice();
        QTest::touchEvent(&view, device).press(0, start);
        for (int step = 1; step <= 8; ++step) {
            QTest::touchEvent(&view, device).move(0, start - QPoint(0, step * 12));
            QVERIFY(!controller->property("dragging").toBool());
            QTest::qWait(15);
        }
        QTest::touchEvent(&view, device).release(0, start - QPoint(0, 96));
        QTRY_VERIFY(root->property("contentY").toReal() > initialY + 20);
        QTRY_VERIFY_WITH_TIMEOUT(!root->property("moving").toBool(), 5000);
        QCOMPARE(editor.model()->contents(), before);

        root->setProperty("contentY", initialY);
        QTRY_VERIFY((handle = quickVisibleItemByName(root, handleName)));
        const QPoint hold = center(handle);
        QTest::touchEvent(&view, device).press(0, hold);
        QTRY_VERIFY_WITH_TIMEOUT(controller->property("dragging").toBool(), 2500);
        QVERIFY(!root->property("interactive").toBool());
        QTest::touchEvent(&view, device).release(0, hold);
        QTRY_VERIFY(!controller->property("dragging").toBool());
        QTRY_VERIFY(root->property("interactive").toBool());
        QCOMPARE(editor.model()->contents(), before);

        QTRY_VERIFY((handle = quickVisibleItemByName(root, handleName)));
        const QPoint tap = center(handle);
        QTest::touchEvent(&view, device).press(0, tap);
        QTest::touchEvent(&view, device).release(0, tap);
        QTRY_VERIFY(editor.model()->index(1).data(NoteBlockModel::CheckedRole).toList().at(3).toBool());
        QVERIFY(!controller->property("dragging").toBool());
    }

    void touchStructuralBlockHandleSpansTallTextBlock()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("This paragraph is deliberately long so that the block becomes much taller "
                                    "than the touch handle used to be. It should wrap across many lines in a narrow "
                                    "editor viewport and still use the same full-block structural reorder handle "
                                    "geometry as the desktop editor. Additional words keep the block tall enough "
                                    "to catch a fixed-size touch handle regression."),
                     Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(320, 640);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto       *root      = view.rootObject();
        QQuickItem *paragraph = nullptr;
        QTRY_VERIFY((paragraph = textEditorForBlock(root, 1)));
        auto        *device = QTest::createTouchDevice();
        const QPoint point  = paragraph->mapToScene(QPointF(paragraph->width() / 2, paragraph->height() / 2)).toPoint();
        QTest::touchEvent(&view, device).press(0, point);
        QTest::touchEvent(&view, device).release(0, point);
        QTRY_VERIFY(paragraph->hasActiveFocus());

        const int   blockIndex = paragraph->property("blockIndex").toInt();
        QQuickItem *handle     = nullptr;
        QTRY_VERIFY((handle = quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-%1").arg(blockIndex))));
        auto *block = ancestorWithProperty(paragraph, "reorderSourceActive");
        QVERIFY(block);
        QVERIFY(block->height() > 44);
        QCOMPARE(handle->height(), block->height());
        QCOMPARE(handle->mapToItem(block, QPointF(0, 0)).y(), 0.0);
    }

    void blockRangeHandleMovesSelectedBlocks_data()
    {
        QTest::addColumn<bool>("touchMode");
        QTest::newRow("desktop") << false;
        QTest::newRow("touch") << true;
    }

    void blockRangeHandleMovesSelectedBlocks()
    {
        QFETCH(bool, touchMode);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("## Moving\n\n- [x] Parent\n    - Child\n\n## Stay\n\n## Target"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 500);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), touchMode } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto       *root   = view.rootObject();
        QQuickItem *first  = nullptr;
        QQuickItem *last   = nullptr;
        QQuickItem *target = nullptr;
        QTRY_VERIFY((first = textEditorForBlock(root, 1)));
        QTRY_VERIFY((last = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1)));
        QTRY_VERIFY((target = textEditorForBlock(root, 4)));
        const QPointer<QQuickItem> targetIdentity(target);
        const auto                 before    = editor.model()->contents();
        const auto                 listItems = editor.model()->index(2).data(NoteBlockModel::ItemsRole);
        QVERIFY(QMetaObject::invokeMethod(
            root, "applyDocumentSelection", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(first))),
            Q_ARG(QVariant, 1), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(last))), Q_ARG(QVariant, 2),
            Q_ARG(QVariant, false)));
        QQuickItem *handle = nullptr;
        QTRY_VERIFY((handle = quickVisibleItemByName(root, QStringLiteral("blockRangeReorderHandle"))));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("blockReorderHandle-1")));
        const auto *firstBlock = ancestorWithProperty(first, "reorderSourceActive");
        const auto *lastBlock  = ancestorWithProperty(last, "reorderSourceActive");
        QVERIFY(firstBlock);
        QVERIFY(lastBlock);
        const auto rangeTop = firstBlock->mapToItem(root, QPointF()).y();
        const auto rangeEnd = lastBlock->mapToItem(root, QPointF(0, lastBlock->height())).y();
        QCOMPARE(handle->y(), rangeTop);
        QCOMPARE(handle->y() + handle->height(), rangeEnd);

        // The same handle clips to the viewport with its lower end offscreen.
        const auto windowSize = view.size();
        view.resize(windowSize.width(), qRound(rangeEnd) - 8);
        QTRY_COMPARE(handle->y() + handle->height(), root->height());
        view.resize(windowSize);
        QTRY_COMPARE(handle->y() + handle->height(), rangeEnd);

        const QPoint from = handle->mapToScene(QPointF(handle->width() / 2, handle->height() - 6)).toPoint();
        const QPoint to(from.x(), target->mapToScene(QPointF(0, target->height() + 16)).toPoint().y());
        QSignalSpy   moved(editor.model(), &NoteBlockModel::rowsMoved);
        QSignalSpy   reset(editor.model(), &NoteBlockModel::modelReset);
        auto        *device = touchMode ? QTest::createTouchDevice() : nullptr;
        const auto   drag   = [&view, device, from, handle](const QPoint &end) {
            if (device) {
                QTest::touchEvent(&view, device).press(0, from);
                QTRY_VERIFY_WITH_TIMEOUT(handle->property("dragging").toBool(), 2500);
                for (int step = 1; step <= 8; ++step)
                    QTest::touchEvent(&view, device).move(0, from + (end - from) * step / 8);
                QTest::touchEvent(&view, device).release(0, end);
            } else {
                QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, from);
                for (int step = 1; step <= 8; ++step)
                    QTest::mouseMove(&view, from + (end - from) * step / 8);
                QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, end);
            }
        };
        drag(QPoint(-64, to.y()));
        QCOMPARE(moved.count(), 0);
        QCOMPARE(editor.model()->contents(), before);
        QVERIFY(quickVisibleItemByName(root, QStringLiteral("blockRangeReorderHandle")));
        drag(to);
        QTRY_COMPARE(moved.count(), 1);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(editor.model()->blockTextAt(1), QStringLiteral("Stay"));
        QCOMPARE(editor.model()->blockTextAt(2), QStringLiteral("Target"));
        QCOMPARE(editor.model()->blockTextAt(3), QStringLiteral("Moving"));
        QCOMPARE(editor.model()->index(4).data(NoteBlockModel::ItemsRole), listItems);
        QVERIFY(targetIdentity);
        QCOMPARE(textEditorForBlock(root, 2), targetIdentity.data());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->contents(), before);
    }

    void listSelectionHandleMovesOnlySelectedItems_data()
    {
        QTest::addColumn<bool>("touchMode");
        QTest::addColumn<bool>("crossList");
        QTest::addColumn<bool>("reindent");
        QTest::newRow("desktop") << false << false << false;
        QTest::newRow("touch") << true << false << false;
        QTest::newRow("desktop-cross-list") << false << true << false;
        QTest::newRow("desktop-reindent") << false << false << true;
    }

    void listSelectionHandleMovesOnlySelectedItems()
    {
        QFETCH(bool, touchMode);
        QFETCH(bool, crossList);
        QFETCH(bool, reindent);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("List selection"));
        auto text = QStringLiteral("- [ ] Stay before\n- [ ] Move parent\n    - [x] Move child\n"
                                   "        - [x] Keep grandchild\n    - [ ] Keep sibling\n- [ ] Stay after");
        if (crossList)
            text += QStringLiteral("\n\n## Separator\n\n- [ ] Resident first\n- [x] Resident last");
        note.setText(text, Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 640);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), touchMode } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto      *root       = view.rootObject();
        const auto itemEditor = [root](int item, int block = 1) -> QQuickItem * {
            const auto *row = quickItemByName(root, QStringLiteral("listRow-%1-%2").arg(block).arg(item));
            return row ? qobject_cast<QQuickItem *>(row->property("listEditor").value<QObject *>()) : nullptr;
        };
        QQuickItem *parent = nullptr;
        QQuickItem *child  = nullptr;
        QTRY_VERIFY((parent = itemEditor(1)));
        QTRY_VERIFY((child = itemEditor(2)));
        const QPointer<QQuickItem> grandchild(itemEditor(3));
        const QPointer<QQuickItem> tail(itemEditor(5));
        const QPointer<QQuickItem> target(crossList ? itemEditor(1, 3) : tail.data());
        QVERIFY(grandchild);
        QVERIFY(tail);
        QVERIFY(target);
        const auto before      = editor.model()->contents();
        const auto beforeItems = editor.model()->index(1).data(NoteBlockModel::ItemsRole).toStringList();
        auto      *device      = touchMode ? QTest::createTouchDevice() : nullptr;
        const auto drag        = [&view, device, root](const QPoint &start, const QPoint &end, bool holdBeforeDrag = false) {
            if (device) {
                QTest::touchEvent(&view, device).press(0, start);
                if (holdBeforeDrag) {
                    auto *handle = quickVisibleItemByName(root, QStringLiteral("listItemRangeReorderHandle"));
                    QVERIFY(handle);
                    QTRY_VERIFY_WITH_TIMEOUT(handle->property("dragging").toBool(), 2500);
                }
                for (int step = 1; step <= 8; ++step)
                    QTest::touchEvent(&view, device).move(0, start + (end - start) * step / 8);
                QTest::touchEvent(&view, device).release(0, end);
            } else {
                QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, start);
                moveMouseAlong(&view, start, end, 8);
                QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, end);
            }
        };
        const auto selectRange = [root, parent, child] {
            return QMetaObject::invokeMethod(
                root, "applyDocumentSelection", Q_ARG(QVariant, QVariant::fromValue(parent)), Q_ARG(QVariant, 1),
                Q_ARG(QVariant, QVariant::fromValue(child)), Q_ARG(QVariant, 3), Q_ARG(QVariant, false));
        };
        if (touchMode) {
            QRectF rect;
            QVERIFY(
                QMetaObject::invokeMethod(parent, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, 2)));
            const QPoint press = parent->mapToScene(rect.center()).toPoint();
            QTest::touchEvent(&view, device).press(0, press);
            QTRY_VERIFY(root->property("touchSelectionActive").toBool());
            QTest::touchEvent(&view, device).release(0, press);
            auto *selectionEnd = quickVisibleItemByName(root, QStringLiteral("selectionEndHandle"));
            QVERIFY(selectionEnd);
            QVERIFY(QMetaObject::invokeMethod(child, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, 3)));
            drag(selectionEnd->mapToScene(QPointF(selectionEnd->width() / 2, 14)).toPoint(),
                 child->mapToScene(rect.center() + QPointF(0, 8)).toPoint());
        } else {
            QVERIFY(QMetaObject::invokeMethod(
                root, "applyDocumentSelection", Q_ARG(QVariant, QVariant::fromValue(parent)), Q_ARG(QVariant, 0),
                Q_ARG(QVariant, QVariant::fromValue(child)), Q_ARG(QVariant, 0), Q_ARG(QVariant, false)));
            auto *single = quickVisibleItemByName(root, QStringLiteral("listItemRangeReorderHandle"));
            QVERIFY(single);
            QVERIFY(single->y() + single->height() <= child->mapToItem(root, QPointF()).y());
            QVERIFY(selectRange());
        }
        QQuickItem *handle = nullptr;
        QTRY_VERIFY((handle = quickVisibleItemByName(root, QStringLiteral("listItemRangeReorderHandle"))));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("blockRangeReorderHandle")));
        auto *firstRow = quickItemByName(root, QStringLiteral("listRow-1-1"));
        auto *lastRow  = quickItemByName(root, QStringLiteral("listRow-1-2"));
        QVERIFY(firstRow);
        QVERIFY(lastRow);
        QCOMPARE(handle->y(), firstRow->mapToItem(root, QPointF()).y());
        QCOMPARE(
            handle->y() + handle->height(),
            lastRow->mapToItem(root, QPointF(0, lastRow->height() - lastRow->property("trailingSpace").toReal())).y());
        const auto rangeGripPoint = [touchMode](QQuickItem *grip) {
            return grip->mapToScene(QPointF(grip->width() / 2,
                                          touchMode ? grip->height() / 2 : grip->height() - 5)).toPoint();
        };
        const QPoint from = rangeGripPoint(handle);
        const int    indentStep = root->property("listIndent").toInt();
        if (reindent) {
            const auto indents
                = [&editor] { return editor.model()->index(1).data(NoteBlockModel::IndentsRole).toList(); };
            QSignalSpy changed(editor.model(), &NoteBlockModel::dataChanged);
            drag(from, from + QPoint(indentStep, 0));
            QTRY_COMPARE(indents(), (QVariantList { 0, 1, 2, 0, 0, 0 }));
            QCOMPARE(changed.count(), 1);
            const auto roles = changed.first().at(2).value<QList<int>>();
            QVERIFY(roles.contains(NoteBlockModel::IndentsRole));
            QVERIFY(!roles.contains(NoteBlockModel::ItemsRole));
            QCOMPARE(editor.model()->index(1).data(NoteBlockModel::ItemsRole).toStringList(), beforeItems);
            QCOMPARE(itemEditor(1), parent);
            QCOMPARE(itemEditor(2), child);
            QCOMPARE(itemEditor(3), grandchild.data());
            QCOMPARE(itemEditor(5), tail.data());
            QVERIFY(selectRange());
            QTRY_VERIFY((handle = quickVisibleItemByName(root, QStringLiteral("listItemRangeReorderHandle"))));
            const QPoint nestedFrom = handle->mapToScene(QPointF(handle->width() / 2, handle->height() - 5)).toPoint();
            QCOMPARE(nestedFrom.x(), from.x() + indentStep);
            drag(nestedFrom, nestedFrom - QPoint(indentStep, 0));
            QTRY_COMPARE(indents(), (QVariantList { 0, 0, 1, 0, 0, 0 }));
            QCOMPARE(editor.model()->index(1).data(NoteBlockModel::ItemsRole).toStringList(), beforeItems);
            QVERIFY(editor.undo());
            QCOMPARE(indents(), (QVariantList { 0, 1, 2, 0, 0, 0 }));
            QVERIFY(editor.undo());
            QCOMPARE(editor.model()->contents(), before);
            return;
        }
        const QPoint to(from.x() + (crossList ? indentStep : 0),
                        target->mapToScene(QPointF(0, target->height() + 12)).toPoint().y());
        drag(from, QPoint(-64, to.y()), true);
        QCOMPARE(editor.model()->contents(), before);
        QTRY_VERIFY(root->property("interactive").toBool());
        QTRY_VERIFY((handle = quickVisibleItemByName(root, QStringLiteral("listItemRangeReorderHandle"))));
        QTRY_VERIFY(!handle->property("dragging").toBool());
        // Cancellation may have changed the visible range/viewport. Use
        // the current handle and target positions for the next gesture.
        const QPoint nextFrom = rangeGripPoint(handle);
        const QPoint nextTo(nextFrom.x() + (crossList ? indentStep : 0),
                            target->mapToScene(QPointF(0, target->height() + 12)).toPoint().y());
        drag(nextFrom, nextTo, true);
        const QStringList remaining { "Stay before", "Keep grandchild", "Keep sibling", "Stay after" };
        const QStringList moved { "Move parent", "Move child" };
        if (crossList) {
            QTRY_COMPARE(editor.model()->index(1).data(NoteBlockModel::ItemsRole).toStringList(), remaining);
            QCOMPARE(editor.model()->index(3).data(NoteBlockModel::ItemsRole).toStringList(),
                     (QStringList { "Resident first", "Resident last" } + moved));
            QCOMPARE(editor.model()->index(3).data(NoteBlockModel::IndentsRole).toList(),
                     (QVariantList { 0, 0, 1, 2 }));
            QCOMPARE(itemEditor(1, 3), target.data());
        } else {
            QTRY_COMPARE(editor.model()->index(1).data(NoteBlockModel::ItemsRole).toStringList(), remaining + moved);
            QCOMPARE(editor.model()->index(1).data(NoteBlockModel::IndentsRole).toList(),
                     (QVariantList { 0, 0, 0, 0, 0, 1 }));
        }
        QVERIFY(grandchild);
        QVERIFY(tail);
        QCOMPARE(itemEditor(1), grandchild.data());
        QCOMPARE(itemEditor(3), tail.data());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->contents(), before);
    }

    void touchSelectionSurvivesUnloadedDelegates()
    {
        FavoriteEditorStorage storage;
        Note                  note(new NoteData(&storage));
        note.setTitle(QStringLiteral("Long note"));
        QStringList paragraphs { QStringLiteral("alpha bravo charlie") };
        for (int index = 0; index < 100; ++index)
            paragraphs.append(QStringLiteral("## Unrelated heading %1").arg(index));
        note.setText(paragraphs.join(QStringLiteral("\n\n")), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(360, 500);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true },
                                    { QStringLiteral("cacheBuffer"), 0 } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto      *root          = view.rootObject();
        const auto selectedBlock = [root]() {
            return quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "blockIndex", 1);
        };
        QQuickItem *paragraph = nullptr;
        QTRY_VERIFY((paragraph = selectedBlock()));
        QRectF rect;
        QVERIFY(QMetaObject::invokeMethod(paragraph, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, 8)));
        const QPoint press  = paragraph->mapToScene(rect.center()).toPoint();
        auto        *device = QTest::createTouchDevice();
        QTest::touchEvent(&view, device).press(0, press);
        QTRY_VERIFY(root->property("touchSelectionActive").toBool());
        QTest::touchEvent(&view, device).release(0, press);

        paragraph->setFocus(false);
        QQuickItem *scrollSource = nullptr;
        QTRY_VERIFY(
            (scrollSource = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "blockIndex", 5)));
        const auto scrollPoint = scrollSource->mapToScene(QPointF(30, scrollSource->height() / 2)).toPoint();
        const auto initialY    = root->property("contentY").toReal();
        QTest::touchEvent(&view, device).press(0, scrollPoint);
        for (int distance = 15; distance <= 90; distance += 15)
            QTest::touchEvent(&view, device).move(0, scrollPoint - QPoint(0, distance));
        QTest::touchEvent(&view, device).release(0, scrollPoint - QPoint(0, 90));
        QTRY_VERIFY(root->property("contentY").toReal() > initialY + 20);
        QVERIFY(root->property("touchSelectionActive").toBool());

        QVERIFY(editor.model()->rowCount() > 100);
        QVERIFY(QMetaObject::invokeMethod(root, "positionViewAtEnd"));
        QTRY_VERIFY(root->property("contentY").toReal() > 500);
        QTRY_VERIFY(!selectedBlock());
        QVERIFY(root->property("touchSelectionActive").toBool());
        QVERIFY(QMetaObject::invokeMethod(root, "copyDocumentSelection"));
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("bravo"));

        QVariant formatted;
        QVERIFY(QMetaObject::invokeMethod(root, "applyInlineFormattingStyle", Q_RETURN_ARG(QVariant, formatted),
                                          Q_ARG(QVariant, QStringLiteral("bold")), Q_ARG(QVariant, QVariant())));
        QVERIFY(formatted.toBool());
        QCOMPARE(editor.model()->blockTextAt(1), QStringLiteral("alpha **bravo** charlie"));
        QVERIFY(QMetaObject::invokeMethod(root, "positionViewAtBeginning"));
        QTRY_VERIFY((paragraph = selectedBlock()));
        QTRY_COMPARE(paragraph->property("selectedText").toString(), QStringLiteral("bravo"));
        QVERIFY(root->property("touchSelectionActive").toBool());
        editor.model()->setBlockText(1, QStringLiteral("The selected text changed in another view"));
        QTRY_VERIFY(!root->property("touchSelectionActive").toBool());
    }

    void existingFileAttachmentsRenderInDesktopNote()
    {
        FavoriteEditorStorage storage;
        Note                  note(new NoteData(&storage));
        note.setTitle(QStringLiteral("Documents"));
        note.setText(QStringLiteral("<a href=\"anykeep-media:/22222222-2222-2222-2222-222222222222/spec.pdf\" "
                                    "data-anykeep-attachment=\"1\" data-anykeep-media-type=\"application/pdf\" "
                                    "data-anykeep-size=\"123456\">Specification.pdf</a>\n\n"
                                    "Notes after the attachment"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(700, 480);
        host.show();

        int attachmentRow = -1;
        for (int row = 0; row < editor.model()->rowCount(); ++row) {
            if (editor.model()->blockTypeAt(row) == int(NoteBlockModel::Attachment)) {
                attachmentRow = row;
                break;
            }
        }
        QVERIFY(attachmentRow >= 0);
        QCOMPARE(editor.model()->data(editor.model()->index(attachmentRow), NoteBlockModel::AltRole).toString(),
                 QStringLiteral("Specification.pdf"));
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *card = nullptr;
        QTRY_VERIFY((card = quickItemByName(root, QStringLiteral("attachmentBlockEditor-%1").arg(attachmentRow))));
        QVERIFY(card->isVisible());
        QVERIFY2(card->height() >= 40, "Non-media attachment must occupy visible space in the document");
        QQuickItem *fileName = nullptr;
        QTRY_VERIFY((fileName = quickItemByName(root, QStringLiteral("attachmentFileName-%1").arg(attachmentRow))));
        QVERIFY(fileName->isVisible());
        QCOMPARE(fileName->property("text").toString(), QStringLiteral("Specification.pdf"));
        const QString expectedDescription
            = QMimeDatabase().mimeTypeForName(QStringLiteral("application/pdf")).comment();
        QQuickItem *details = nullptr;
        QTRY_VERIFY((details = quickItemByName(root, QStringLiteral("attachmentFileDetails-%1").arg(attachmentRow))));
        QVERIFY(details->isVisible());
        QCOMPARE(details->property("text").toString(), expectedDescription + QStringLiteral("  ·  121 KB"));
        QVERIFY(!details->property("text").toString().contains(QStringLiteral("application/pdf")));
        QQuickItem *glyph = nullptr;
        QTRY_VERIFY((glyph = quickItemByName(root, QStringLiteral("attachmentFileGlyph-%1").arg(attachmentRow))));
        QVERIFY(glyph->isVisible());
        QTRY_COMPARE(glyph->childItems().first()->property("status").toInt(), 1);
        // Not kept in place on this device: it can be opened and saved, but
        // there is no plain file to show in a folder.
        for (const QString &name :
             { QStringLiteral("attachmentOpenGlyph-%1"), QStringLiteral("attachmentSaveGlyph-%1") }) {
            QQuickItem *action = nullptr;
            QTRY_VERIFY((action = quickItemByName(root, name.arg(attachmentRow))));
            QVERIFY2(action->isVisible(), qPrintable(name));
            QTRY_COMPARE(action->childItems().first()->property("status").toInt(), 1);
        }
        QQuickItem *showInFolder
            = quickItemByName(root, QStringLiteral("attachmentShowInFolderButton-%1").arg(attachmentRow));
        QVERIFY(showInFolder);
        QVERIFY(!showInFolder->isVisible());
        QCOMPARE(editor.model()
                     ->data(editor.model()->index(attachmentRow), NoteBlockModel::AttachmentMediaTypeRole)
                     .toString(),
                 QStringLiteral("application/pdf"));
    }

    void attachmentActionsStayStableWhenSelected()
    {
        FavoriteEditorStorage storage;
        Note                  note(new NoteData(&storage));
        note.setTitle(QStringLiteral("Documents"));
        note.setText(QStringLiteral("<a href=\"anykeep-media:/22222222-2222-2222-2222-222222222222/spec.pdf\" "
                                    "data-anykeep-attachment=\"1\" data-anykeep-media-type=\"application/pdf\" "
                                    "data-anykeep-size=\"123456\">Specification.pdf</a>"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(700, 480);
        host.show();

        int attachmentRow = -1;
        for (int row = 0; row < editor.model()->rowCount(); ++row) {
            if (editor.model()->blockTypeAt(row) == int(NoteBlockModel::Attachment)) {
                attachmentRow = row;
                break;
            }
        }
        QVERIFY(attachmentRow >= 0);
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *card   = nullptr;
        QQuickItem *open   = nullptr;
        QQuickItem *save   = nullptr;
        QQuickItem *remove = nullptr;
        QQuickItem *name   = nullptr;
        QTRY_VERIFY((card = quickItemByName(root, QStringLiteral("attachmentBlockEditor-%1").arg(attachmentRow))));
        QTRY_VERIFY((open = quickItemByName(root, QStringLiteral("attachmentOpenButton-%1").arg(attachmentRow))));
        QTRY_VERIFY((save = quickItemByName(root, QStringLiteral("attachmentSaveButton-%1").arg(attachmentRow))));
        QTRY_VERIFY((remove = quickItemByName(root, QStringLiteral("attachmentRemoveButton-%1").arg(attachmentRow))));
        QTRY_VERIFY((name = quickItemByName(root, QStringLiteral("attachmentFileName-%1").arg(attachmentRow))));

        QVERIFY(open->isVisible());
        QVERIFY(save->isVisible());
        QVERIFY2(remove->isVisible(), "The remove control must not depend on selection");
        const QPointF openBefore   = open->mapToItem(root, QPointF());
        const QPointF saveBefore   = save->mapToItem(root, QPointF());
        const QPointF removeBefore = remove->mapToItem(root, QPointF());
        const qreal   nameBottom   = name->mapToItem(root, QPointF(0, name->height())).y();
        QVERIFY2(openBefore.y() >= nameBottom, "Actions must occupy a second row below the title");
        QVERIFY2(saveBefore.y() >= nameBottom, "Actions must occupy a second row below the title");

        QVERIFY(QMetaObject::invokeMethod(card, "selectAndFocus"));
        QTRY_VERIFY(card->property("selected").toBool());
        QVERIFY(remove->isVisible());
        QCOMPARE(open->mapToItem(root, QPointF()), openBefore);
        QCOMPARE(save->mapToItem(root, QPointF()), saveBefore);
        QCOMPARE(remove->mapToItem(root, QPointF()), removeBefore);
        const QRectF cardRect   = card->mapRectToItem(root, QRectF(0, 0, card->width(), card->height()));
        const QRectF removeRect = remove->mapRectToItem(root, QRectF(0, 0, remove->width(), remove->height()));
        QVERIFY(cardRect.contains(removeRect));
    }

    void imageAttachmentShowsThumbnailAndConvertsToInlineImage()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Photos"));
        note.setText(QString(), Note::Markdown);
        DraftManager  drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor    editor(note, drafts);
        const QString uri = QStringLiteral("anykeep-media:/33333333-3333-3333-3333-333333333333/photo.png");
        editor.model()->insertAttachment(1, uri, QStringLiteral("photo.png"),
                                         QStringLiteral("application/octet-stream"), 2048);
        QImage image(120, 60, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QByteArray bytes;
        QBuffer    buffer(&bytes);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&buffer, "PNG"));
        editor.model()->setPreviewUrls(
            { { uri, QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64()) } });

        DesktopNoteEditorHost host(&editor);
        host.resize(700, 480);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *card    = nullptr;
        QQuickItem *preview = nullptr;
        QQuickItem *glyph   = nullptr;
        QQuickItem *convert = nullptr;
        QTRY_VERIFY((card = quickItemByName(root, QStringLiteral("attachmentBlockEditor-1"))));
        QTRY_VERIFY((preview = quickItemByName(root, QStringLiteral("attachmentImagePreview-1"))));
        QTRY_VERIFY((glyph = quickItemByName(root, QStringLiteral("attachmentFileGlyph-1"))));
        QTRY_VERIFY((convert = quickItemByName(root, QStringLiteral("attachmentConvertToImageButton-1"))));
        QTRY_COMPARE(preview->property("status").toInt(), 1); // Image.Ready
        QVERIFY(preview->isVisible());
        QVERIFY(!glyph->isVisible());
        QVERIFY(convert->isVisible());

        clickQuickItem(host.quickView(), convert);
        QTRY_COMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Media));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaTypeRole).toString(),
                 QStringLiteral("image/png"));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::UrlRole).toString(), uri);
        QTRY_VERIFY(!quickItemByName(root, QStringLiteral("attachmentBlockEditor-1")));
        QQuickItem *media = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-1"))));

        QVERIFY(editor.undo());
        QTRY_COMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Attachment));
        QTRY_VERIFY((card = quickItemByName(root, QStringLiteral("attachmentBlockEditor-1"))));
        QVERIFY(editor.redo());
        QTRY_COMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Media));
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-1"))));

        QVERIFY(QMetaObject::invokeMethod(media, "selectAndFocus"));
        QQuickItem *toAttachment = nullptr;
        QTRY_VERIFY((toAttachment = quickVisibleItemByName(root, QStringLiteral("mediaConvertToAttachmentButton-1"))));
        clickQuickItem(host.quickView(), toAttachment);
        QTRY_COMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Attachment));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::AttachmentMediaTypeRole).toString(),
                 QStringLiteral("image/png"));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::AltRole).toString(),
                 QStringLiteral("photo.png"));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::UrlRole).toString(), uri);
    }

    void attachmentMimePresentationUsesQtDatabaseAndExtensionFallback()
    {
        DesktopEditorPlatformBackend backend;
        QMimeDatabase                database;
        const QMimeType              pdf = database.mimeTypeForName(QStringLiteral("application/pdf"));
        QVERIFY(pdf.isValid());

        const auto pdfInfo = backend.attachmentMimePresentation(QStringLiteral("application/pdf"),
                                                                QStringLiteral("specification.pdf"));
        QCOMPARE(pdfInfo.value(QStringLiteral("description")).toString(), pdf.comment());
        QCOMPARE(pdfInfo.value(QStringLiteral("iconName")).toString(), pdf.iconName());
        QCOMPARE(pdfInfo.value(QStringLiteral("genericIconName")).toString(), pdf.genericIconName());

        // Old or remote attachments can have no reliable stored type. Qt
        // resolves the extension without opening or downloading the file.
        const auto guessed = backend.attachmentMimePresentation(QStringLiteral("application/octet-stream"),
                                                                QStringLiteral("specification.pdf"));
        QCOMPARE(guessed.value(QStringLiteral("description")).toString(), pdf.comment());
        QCOMPARE(guessed.value(QStringLiteral("iconName")).toString(), pdf.iconName());

        const auto invalid = backend.attachmentMimePresentation(QStringLiteral("not/a-registered-mime-type"),
                                                                QStringLiteral("unknown.zzzx"));
        QVERIFY(!invalid.value(QStringLiteral("description")).toString().isEmpty());
        QVERIFY(!invalid.value(QStringLiteral("genericIconName")).toString().isEmpty());
    }

    void desktopAcceptsMixedFilesAndRejectsNonFiles()
    {
        FavoriteEditorStorage storage;
        Note                  note(new NoteData(&storage));
        note.setTitle(QStringLiteral("File drops"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(620, 420);
        host.show();

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString document = directory.filePath(QStringLiteral("notes.txt"));
        const QString binary   = directory.filePath(QStringLiteral("archive.bin"));
        const QString picture  = directory.filePath(QStringLiteral("image.png"));
        for (const QString &path : { document, binary }) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(QByteArrayLiteral("sample data")), qint64(11));
        }
        QImage image(8, 8, QImage::Format_ARGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(picture));

        QMimeData mimeData;
        mimeData.setUrls({ QUrl::fromLocalFile(document), QUrl::fromLocalFile(picture), QUrl::fromLocalFile(binary) });
        mimeData.setText(QStringLiteral("file:// presentation text should not become document text"));
        QVERIFY(host.platformBackend()->canAcceptFileMimeData(&mimeData));
        const QPoint    point(200, 180);
        QDragEnterEvent enterEvent(point, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &enterEvent);
        QVERIFY(enterEvent.isAccepted());
        QCOMPARE(enterEvent.dropAction(), Qt::CopyAction);

        QMimeData directoryMime;
        directoryMime.setUrls({ QUrl::fromLocalFile(directory.path()) });
        QVERIFY(!host.platformBackend()->canAcceptFileMimeData(&directoryMime));
        QMimeData remoteMime;
        remoteMime.setUrls({ QUrl(QStringLiteral("https://example.org/file.zip")) });
        QVERIFY(!host.platformBackend()->canAcceptFileMimeData(&remoteMime));
        QMimeData missingMime;
        missingMime.setUrls({ QUrl::fromLocalFile(directory.filePath(QStringLiteral("absent.pdf"))) });
        QVERIFY(!host.platformBackend()->canAcceptFileMimeData(&missingMime));
    }

    void loadsMediaVideoSurface()
    {
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(plainNote(), drafts);
        DesktopNoteEditorHost host(&editor);
        auto                 *quick = host.quickView();
        QVERIFY(quick);

        QQmlComponent component(quick->engine(), QUrl(QStringLiteral("qrc:/qml/editor/blocks/MediaVideoSurface.qml")));
        QTRY_COMPARE(component.status(), QQmlComponent::Ready);
        std::unique_ptr<QObject> surface(component.create());
        QVERIFY2(surface, qPrintable(component.errorString()));

        QQmlComponent playbackComponent(quick->engine());
        playbackComponent.setData(R"(
            import QtQml
            QtObject {
                property bool loading: false
                property bool seeking: false
                function attachVideoOutput(output) {}
                function detachVideoOutput(output) {}
            }
        )",
                                  QUrl());
        std::unique_ptr<QObject> playback(playbackComponent.create());
        QVERIFY2(playback, qPrintable(playbackComponent.errorString()));
        QVERIFY(surface->setProperty("playback", QVariant::fromValue(playback.get())));
        auto *inlineBusy     = surface->findChild<QObject *>(QStringLiteral("inlineVideoBusyIndicator"));
        auto *fullScreenBusy = surface->findChild<QObject *>(QStringLiteral("fullScreenVideoBusyIndicator"));
        QVERIFY(inlineBusy);
        QVERIFY(fullScreenBusy);
        QVERIFY(!inlineBusy->property("running").toBool());
        QVERIFY(playback->setProperty("seeking", true));
        QTRY_VERIFY(inlineBusy->property("running").toBool());
        QVERIFY(QMetaObject::invokeMethod(surface.get(), "openFullScreen"));
        QQuickWindow *fullScreenWindow = nullptr;
        QTRY_VERIFY(([&] {
            for (auto *window : QGuiApplication::allWindows()) {
                if (window->objectName() == QLatin1String("mediaFullScreenWindow") && window->isVisible()) {
                    fullScreenWindow = qobject_cast<QQuickWindow *>(window);
                    return fullScreenWindow != nullptr;
                }
            }
            return false;
        })());
        QTRY_VERIFY(fullScreenBusy->property("running").toBool());
        QVERIFY(!inlineBusy->property("running").toBool());
        QVERIFY(playback->setProperty("seeking", false));
        QTRY_VERIFY(!fullScreenBusy->property("running").toBool());
        QVERIFY(playback->setProperty("loading", true));
        QTRY_VERIFY(fullScreenBusy->property("running").toBool());
        // Android's Back key must dismiss the fullscreen window, not the note.
        QTest::keyClick(fullScreenWindow, Qt::Key_Back);
        QTRY_VERIFY(!surface->property("fullScreen").toBool());
        QTRY_VERIFY(inlineBusy->property("running").toBool());
        QVERIFY(QMetaObject::invokeMethod(surface.get(), "openFullScreen"));
        QTRY_VERIFY(surface->property("fullScreen").toBool());
        QQuickItem *exitButton = nullptr;
        QTRY_VERIFY(
            (exitButton = quickItemByName(fullScreenWindow->contentItem(), QStringLiteral("fullScreenExitButton"))));
        QVERIFY(exitButton->isVisible());
        clickQuickItem(fullScreenWindow, exitButton);
        QTRY_VERIFY(!surface->property("fullScreen").toBool());
        QVERIFY(playback->setProperty("loading", false));
        QTRY_VERIFY(!inlineBusy->property("running").toBool());
        QVERIFY(surface->setProperty("playback", QVariant::fromValue<QObject *>(nullptr)));
    }

    void insertingPngIntoOpenNoteLoadsItsPreview_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("encrypted-copy") << 0;
        QTest::newRow("keep-in-place") << 1;
        QTest::newRow("fingerprinted-external") << 2;
    }

    void insertingPngIntoOpenNoteLoadsItsPreview()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(120, 60, QImage::Format_RGB32);
        image.fill(Qt::blue);
        const QString fileName = directory.filePath(QStringLiteral("picture.png"));
        QVERIFY(image.save(fileName));
        LocalMediaStore store(directory.filePath(QStringLiteral("media")), SecureEnvelope::generateMasterKey());
        auto            imported = mode == 0 ? store.importFile(fileName) : store.referenceFile(fileName);
        QVERIFY2(imported, qPrintable(imported.error));
        if (mode == 2) {
            imported = store.fingerprintExternalFile(imported.value);
            QVERIFY2(imported, qPrintable(imported.error));
        }

        FavoriteEditorStorage storage;
        Note                  note(new NoteData(&storage));
        note.setTitle(QStringLiteral("Picture"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(700, 500);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        host.quickView()->engine()->addImageProvider(QStringLiteral("anykeep-media"),
                                                       new LocalMediaImageProvider(&store));

        QVERIFY(editor.insertMedia(imported.value));
        // Keep this fixture independent of the profile keychain. Both the
        // preview URL and provider use the same production reference resolver.
        editor.model()->setPreviewUrls({ { imported.value.uri(), LocalMediaImageProvider::imageUrl(imported.value) } });
        QQuickItem *preview = nullptr;
        QTRY_VERIFY((preview = quickItemByName(root, QStringLiteral("imageBlockPreview-2"))));
        QTRY_COMPARE(preview->property("status").toInt(), 1); // Image.Ready
        QVERIFY(preview->isVisible());
        QTRY_COMPARE(preview->width(), 120.0);
        QTRY_COMPARE(preview->height(), 60.0);
        const auto renderedColor = [&] {
            const auto frame = host.quickView()->grabWindow();
            const auto point
                = preview->mapToScene(QPointF(preview->width() / 2, preview->height() / 2)) * frame.devicePixelRatio();
            return frame.rect().contains(point.toPoint()) ? frame.pixelColor(point.toPoint()) : QColor();
        };
        QTRY_COMPARE(renderedColor(), QColor(Qt::blue));
        QVERIFY(!quickItemByName(root, QStringLiteral("mediaVideoCard-2")));
    }

    void videoTapsTogglePlaybackFromPosterAndFullScreen()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Video"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager  drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor    editor(note, drafts);
        const QString uri = QStringLiteral("anykeep-media:/missing/clip.mp4");
        editor.model()->insertMedia(editor.model()->rowCount(), uri, QStringLiteral("Video"),
                                    QStringLiteral("video/mp4"));
        QImage image(120, 60, QImage::Format_RGB32);
        image.fill(Qt::blue);
        editor.model()->setPreviewUrls(
            { { uri,
                QStringLiteral("data:image/jpeg;base64,%1")
                    .arg(QString::fromLatin1(VideoThumbnailGenerator::encodeTinyJpeg(image).toBase64())) } });
        DesktopNoteEditorHost host(&editor);
        host.resize(700, 700);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *media        = nullptr;
        QQuickItem *poster       = nullptr;
        QQuickItem *outputLoader = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QTRY_VERIFY((poster = quickItemByName(root, QStringLiteral("mediaVideoPoster-2"))));
        QTRY_VERIFY((outputLoader = quickItemByName(root, QStringLiteral("mediaVideoOutputLoader-2"))));
        QTRY_COMPARE(poster->property("status").toInt(), 1);
        QVERIFY(poster->isVisible());
        QQmlComponent component(host.quickView()->engine());
        component.setData(R"(
            import QtQml
            QtObject {
                property bool available: true
                property string currentSourceUri: ""
                property bool hasVideoFrame: false
                property bool playing: false
                property bool loading: false
                property bool seeking: false
                property real duration: 18000
                property real position: 0
                function toggle(source) {
                    currentSourceUri = source
                    playing = !playing
                }
                function seek(source, offset) { position = offset }
                function attachVideoOutput(output) {}
                function detachVideoOutput(output) {}
            }
        )",
                          QUrl());
        std::unique_ptr<QObject> playback(component.create());
        QVERIFY2(playback, qPrintable(component.errorString()));
        QVERIFY(media->setProperty("playback", QVariant::fromValue(playback.get())));
        auto *inlineHitArea   = quickItemByName(media, QStringLiteral("mediaVisualHitLayer-2"));
        auto *inlineTransport = quickItemByName(media, QStringLiteral("mediaCard-2"));
        QVERIFY(inlineHitArea && inlineTransport);

        clickQuickItem(host.quickView(), inlineHitArea);
        QTRY_VERIFY(playback->property("playing").toBool());
        QCOMPARE(playback->property("currentSourceUri").toString(), uri);
        QTRY_COMPARE(outputLoader->property("status").toInt(), 1); // Loader.Ready
        QVERIFY(poster->isVisible());
        QVERIFY(playback->setProperty("hasVideoFrame", true));
        QTRY_VERIFY(!poster->isVisible());
        clickQuickItem(host.quickView(), inlineHitArea);
        QTRY_VERIFY(!playback->property("playing").toBool());
        QVERIFY(!poster->isVisible());
        QVERIFY(inlineTransport->isVisible());

        auto *inlineSlider = quickItemByName(inlineTransport, QStringLiteral("mediaSeekSlider-2"));
        QVERIFY(inlineSlider);
        clickQuickItem(host.quickView(), inlineSlider);
        QTRY_VERIFY(playback->property("position").toDouble() > 0);
        QVERIFY(!playback->property("playing").toBool());
        QVERIFY(playback->setProperty("position", 0));

        auto *enterFullScreen = quickItemByName(inlineTransport, QStringLiteral("mediaFullscreenButton-2"));
        QVERIFY(enterFullScreen);
        QTRY_VERIFY(media->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_F);
        QQuickWindow *fullScreenWindow = nullptr;
        QTRY_VERIFY(([&] {
            for (auto *window : QGuiApplication::allWindows()) {
                if (window->objectName() == QLatin1String("mediaFullScreenWindow") && window->isVisible()) {
                    fullScreenWindow = qobject_cast<QQuickWindow *>(window);
                    return fullScreenWindow != nullptr;
                }
            }
            return false;
        })());
        auto *fullScreenRoot      = fullScreenWindow->contentItem();
        auto *fullScreenVideo     = quickItemByName(fullScreenRoot, QStringLiteral("fullScreenVideoOutput"));
        auto *fullScreenTransport = quickItemByName(fullScreenRoot, QStringLiteral("fullScreenTransportLoader"));
        auto *tapArea             = quickItemByName(fullScreenRoot, QStringLiteral("fullScreenVideoTapArea"));
        QVERIFY(fullScreenVideo && fullScreenTransport && tapArea);
        QTRY_VERIFY(fullScreenTransport->isVisible() && fullScreenTransport->height() > 0);
        QTRY_VERIFY(tapArea->width() > 0 && tapArea->height() > 0);
        QVERIFY(!playback->property("playing").toBool());
        QCOMPARE(fullScreenVideo->size(), fullScreenRoot->size());
        QCOMPARE(fullScreenTransport->parentItem(), fullScreenVideo->parentItem());
        QVERIFY(fullScreenTransport->z() > fullScreenVideo->z());
        QCOMPARE(fullScreenTransport->y() + fullScreenTransport->height(), fullScreenVideo->height());

        clickQuickItem(fullScreenWindow, tapArea);
        QTRY_VERIFY(playback->property("playing").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!fullScreenTransport->isVisible(), 3500);
        const QPoint hoverPoint = tapArea->mapToScene(QPointF(tapArea->width() / 3, tapArea->height() / 2)).toPoint();
        QTest::mouseMove(fullScreenWindow, hoverPoint);
        QTRY_VERIFY(fullScreenTransport->isVisible());
        QVERIFY(playback->property("playing").toBool());
        QVERIFY(playback->setProperty("seeking", true));
        QTest::qWait(2600);
        QVERIFY(fullScreenTransport->isVisible());
        QVERIFY(playback->setProperty("seeking", false));
        QTRY_VERIFY(!fullScreenTransport->isVisible());

        auto      *touch       = QTest::createTouchDevice();
        const auto videoCenter = tapArea->mapToScene(QPointF(tapArea->width() / 2, tapArea->height() / 2)).toPoint();
        QTest::touchEvent(fullScreenWindow, touch).press(0, videoCenter);
        QTest::touchEvent(fullScreenWindow, touch).release(0, videoCenter);
        QTRY_VERIFY(!playback->property("playing").toBool());
        QTRY_VERIFY(fullScreenTransport->isVisible());

        auto *slider         = quickItemByName(fullScreenTransport, QStringLiteral("mediaSeekSlider-2"));
        auto *exitFullScreen = quickItemByName(fullScreenTransport, QStringLiteral("mediaFullscreenButton-2"));
        QVERIFY(slider && exitFullScreen);
        clickQuickItem(fullScreenWindow, slider);
        QTRY_VERIFY(playback->property("position").toDouble() > 0);
        QVERIFY(!playback->property("playing").toBool());
        QVERIFY(fullScreenTransport->isVisible());
        QTest::keyClick(fullScreenWindow, Qt::Key_F);
        QTRY_VERIFY(!fullScreenWindow->isVisible());
        QVERIFY(inlineTransport->isVisible());
        clickQuickItem(host.quickView(), enterFullScreen);
        QTRY_VERIFY(fullScreenWindow->isVisible());
        QTRY_VERIFY(fullScreenWindow->isActive() && fullScreenWindow->isExposed());
        const QPoint mouseCenter = tapArea->mapToScene(QPointF(tapArea->width() / 2, tapArea->height() / 2)).toPoint();
        // Qt 6.4's mouseDClick gives all four events the same timestamp.
        // Send two complete clicks with distinct timestamps to exercise TapHandler.
        const QPoint globalCenter = fullScreenWindow->mapToGlobal(mouseCenter);
        const auto   sendClick    = [&](int timestamp) {
            qt_handleMouseEvent(fullScreenWindow, mouseCenter, globalCenter, Qt::LeftButton, Qt::LeftButton,
                                QEvent::MouseButtonPress, Qt::NoModifier, timestamp);
            qt_handleMouseEvent(fullScreenWindow, mouseCenter, globalCenter, Qt::NoButton, Qt::LeftButton,
                                QEvent::MouseButtonRelease, Qt::NoModifier, timestamp + 10);
        };
        QTest::lastMouseTimestamp += 1000;
        sendClick(QTest::lastMouseTimestamp);
        QTest::lastMouseTimestamp += 50;
        sendClick(QTest::lastMouseTimestamp);
        QTest::lastMouseTimestamp += 10;
        QTRY_VERIFY(!fullScreenWindow->isVisible());
        QVERIFY(!playback->property("playing").toBool());
        media->setProperty("playback", QVariant::fromValue<QObject *>(nullptr));
    }

    void videoFullscreenReceivesTouchInTheHostWindow()
    {
        QQmlEngine engine;
        installThemedIconImageProvider(&engine);
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import "qrc:/qml/editor/blocks" as Blocks
            Blocks.MediaPlayerWindow {
                viewer: QtObject {
                    property string sourceUri: "anykeep-media:/missing/clip.mp4"
                    property string mediaTitle: "Video"
                    property url previewUrl: ""
                    property string mediaType: "video/mp4"
                    property string errorString: ""
                    property int currentIndex: 0
                    property var model: QtObject { property int count: 1 }
                    property var fileActions: null
                    property var playback: QtObject {
                    property bool available: true
                    property bool playing: true
                    property bool loading: false
                    property bool seeking: false
                    property bool hasVideoFrame: false
                    property real duration: 18000
                    property real position: 0
                    property string errorString: ""
                    function toggle(source) { playing = !playing }
                    function attachVideoOutput(output) {}
                    function detachVideoOutput(output) {}
                    }
                }
            }
        )",
                          QUrl());
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(object.get());
        QVERIFY(window);
        window->show();
        auto *busy    = quickItemByName(window->contentItem(), QStringLiteral("inlineVideoBusyIndicator"));
        auto *surface = ancestorWithProperty(busy, "useHostWindow");
        QVERIFY(surface);
        QVERIFY(surface->setProperty("useHostWindow", true));
        QVERIFY(QMetaObject::invokeMethod(surface, "openFullScreen"));
        QTRY_COMPARE(window->visibility(), QWindow::FullScreen);
        auto *tapArea   = quickItemByName(window->contentItem(), QStringLiteral("fullScreenVideoTapArea"));
        auto *transport = quickItemByName(window->contentItem(), QStringLiteral("fullScreenTransportLoader"));
        QVERIFY(tapArea && transport);
        QTRY_VERIFY(tapArea->width() > 0 && tapArea->height() > 0);
        QVERIFY(!transport->isVisible());
        auto        *touch  = QTest::createTouchDevice();
        const QPoint center = tapArea->mapToScene(QPointF(tapArea->width() / 2, tapArea->height() / 2)).toPoint();
        QTest::touchEvent(window, touch).press(0, center);
        QTest::touchEvent(window, touch).release(0, center);
        QTRY_VERIFY(transport->isVisible());

        auto *exit = quickItemByName(transport, QStringLiteral("mediaFullscreenButton--1"));
        QVERIFY(exit);
        QTRY_VERIFY(exit->isVisible() && exit->width() > 0);
        const QPoint button = exit->mapToScene(QPointF(exit->width() / 2, exit->height() / 2)).toPoint();
        QTest::touchEvent(window, touch).press(0, button);
        QTest::touchEvent(window, touch).release(0, button);
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
        QVERIFY(!surface->property("fullScreen").toBool());
    }

    void timedMediaTitlesEditInsideTheCard_data()
    {
        QTest::addColumn<QString>("type");
        QTest::newRow("audio") << QStringLiteral("audio/ogg");
        QTest::newRow("video") << QStringLiteral("video/mp4");
    }

    void timedMediaTitlesEditInsideTheCard()
    {
        QFETCH(QString, type);
        auto note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(2, QStringLiteral("anykeep-media:/missing/clip"), QStringLiteral("Original title"),
                                    type);
        editor.model()->appendText(QStringLiteral("Following paragraph"));
        DesktopNoteEditorHost host(&editor);
        host.resize(750, 700);
        host.show();
        auto       *root      = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *media     = nullptr;
        QQuickItem *title     = nullptr;
        QQuickItem *transport = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QTRY_VERIFY((title = quickItemByName(root, QStringLiteral("mediaInlineTitle-2"))));
        QTRY_VERIFY((transport = quickItemByName(root, QStringLiteral("mediaCard-2"))));
        auto *quick = host.quickView();
        QTest::mouseClick(quick, Qt::LeftButton, Qt::NoModifier, transport->mapToScene(QPointF(3, 3)).toPoint());
        QTRY_VERIFY(media->hasActiveFocus());
        QVERIFY(!quickItemByName(root, QStringLiteral("mediaTitleEditor-2"))->isVisible());
        QVERIFY(title->isVisible());
        QTest::mouseClick(quick, Qt::LeftButton, Qt::NoModifier,
                          title->mapToScene(QPointF(title->width() / 2, title->height() / 2)).toPoint());
        QTRY_VERIFY(title->hasActiveFocus());
        QVERIFY(!title->property("readOnly").toBool());
        QVERIFY(QMetaObject::invokeMethod(title, "selectAll"));
        typeKeys(quick, "Edited title");
        QTRY_COMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::AltRole).toString(),
                     QStringLiteral("Edited title"));
        QTest::keyClick(quick, Qt::Key_Return);
        QTRY_VERIFY(media->hasActiveFocus());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::AltRole).toString(),
                 QStringLiteral("Original title"));
        QVERIFY(editor.redo());
        // A history snapshot may replace the renamed media's delegate.
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))) && media->hasActiveFocus());
        QTest::keyClick(quick, Qt::Key_Down);
        QTRY_VERIFY(textEditorForBlock(root, 3)->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(media, "selectAndFocus"));
        QTest::keyClick(quick, Qt::Key_Up);
        QTRY_VERIFY(textEditorForBlock(root, 1)->hasActiveFocus());
        if (type.startsWith(QLatin1String("video/"))) {
            QVERIFY(QMetaObject::invokeMethod(media, "selectAndFocus"));
            QTest::keyClick(quick, Qt::Key_Left);
            QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::MediaAlignmentRole).toString(),
                     QStringLiteral("left"));
            QTest::keyClick(quick, Qt::Key_Right);
            QTest::keyClick(quick, Qt::Key_Right);
            QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::MediaAlignmentRole).toString(),
                     QStringLiteral("right"));
        }
    }

    void mediaMenuContainsOnlyAvailableActionGroups()
    {
        auto note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(2, QStringLiteral("anykeep-media:/missing/audio.ogg"), QStringLiteral("Audio"),
                                    QStringLiteral("audio/ogg"));
        DesktopNoteEditorHost host(&editor);
        host.resize(700, 500);
        host.show();
        auto       *root  = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *media = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        auto *view = ancestorWithProperty(media, "currentFindText");
        QVERIFY(view);
        const auto contextObject = [&](const QString &name) -> QObject * {
            return media->findChild<QObject *>(QStringLiteral("mediaContext") + name + QStringLiteral("-2"));
        };
        const auto contextVisible = [&](const QString &name) {
            QObject *item = contextObject(name);
            return item && item->property("visible").toBool();
        };
        view->setProperty("platformBackend", QVariant::fromValue<QObject *>(nullptr));
        QVERIFY(QMetaObject::invokeMethod(media, "refreshMediaContextMenu"));
        QVERIFY(QMetaObject::invokeMethod(media, "openMediaContextMenu"));
        auto *menu = media->findChild<QObject *>(QStringLiteral("mediaContextMenu-2"));
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("visible").toBool());
        QVERIFY(contextVisible(QStringLiteral("RemoveItem")));
        QVERIFY(!contextVisible(QStringLiteral("MoveOutItem")));
        QVERIFY(!contextVisible(QStringLiteral("CopyInItem")));
        QVERIFY(!contextVisible(QStringLiteral("ShowItem")));
        QVERIFY(!contextVisible(QStringLiteral("ViewItem")));
        QVERIFY(!contextObject(QStringLiteral("StorageSeparator")));
        QVERIFY(!contextObject(QStringLiteral("VisualSeparator")));
        QVERIFY(!contextVisible(QStringLiteral("RemoveSeparator")));
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QQmlComponent component(host.quickView()->engine());
        component.setData(R"(
            import QtQml
            QtObject {
                property bool managed: false
                property bool spellCheckEnabled: false
                function registerTextDocument(document, title) {}
                signal attachmentStorageChanged(string url)
                function isAttachmentInMediaStore(url) { return managed }
                function isAttachmentKeptInPlace(url) { return !managed }
                function hasAttachmentLocalFile(url) { return true }
                function copyAttachmentIntoStore(url) {}
                function moveAttachmentOutOfStore(url) {}
                function showAttachmentInFolder(url) {}
            }
        )",
                          QUrl());
        std::unique_ptr<QObject> backend(component.create());
        QVERIFY2(backend, qPrintable(component.errorString()));
        view->setProperty("platformBackend", QVariant::fromValue(backend.get()));
        QVERIFY(QMetaObject::invokeMethod(media, "refreshMediaContextMenu"));
        QVERIFY(QMetaObject::invokeMethod(media, "openMediaContextMenu"));
        QTRY_VERIFY(menu->property("visible").toBool());
        QVERIFY(!contextVisible(QStringLiteral("MoveOutItem")));
        QVERIFY(contextVisible(QStringLiteral("CopyInItem")));
        QVERIFY(contextVisible(QStringLiteral("ShowItem")));
        QVERIFY(contextVisible(QStringLiteral("RemoveSeparator")));
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QVERIFY(backend->setProperty("managed", true));
        QMetaObject::invokeMethod(backend.get(), "attachmentStorageChanged",
                                  Q_ARG(QString, QStringLiteral("anykeep-media:/missing/audio.ogg")));
        QVERIFY(QMetaObject::invokeMethod(media, "refreshMediaContextMenu"));
        QVERIFY(QMetaObject::invokeMethod(media, "openMediaContextMenu"));
        QTRY_VERIFY(menu->property("visible").toBool());
        QVERIFY(contextVisible(QStringLiteral("MoveOutItem")));
        QVERIFY(!contextVisible(QStringLiteral("CopyInItem")));
        QVERIFY(!contextVisible(QStringLiteral("ShowItem")));
        QVERIFY(contextVisible(QStringLiteral("RemoveSeparator")));
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QVERIFY(QMetaObject::invokeMethod(media, "openMediaContextMenu"));
        QTRY_VERIFY(menu->property("visible").toBool());
        view->setProperty("platformBackend", QVariant::fromValue<QObject *>(nullptr));
    }

    void imageContextMenuKeepsItemsVisibleWhileHovering()
    {
        CachedImageFixture cached;
        QVERIFY(!cached.bytes.isEmpty());
        Note note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.setMedia({ cached.reference });
        editor.model()->insertMedia(2, cached.reference.uri(), cached.reference.originalName,
                                    cached.reference.mediaType, 0, 64, 48);
        cached.markComplete();
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 620);
        host.show();
        auto       *root  = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *image = nullptr;
        QTRY_VERIFY((image = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        const QPointF imageCenter = image->mapToScene(QPointF(image->width() / 2, image->height() / 2));
        QTest::mouseClick(host.quickView(), Qt::RightButton, Qt::NoModifier, imageCenter.toPoint());

        auto *menu = image->findChild<QObject *>(QStringLiteral("mediaContextMenu-2"));
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("visible").toBool());
        const QStringList itemNames {
            QStringLiteral("mediaContextCopyItem-2"),        QStringLiteral("mediaContextAlignLeftItem-2"),
            QStringLiteral("mediaContextAlignCenterItem-2"), QStringLiteral("mediaContextAlignRightItem-2"),
            QStringLiteral("mediaContextResetItem-2"),       QStringLiteral("mediaContextRemoveItem-2"),
        };
        QList<QQuickItem *> items;
        for (const QString &name : itemNames) {
            QQuickItem *item = menu->findChild<QQuickItem *>(name);
            QVERIFY2(item, qPrintable(name));
            QVERIFY2(item->isVisible(), qPrintable(name));
            items.append(item);
        }
        for (QQuickItem *item : items) {
            QTest::mouseMove(host.quickView(),
                             item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint(), 20);
            QTest::qWait(30);
            QVERIFY(menu->property("visible").toBool());
            for (QQuickItem *expected : std::as_const(items))
                QVERIFY2(expected->isVisible(), qPrintable(expected->objectName()));
        }
        QGuiApplication::clipboard()->clear();
        clickQuickItem(host.quickView(), items.first());
        QTRY_VERIFY(QGuiApplication::clipboard()->mimeData()
                    && QGuiApplication::clipboard()->mimeData()->hasFormat(
                        QString::fromLatin1(NoteTransferController::FragmentMimeType)));
        QVERIFY(QGuiApplication::clipboard()->mimeData()->hasImage());
        QTRY_VERIFY(!menu->property("visible").toBool());
    }

    void imageMenuCopiesAndTouchActionsUseOverflowMenu()
    {
        // A distinct payload/checksum keeps this test's MediaSyncService state
        // independent from the completed fixture in the previous test.
        CachedImageFixture cached(Qt::green);
        QVERIFY(!cached.bytes.isEmpty());
        Note note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.setMedia({ cached.reference });
        editor.model()->insertMedia(2, cached.reference.uri(), cached.reference.originalName,
                                    cached.reference.mediaType, 0, 64, 48);
        DesktopEditorPlatformBackend platform(&editor);
        QQuickView                   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 520);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("platformBackend"), QVariant::fromValue(&platform) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto       *root  = view.rootObject();
        QQuickItem *image = nullptr;
        QTRY_VERIFY((image = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));

        QVERIFY(QMetaObject::invokeMethod(image, "openMediaContextMenu"));
        auto *contextMenu = image->findChild<QObject *>(QStringLiteral("mediaContextMenu-2"));
        QVERIFY(contextMenu);
        QTRY_VERIFY(contextMenu->property("visible").toBool());
        QObject *contextCopy = image->findChild<QObject *>(QStringLiteral("mediaContextCopyItem-2"));
        QVERIFY(contextCopy);
        QCOMPARE(contextCopy->property("text").toString(), QStringLiteral("Copy"));
        // The full cache exists, but the media sync state is still waiting:
        // Copy must remain absent until the download is complete.
        QVERIFY(!contextCopy->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(contextMenu, "close"));
        cached.markComplete();
        QVERIFY(QMetaObject::invokeMethod(image, "openMediaContextMenu"));
        QTRY_VERIFY(contextMenu->property("visible").toBool());
        QTRY_VERIFY(contextCopy->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(contextMenu, "close"));

        QVERIFY(QMetaObject::invokeMethod(image, "selectAndFocus"));
        QQuickItem *menuButton = nullptr;
        QTRY_VERIFY((menuButton = quickVisibleItemByName(root, QStringLiteral("mediaActionsMenuButton-2"))));
        QQuickItem *actionsGlyph = image->findChild<QQuickItem *>(QStringLiteral("mediaActionsMenuGlyph-2"));
        QVERIFY(actionsGlyph);
        QCOMPARE(actionsGlyph->property("fallbackName").toString(), QStringLiteral("view-more-vertical-symbolic.svg"));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("mediaConvertToAttachmentButton-2")));
        QVERIFY(!quickVisibleItemByName(root, QStringLiteral("mediaResetPresentationButton-2")));
        auto *menu = image->property("imageActionsMenu").value<QObject *>();
        QVERIFY(menu);

        QGuiApplication::clipboard()->clear();
        clickQuickItem(&view, menuButton);
        QTRY_VERIFY(menu->property("visible").toBool());
        QCOMPARE(menu->property("count").toInt(), 5);
        auto *menuContent = menu->property("contentItem").value<QQuickItem *>();
        QVERIFY(menuContent);
        QQuickItem *copyItem    = nullptr;
        QQuickItem *convertItem = nullptr;
        QTRY_VERIFY((copyItem = quickItemByName(menuContent, QStringLiteral("mediaCopyMenuItem-2"))));
        QCOMPARE(copyItem->property("text").toString(), QStringLiteral("Copy"));
        QTRY_VERIFY((convertItem = quickItemByName(menuContent, QStringLiteral("mediaConvertToAttachmentMenuItem-2"))));
        QCOMPARE(convertItem->property("text").toString(), QStringLiteral("Convert to file"));
        QQuickItem *removeItem = nullptr;
        QTRY_VERIFY((removeItem = quickItemByName(menuContent, QStringLiteral("mediaActionsRemoveMenuItem-2"))));
        QCOMPARE(removeItem->property("text").toString(), QStringLiteral("Remove Media"));
        clickQuickItem(&view, copyItem);
        QTRY_VERIFY(QGuiApplication::clipboard()->mimeData()
                    && QGuiApplication::clipboard()->mimeData()->hasFormat(
                        QString::fromLatin1(NoteTransferController::FragmentMimeType)));
        QVERIFY(QGuiApplication::clipboard()->mimeData()->hasImage());
        QTRY_VERIFY(!menu->property("visible").toBool());

        clickQuickItem(&view, menuButton);
        QTRY_VERIFY(menu->property("visible").toBool());
        clickQuickItem(&view, convertItem);
        QTRY_COMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Attachment));
    }

    void touchLongPressImageOpensContextMenu()
    {
        Note note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(2, QStringLiteral("qrc:/svg/anykeep"), QStringLiteral("Image"),
                                    QStringLiteral("image/png"), 0, 64, 48);
        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 520);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto       *root  = view.rootObject();
        QQuickItem *image = nullptr;
        QTRY_VERIFY((image = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QObject *menu = image->findChild<QObject *>(QStringLiteral("mediaContextMenu-2"));
        QVERIFY(menu);
        QVERIFY(!menu->property("visible").toBool());

        auto        *device = QTest::createTouchDevice();
        const QPoint point  = image->mapToScene(QPointF(image->width() / 2, image->height() / 2)).toPoint();
        QTest::touchEvent(&view, device).press(0, point);
        QTRY_VERIFY(menu->property("visible").toBool());
        QTest::touchEvent(&view, device).release(0, point);
        QObject *removeItem = image->findChild<QObject *>(QStringLiteral("mediaContextRemoveItem-2"));
        QVERIFY(removeItem);
        QVERIFY(removeItem->property("visible").toBool());
    }

    void touchImageOverflowMenuRemovesImage()
    {
        Note note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(2, QStringLiteral("qrc:/svg/anykeep"), QStringLiteral("Image"),
                                    QStringLiteral("image/png"), 0, 64, 48);
        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 520);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto       *root  = view.rootObject();
        QQuickItem *image = nullptr;
        QTRY_VERIFY((image = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QVERIFY(QMetaObject::invokeMethod(image, "selectAndFocus"));
        QQuickItem *menuButton = nullptr;
        QTRY_VERIFY((menuButton = quickVisibleItemByName(root, QStringLiteral("mediaActionsMenuButton-2"))));
        auto *menu = image->property("imageActionsMenu").value<QObject *>();
        QVERIFY(menu);
        clickQuickItem(&view, menuButton);
        QTRY_VERIFY(menu->property("visible").toBool());
        auto *menuContent = menu->property("contentItem").value<QQuickItem *>();
        QVERIFY(menuContent);
        QQuickItem *removeItem = nullptr;
        QTRY_VERIFY((removeItem = quickItemByName(menuContent, QStringLiteral("mediaActionsRemoveMenuItem-2"))));
        QSignalSpy removed(editor.model(), &QAbstractItemModel::rowsRemoved);
        clickQuickItem(&view, removeItem);
        QTRY_COMPARE(removed.count(), 1);
        QCOMPARE(editor.model()->rowCount(), 2);
    }

    void androidKeyboardRectangleIsConvertedToSceneUnits()
    {
        QQuickView view;
        view.resize(360, 800);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *area = new QQuickItem(view.contentItem());
        area->setY(50);
        area->setWidth(360);
        area->setHeight(750);

        QQmlComponent component(view.engine(), QUrl(QStringLiteral("qrc:/qml/shared/KeyboardInsetsImpl.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> insets(component.create());
        QVERIFY(insets);

        // Android reports this rectangle in physical pixels (3x density here).
        const QRectF physical(0, 1200, 1080, 600);
        QVariant     top;
        QVERIFY(QMetaObject::invokeMethod(insets.get(), "keyboardTop", Q_RETURN_ARG(QVariant, top),
                                          Q_ARG(QVariant, QVariant::fromValue(area)),
                                          Q_ARG(QVariant, QVariant::fromValue(physical)), Q_ARG(QVariant, true),
                                          Q_ARG(QVariant, QStringLiteral("android")), Q_ARG(QVariant, qreal(3.0))));
        // Logical keyboard top is 400; area starts at y=50 in the window.
        QCOMPARE(top.toReal(), 350.0);

        // The native Android bridge reports the window-relative top directly.
        QVariant nativeTop;
        QVERIFY(QMetaObject::invokeMethod(insets.get(), "keyboardTopFromWindow", Q_RETURN_ARG(QVariant, nativeTop),
                                          Q_ARG(QVariant, QVariant::fromValue(area)), Q_ARG(QVariant, qreal(400.0))));
        QCOMPARE(nativeTop.toReal(), 350.0);
        QVERIFY(QMetaObject::invokeMethod(insets.get(), "keyboardTopFromWindow", Q_RETURN_ARG(QVariant, nativeTop),
                                          Q_ARG(QVariant, QVariant::fromValue(area)), Q_ARG(QVariant, qreal(-1.0))));
        QCOMPARE(nativeTop.toReal(), 750.0);
        QVERIFY(QMetaObject::invokeMethod(insets.get(), "keyboardTopFromWindow", Q_RETURN_ARG(QVariant, nativeTop),
                                          Q_ARG(QVariant, QVariant::fromValue(area)), Q_ARG(QVariant, qreal(0.0))));
        QCOMPARE(nativeTop.toReal(), 0.0);

        // The same physical rectangle on a non-Android platform is already in
        // scene units and therefore clamps to the item's height.
        QVariant linuxTop;
        QVERIFY(QMetaObject::invokeMethod(insets.get(), "keyboardTop", Q_RETURN_ARG(QVariant, linuxTop),
                                          Q_ARG(QVariant, QVariant::fromValue(area)),
                                          Q_ARG(QVariant, QVariant::fromValue(physical)), Q_ARG(QVariant, true),
                                          Q_ARG(QVariant, QStringLiteral("linux")), Q_ARG(QVariant, qreal(3.0))));
        QCOMPARE(linuxTop.toReal(), 750.0);
    }

    void videoCornersRemainRoundedOverThePoster()
    {
        auto note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        const auto   uri = QStringLiteral("anykeep-media:/missing/video.mp4");
        editor.model()->insertMedia(2, uri, QStringLiteral("Video"), QStringLiteral("video/mp4"), 10000, 640, 360);
        QImage image(160, 90, QImage::Format_RGB32);
        image.fill(Qt::blue);
        editor.model()->setPreviewUrls(
            { { uri,
                QStringLiteral("data:image/jpeg;base64,%1")
                    .arg(QString::fromLatin1(VideoThumbnailGenerator::encodeTinyJpeg(image).toBase64())) } });
        DesktopNoteEditorHost host(&editor);
        host.resize(750, 750);
        host.show();
        auto       *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *card = nullptr;
        QTRY_VERIFY((card = quickItemByName(root, QStringLiteral("mediaVideoCard-2"))));
        auto *media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"));
        auto *view  = ancestorWithProperty(media, "currentFindText");
        QVERIFY(view);
        const auto outside      = view->property("documentBackgroundColor").value<QColor>();
        const auto cornersMatch = [&] {
            const auto frame = host.quickView()->grabWindow();
            for (const auto &point : { QPointF(1, 1), QPointF(card->width() - 2, 1), QPointF(1, card->height() - 2),
                                       QPointF(card->width() - 2, card->height() - 2) }) {
                const auto pixel = (card->mapToScene(point) * frame.devicePixelRatio()).toPoint();
                if (!frame.rect().contains(pixel))
                    return false;
                const auto actual = frame.pixelColor(pixel);
                // The edge of the round border is antialiased over the page.
                if (qAbs(actual.red() - outside.red()) > 12 || qAbs(actual.green() - outside.green()) > 12
                    || qAbs(actual.blue() - outside.blue()) > 12)
                    return false;
            }
            return true;
        };
        QTRY_VERIFY(cornersMatch());
    }

    void fullScreenEscapeReturnsToTheNoteBeforeClosingIt()
    {
        auto note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        const auto   uri = QStringLiteral("anykeep-media:/missing/escape.mp4");
        editor.model()->insertMedia(2, uri, QStringLiteral("Video"), QStringLiteral("video/mp4"));
        DesktopEditorPlatformBackend platform(&editor);
        QQuickView                   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        installLocalMediaImageProvider(view.engine());
        installThemedIconImageProvider(view.engine());
        QQmlComponent stub(view.engine());
        stub.setData(R"(
            import QtQml
            QtObject {
                property bool tutorial: false
                property bool pinAvailable: false
                property bool alwaysOnTop: false
                property bool available: false
                property bool busy: false
                property bool recording: false
                property bool modeSwitchVisible: false
                property int mode: 0
                property int closeRequests: 0
                signal recognizedText(string text)
                function requestClose() { ++closeRequests }
            }
        )",
                     QUrl());
        std::unique_ptr<QObject> shell(stub.create());
        QVERIFY2(shell, qPrintable(stub.errorString()));
        const QUrl source(QStringLiteral("qrc:/qml/StandaloneNoteWindow.qml"));
        auto      *component = new QQmlComponent(view.engine(), source, &view);
        auto      *root      = qobject_cast<QQuickItem *>(component->createWithInitialProperties(
            { { QStringLiteral("noteEditor"), QVariant::fromValue(&editor) },
              { QStringLiteral("desktopEditorPlatform"), QVariant::fromValue(&platform) },
              { QStringLiteral("desktopNoteActions"), QVariant::fromValue<QObject *>(nullptr) },
              { QStringLiteral("desktopSpeech"), QVariant::fromValue(shell.get()) },
              { QStringLiteral("standaloneHost"), QVariant::fromValue(shell.get()) } }));
        QVERIFY2(root, qPrintable(component->errorString()));
        view.setContent(source, component, root);
        view.resize(750, 700);
        view.show();
        QQuickItem *media = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QQmlComponent playbackComponent(view.engine());
        playbackComponent.setData(R"(
            import QtQml
            QtObject {
                property bool available: true
                property string currentSourceUri: "anykeep-media:/missing/escape.mp4"
                property bool hasVideoFrame: false
                property bool playing: false
                property bool loading: false
                property bool seeking: false
                property real duration: 0
                property real position: 0
                function attachVideoOutput(output) {}
                function detachVideoOutput(output) {}
            }
        )",
                                  QUrl());
        std::unique_ptr<QObject> playback(playbackComponent.create());
        QVERIFY(playback);
        media->setProperty("playback", QVariant::fromValue(playback.get()));
        auto *loader = quickItemByName(root, QStringLiteral("mediaVideoOutputLoader-2"));
        QVERIFY(loader);
        QTRY_COMPARE(loader->property("status").toInt(), 1);
        QVERIFY(QMetaObject::invokeMethod(media, "openVideoFullScreen"));
        QQuickWindow *fullScreen = nullptr;
        QTRY_VERIFY(([&] {
            for (auto *candidate : QGuiApplication::allWindows()) {
                if (candidate->objectName() == QLatin1String("mediaFullScreenWindow") && candidate->isVisible()) {
                    fullScreen = qobject_cast<QQuickWindow *>(candidate);
                    return true;
                }
            }
            return false;
        })());
        QTRY_VERIFY(fullScreen->isActive());
        // A visible fullscreen window must not intercept Escape in a different
        // active window. Its shortcut becomes eligible again on reactivation.
        QQuickView other;
        auto      *otherComponent = new QQmlComponent(other.engine(), &other);
        otherComponent->setData(R"(
            import QtQuick
            Item {
                property int cancellations: 0
                Shortcut {
                    sequences: [StandardKey.Cancel]
                    context: Qt.WindowShortcut
                    onActivated: ++cancellations
                }
            }
        )",
                                QUrl());
        auto *otherRoot = qobject_cast<QQuickItem *>(otherComponent->create());
        QVERIFY2(otherRoot, qPrintable(otherComponent->errorString()));
        other.setContent(QUrl(), otherComponent, otherRoot);
        other.resize(200, 160);
        other.show();
        other.requestActivate();
        QTRY_VERIFY(other.isActive());
        QTest::keyClick(&other, Qt::Key_Escape);
        QTRY_COMPARE(otherRoot->property("cancellations").toInt(), 1);
        QVERIFY(fullScreen->isVisible());
        QVERIFY(other.close());
        fullScreen->requestActivate();
        QTRY_VERIFY(fullScreen->isActive());
        QTest::keyClick(fullScreen, Qt::Key_Escape);
        QTRY_VERIFY(!fullScreen->isVisible());
        QCOMPARE(shell->property("closeRequests").toInt(), 0);
        view.requestActivate();
        QTRY_VERIFY(view.isActive());
        QTest::keyClick(&view, Qt::Key_Escape);
        QTRY_COMPARE(shell->property("closeRequests").toInt(), 1);
        media->setProperty("playback", QVariant::fromValue<QObject *>(nullptr));
        view.setSource(QUrl());
    }

    void arrowsVisitAdjacentImagesAudioAndAttachments()
    {
        auto note = plainNote();
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(2, QStringLiteral("missing.wav"), QStringLiteral("Audio"),
                                    QStringLiteral("audio/wav"));
        editor.model()->insertMedia(3, QStringLiteral("qrc:/svg/anykeep"), QStringLiteral("Image"),
                                    QStringLiteral("image/png"));
        editor.model()->insertAttachment(4, QStringLiteral("missing.pdf"), QStringLiteral("File"),
                                         QStringLiteral("application/pdf"), 0);
        editor.model()->appendText(QStringLiteral("After attachments"));
        DesktopNoteEditorHost host(&editor);
        host.resize(750, 800);
        host.show();
        auto       *root       = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *audio      = nullptr;
        QQuickItem *image      = nullptr;
        QQuickItem *attachment = nullptr;
        QTRY_VERIFY((audio = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QTRY_VERIFY((image = quickItemByName(root, QStringLiteral("mediaBlockEditor-3"))));
        QTRY_VERIFY((attachment = quickItemByName(root, QStringLiteral("attachmentBlockEditor-4"))));
        QVERIFY(QMetaObject::invokeMethod(audio, "selectAndFocus"));
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(image->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Left);
        QCOMPARE(editor.model()->data(editor.model()->index(3), NoteBlockModel::MediaAlignmentRole).toString(),
                 QStringLiteral("left"));
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(attachment->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(textEditorForBlock(root, 5)->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(attachment, "selectAndFocus"));
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(image->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(audio->hasActiveFocus());
    }

    void textAndMediaArrowsVisitTheSameAdjacentBlocks_data()
    {
        QTest::addColumn<QString>("mediaType");
        QTest::newRow("audio") << QStringLiteral("audio/wav");
        QTest::newRow("video") << QStringLiteral("video/mp4");
        QTest::newRow("image") << QStringLiteral("image/png");
        QTest::newRow("attachment") << QStringLiteral("application/pdf");
    }

    void textAndMediaArrowsVisitTheSameAdjacentBlocks()
    {
        QFETCH(QString, mediaType);
        auto note = plainNote();
        note.setText(QStringLiteral("Before media"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        const bool   attachment = mediaType.startsWith(QLatin1String("application/"));
        const auto   uri        = mediaType.startsWith(QLatin1String("image/"))
            ? QStringLiteral("qrc:/svg/video-x-generic-symbolic.svg")
            : QStringLiteral("anykeep-media:/missing/navigation");
        if (attachment)
            editor.model()->insertAttachment(2, uri, QStringLiteral("File"), mediaType, 0);
        else
            editor.model()->insertMedia(2, uri, QStringLiteral("Media"), mediaType, 0, 64, 48);
        editor.model()->appendText(QStringLiteral("After media"));
        DesktopNoteEditorHost host(&editor);
        host.resize(750, 700);
        host.show();
        auto       *root   = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *before = nullptr;
        QQuickItem *after  = nullptr;
        QQuickItem *media  = nullptr;
        QTRY_VERIFY((before = textEditorForBlock(root, 1)));
        QTRY_VERIFY((after = textEditorForBlock(root, 3)));
        QTRY_VERIFY(
            (media = quickItemByName(
                 root, attachment ? QStringLiteral("attachmentBlockEditor-2") : QStringLiteral("mediaBlockEditor-2"))));
        after->forceActiveFocus();
        after->setProperty("cursorPosition", 0);
        QTRY_VERIFY(after->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(media->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(before->hasActiveFocus());
        QCOMPARE(before->property("cursorPosition").toInt(), before->property("length").toInt());
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(media->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(after->hasActiveFocus());
        QCOMPARE(after->property("cursorPosition").toInt(), 0);
    }

    void downFromFinalMediaCreatesOnlyATemporaryParagraph_data()
    {
        textAndMediaArrowsVisitTheSameAdjacentBlocks_data();
    }

    void downFromFinalMediaCreatesOnlyATemporaryParagraph()
    {
        QFETCH(QString, mediaType);
        auto note = plainNote();
        note.setText(QStringLiteral("Before media"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        const bool   attachment = mediaType.startsWith(QLatin1String("application/"));
        const auto   uri        = mediaType.startsWith(QLatin1String("image/"))
            ? QStringLiteral("qrc:/svg/video-x-generic-symbolic.svg")
            : QStringLiteral("anykeep-media:/missing/navigation");
        if (attachment)
            editor.model()->insertAttachment(2, uri, QStringLiteral("File"), mediaType, 0);
        else
            editor.model()->insertMedia(2, uri, QStringLiteral("Media"), mediaType, 0, 64, 48);
        const auto            originalText = editor.text();
        DesktopNoteEditorHost host(&editor);
        host.resize(750, 700);
        host.show();
        auto       *root  = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *media = nullptr;
        QTRY_VERIFY(
            (media = quickItemByName(
                 root, attachment ? QStringLiteral("attachmentBlockEditor-2") : QStringLiteral("mediaBlockEditor-2"))));
        QVERIFY(QMetaObject::invokeMethod(media, "selectAndFocus"));
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_COMPARE(editor.model()->rowCount(), 4);
        QQuickItem *paragraph = nullptr;
        QTRY_VERIFY((paragraph = textEditorForBlock(root, 3)) && paragraph->hasActiveFocus());
        QVERIFY(editor.model()->isExplicitEmptyTextBlock(3));

        // Leaving the empty typing position discards it; another Down creates
        // a fresh position that becomes ordinary content as soon as we type.
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(media->hasActiveFocus());
        QTRY_COMPARE(editor.model()->rowCount(), 3);
        QCOMPARE(editor.text(), originalText);
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_COMPARE(editor.model()->rowCount(), 4);
        QTRY_VERIFY((paragraph = textEditorForBlock(root, 3)) && paragraph->hasActiveFocus());
        typeKeys(host.quickView(), "Kept paragraph");
        QTRY_COMPARE(editor.model()->blockTextAt(3), QStringLiteral("Kept paragraph"));
        QVERIFY(QMetaObject::invokeMethod(media, "selectAndFocus"));
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(paragraph->hasActiveFocus());
        QCOMPARE(editor.model()->rowCount(), 4);
        QVERIFY(!editor.model()->isExplicitEmptyTextBlock(3));
        QVERIFY(editor.undo());
        QTRY_VERIFY(editor.model()->blockTextAt(3).isEmpty());
        QVERIFY(editor.redo());
        QTRY_COMPARE(editor.model()->blockTextAt(3), QStringLiteral("Kept paragraph"));
    }

    void structuredFieldsAndMediaShareBlockBoundaries_data()
    {
        QTest::addColumn<QString>("markdown");
        QTest::addColumn<bool>("multilineLastField");
        QTest::newRow("code") << QStringLiteral("```txt\nfirst\nlast\n```") << true;
        QTest::newRow("list") << QStringLiteral("- one\n- first  \n  last") << true;
        QTest::newRow("table") << QStringLiteral("| A | B |\n| --- | --- |\n| one | first<br>last |") << true;
        QTest::newRow("heading") << QStringLiteral("## Heading") << false;
        QTest::newRow("quote") << QStringLiteral("> Quote") << false;
    }

    void structuredFieldsAndMediaShareBlockBoundaries()
    {
        QFETCH(QString, markdown);
        QFETCH(bool, multilineLastField);
        auto note = plainNote();
        note.setText(markdown, Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QCOMPARE(editor.model()->rowCount(), 2);
        editor.model()->insertMedia(1, QStringLiteral("anykeep-media:/missing/audio"), QStringLiteral("Audio"),
                                    QStringLiteral("audio/wav"));
        editor.model()->insertAttachment(3, QStringLiteral("anykeep-media:/missing/file"), QStringLiteral("File"),
                                         QStringLiteral("application/pdf"), 0);
        DesktopNoteEditorHost host(&editor);
        host.resize(750, 700);
        host.show();
        auto       *root       = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *audio      = nullptr;
        QQuickItem *attachment = nullptr;
        QTRY_VERIFY((audio = quickItemByName(root, QStringLiteral("mediaBlockEditor-1"))));
        QTRY_VERIFY((attachment = quickItemByName(root, QStringLiteral("attachmentBlockEditor-3"))));
        auto *view = ancestorWithProperty(audio, "currentFindText");
        QVERIFY(view);
        QVariant registeredFields;
        QVERIFY(QMetaObject::invokeMethod(view, "orderedEditors", Q_RETURN_ARG(QVariant, registeredFields)));
        QList<QQuickItem *> fields;
        for (const auto &value : registeredFields.toList()) {
            auto *field = qobject_cast<QQuickItem *>(value.value<QObject *>());
            if (field && field->property("blockIndex").toInt() == 2)
                fields.append(field);
        }
        QVERIFY(!fields.isEmpty());
        auto *first = fields.first();
        auto *last  = fields.last();
        QVERIFY(QMetaObject::invokeMethod(attachment, "selectAndFocus"));
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(last->hasActiveFocus());
        QCOMPARE(last->property("cursorPosition").toInt(), last->property("length").toInt());

        first->forceActiveFocus();
        first->setProperty("cursorPosition", 0);
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(audio->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(first->hasActiveFocus());
        QCOMPARE(first->property("cursorPosition").toInt(), 0);

        last->forceActiveFocus();
        if (multilineLastField) {
            QRectF top;
            QRectF bottom;
            QVERIFY(QMetaObject::invokeMethod(last, "positionToRectangle", Q_RETURN_ARG(QRectF, top), Q_ARG(int, 0)));
            QVERIFY(QMetaObject::invokeMethod(last, "positionToRectangle", Q_RETURN_ARG(QRectF, bottom),
                                              Q_ARG(int, last->property("length").toInt())));
            QVERIFY(bottom.y() > top.y());
            last->setProperty("cursorPosition", 0);
            QTest::keyClick(host.quickView(), Qt::Key_Down);
            QTRY_VERIFY(last->hasActiveFocus());
            QVERIFY(last->property("cursorPosition").toInt() > 0);
        }
        last->setProperty("cursorPosition", last->property("length"));
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(attachment->hasActiveFocus());
    }

    void mediaNavigationWaitsForTheAdjacentBlockOutsideTheDelegateCache_data()
    {
        QTest::addColumn<QString>("afterBlock");
        QTest::newRow("paragraph") << QStringLiteral("After tall video");
        QTest::newRow("list") << QStringLiteral("- first item\n- last item");
        QTest::newRow("table") << QStringLiteral("| A | B |\n| --- | --- |\n| first | last |");
    }

    void mediaNavigationWaitsForTheAdjacentBlockOutsideTheDelegateCache()
    {
        QFETCH(QString, afterBlock);
        auto note = plainNote();
        note.setText(QStringLiteral("Before tall video\n\n") + afterBlock, Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(2, QStringLiteral("anykeep-media:/missing/tall-video"), QStringLiteral("Video"),
                                    QStringLiteral("video/mp4"), 0, 640, 2560);
        bool                  unrelatedTextFocused = false;
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();
        auto       *root  = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QQuickItem *media = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        auto *view = ancestorWithProperty(media, "currentFindText");
        QVERIFY(view);
        view->setProperty("cacheBuffer", 0);
        QVERIFY(QMetaObject::invokeMethod(media, "selectAndFocus"));
        QTRY_VERIFY(media->hasActiveFocus());
        const auto firstTargetEditor = [root]() -> QQuickItem * {
            for (auto *field : textEditors(root))
                if (field->property("blockIndex").toInt() == 3 && field->property("listItemIndex").toInt() <= 0
                    && field->property("tableCellIndex").toInt() <= 0)
                    return field;
            return nullptr;
        };
        QTRY_VERIFY(!firstTargetEditor());
        // Qt 6.4 detaches the cached editors before running their destruction
        // handlers. Their stale registry entries must not satisfy navigation.
        const QVariant address
            = QVariantMap { { QStringLiteral("blockIndex"), 3 }, { QStringLiteral("blockBoundary"), true } };
        QVariant resolved;
        QVERIFY(QMetaObject::invokeMethod(view, "editorForAddress", Q_RETURN_ARG(QVariant, resolved),
                                          Q_ARG(QVariant, address), Q_ARG(QVariant, QVariant())));
        const auto *resolvedObject
            = resolved.canConvert<QJSValue>() ? resolved.value<QJSValue>().toQObject() : resolved.value<QObject *>();
        QVERIFY(!resolvedObject);
        for (auto *field : textEditors(root)) {
            connect(field, &QQuickItem::activeFocusChanged, &host, [field, &unrelatedTextFocused] {
                if (field->hasActiveFocus() && field->property("blockIndex").toInt() != 3)
                    unrelatedTextFocused = true;
            });
        }
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QQuickItem *after = nullptr;
        QTRY_VERIFY((after = firstTargetEditor()) && after->hasActiveFocus());
        QVERIFY(!unrelatedTextFocused);
        QCOMPARE(after->property("cursorPosition").toInt(), 0);
    }

    void blockBoundaryFocusWaitsForTheModelField_data()
    {
        QTest::addColumn<QString>("markdown");
        QTest::newRow("list") << QStringLiteral("- first\n- last");
        QTest::newRow("table") << QStringLiteral("| A | B |\n| --- | --- |\n| first | last |");
    }

    void blockBoundaryFocusWaitsForTheModelField()
    {
        QFETCH(QString, markdown);
        auto note = plainNote();
        note.setText(markdown, Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(650, 500);
        host.show();
        auto *root  = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        auto *view = ancestorWithProperty(title, "currentFindText");
        QVERIFY(view);
        QVariant registeredFields;
        QVERIFY(QMetaObject::invokeMethod(view, "orderedEditors", Q_RETURN_ARG(QVariant, registeredFields)));
        QList<QQuickItem *> fields;
        for (const auto &value : registeredFields.toList()) {
            auto *field = qobject_cast<QQuickItem *>(value.value<QObject *>());
            if (field && field->property("blockIndex").toInt() == 1)
                fields.append(field);
        }
        QVERIFY(fields.size() >= 2);
        auto *first = fields.first();
        auto *last  = fields.last();
        title->forceActiveFocus();
        QTRY_VERIFY(title->hasActiveFocus());
        // Model changes can add a field before its delegate registers. Keep
        // the preceding fields resident to reproduce that intermediate state.
        QVERIFY(
            QMetaObject::invokeMethod(view, "unregisterEditor", Q_ARG(QVariant, QVariant::fromValue<QObject *>(last))));
        QVERIFY(QMetaObject::invokeMethod(view, "focusBlock", Q_ARG(QVariant, 1), Q_ARG(QVariant, true),
                                          Q_ARG(QVariant, -1)));
        QVariant completed;
        QVERIFY(QMetaObject::invokeMethod(view, "tryPendingEditorFocus", Q_RETURN_ARG(QVariant, completed),
                                          Q_ARG(QVariant, QVariant())));
        QVERIFY(!completed.toBool());
        QVERIFY(!first->hasActiveFocus());
        QVERIFY(
            QMetaObject::invokeMethod(view, "registerEditor", Q_ARG(QVariant, QVariant::fromValue<QObject *>(last))));
        QTRY_VERIFY(last->hasActiveFocus());
        QCOMPARE(last->property("cursorPosition").toInt(), last->property("length").toInt());
    }

    void videoWithoutPosterUsesCardPlaceholderAndMetadataAspect()
    {
        const QString glyphAsset = QStringLiteral("video-x-generic-symbolic.svg");
        QVERIFY(QFile::exists(QStringLiteral(":/svg/") + glyphAsset));

        // The descriptor dimensions determine the *frame* geometry. The
        // transport occupies additional space inside the same bordered card.
        for (const QSize dimensions : { QSize(0, 0), QSize(640, 480) }) {
            Note note(new NoteData(nullptr));
            note.setTitle(QStringLiteral("Video"));
            note.setText(QStringLiteral("Body"), Note::Markdown);
            DraftManager drafts(std::make_unique<MemoryDraftStore>());
            NoteEditor   editor(note, drafts);
            editor.model()->insertMedia(editor.model()->rowCount(), QStringLiteral("anykeep-media:/missing/clip.mp4"),
                                        QStringLiteral("Remote video"), QStringLiteral("video/mp4"), 10000,
                                        dimensions.width(), dimensions.height());
            DesktopNoteEditorHost host(&editor);
            host.resize(700, 700);
            host.show();
            auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
            QVERIFY(root);

            QQuickItem *media     = nullptr;
            QQuickItem *card      = nullptr;
            QQuickItem *frame     = nullptr;
            QQuickItem *transport = nullptr;
            QQuickItem *hitLayer  = nullptr;
            QQuickItem *glyph     = nullptr;
            QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
            QTRY_VERIFY((card = quickItemByName(root, QStringLiteral("mediaVideoCard-2"))));
            QTRY_VERIFY((frame = quickItemByName(root, QStringLiteral("mediaVideoFrame-2"))));
            QTRY_VERIFY((transport = quickItemByName(root, QStringLiteral("mediaCard-2"))));
            QTRY_VERIFY((hitLayer = quickItemByName(root, QStringLiteral("mediaVisualHitLayer-2"))));
            QTRY_VERIFY((glyph = quickItemByName(root, QStringLiteral("mediaVideoPlaceholderGlyph-2"))));

            const qreal expected = dimensions.width() ? qreal(dimensions.height()) / dimensions.width() : 9.0 / 16;
            QVERIFY(qAbs(media->property("visualAspect").toDouble() - expected) < 0.001);
            QVERIFY(card->isVisible());
            QCOMPARE(frame->parentItem(), card);
            QCOMPARE(transport->parentItem(), card);
            QCOMPARE(hitLayer->parentItem(), media);
            QVERIFY(card->property("clip").toBool());
            QVERIFY(card->property("radius").toReal() > 0.0);
            QVERIFY(qAbs(frame->height() - media->property("displayWidth").toDouble() * expected) < 1.0);
            QVERIFY(qAbs(card->height() - frame->height() - transport->height() - 2.0) < 1.0);
            QVERIFY(qAbs(frame->y() + frame->height() - transport->y()) < 1.0);
            // Editor gestures end exactly where playback controls begin.
            auto *titleOverlay = quickItemByName(root, QStringLiteral("mediaVideoTitleOverlay-2"));
            QVERIFY(titleOverlay);
            QVERIFY(qAbs(hitLayer->height() + titleOverlay->y() + titleOverlay->height() + 4 - frame->height()) < 1.0);
            QVERIFY(qAbs(hitLayer->y() + hitLayer->height() - (card->y() + transport->y())) < 1.0);
            QVERIFY(qAbs(frame->width() - card->width() + 2.0) < 1.0);
            QVERIFY(!quickItemByName(root, QStringLiteral("mediaVideoOutline-2")));
            QCOMPARE(glyph->property("fallbackName").toString(), glyphAsset);
            QCOMPARE(glyph->property("pixelSize").toInt(), 64);
            QVERIFY(glyph->property("iconSource").toUrl().toString().contains(glyphAsset));
            QVERIFY(!glyph->childItems().isEmpty());
            QTRY_COMPARE(glyph->childItems().first()->property("status").toInt(), 1);
        }
    }

    void audioControlsDoNotInstantiateVideoCard()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Audio"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(editor.model()->rowCount(), QStringLiteral("anykeep-media:/missing/clip.ogg"),
                                    QStringLiteral("Audio clip"), QStringLiteral("audio/ogg"), 8000);

        DesktopNoteEditorHost host(&editor);
        host.resize(700, 700);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *media     = nullptr;
        QQuickItem *transport = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QTRY_VERIFY((transport = quickItemByName(root, QStringLiteral("mediaCard-2"))));
        QVERIFY(transport->isVisible());
        QVERIFY(!quickItemByName(root, QStringLiteral("mediaVideoCard-2")));
        QVERIFY(!quickItemByName(root, QStringLiteral("mediaVideoFrame-2")));
        QVERIFY(qAbs(transport->height() - media->property("displayHeight").toDouble()) < 1.0);
        QVERIFY(quickItemByName(root, QStringLiteral("mediaPlaybackGlyph-2")));
    }

    void audioPlayerAndTranscriptHaveIndependentNonOverlappingBounds()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Recording"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager  drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor    editor(note, drafts);
        const int     row          = editor.model()->rowCount();
        const QString longFilename = QStringLiteral(
            "long_filename_which_does_not_fit_the_screen_and_must_remain_editable_without_ellipsis.ogg");
        editor.model()->insertMedia(row, QStringLiteral("anykeep-media:/missing/") + longFilename, QString(),
                                    QStringLiteral("audio/ogg"), 21000);
        const QString transcript = QStringLiteral("This transcription must wrap onto multiple lines without escaping "
                                                  "the upper border of the read-only transcript card. "
                                                  "It must still fit the document after the software keyboard "
                                                  "changes the viewport and after an additional very long word "
                                                  "is inserted into the transcript.");
        QVERIFY(editor.model()->setMediaTranscript(row, transcript));

        DesktopNoteEditorHost host(&editor);
        host.resize(360, 680);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);

        // The production desktop editor uses the same two-row audio card as
        // touch mode, with its natural height keeping the transcript below it.
        QQuickItem *media     = nullptr;
        QQuickItem *transport = nullptr;
        QQuickItem *title     = nullptr;
        QQuickItem *play      = nullptr;
        QQuickItem *actions   = nullptr;
        QQuickItem *panel     = nullptr;
        QQuickItem *text      = nullptr;
        QTRY_VERIFY((media = quickItemByName(root, QStringLiteral("mediaBlockEditor-%1").arg(row))));
        QTRY_VERIFY((transport = quickItemByName(root, QStringLiteral("mediaCard-%1").arg(row))));
        QTRY_VERIFY((title = quickItemByName(root, QStringLiteral("mediaInlineTitle-%1").arg(row))));
        QTRY_VERIFY((play = quickItemByName(root, QStringLiteral("mediaPlaybackButton-%1").arg(row))));
        QTRY_VERIFY((actions = quickItemByName(root, QStringLiteral("mediaActionsButton-%1").arg(row))));
        QQuickItem *controls = nullptr;
        QTRY_VERIFY((controls = quickItemByName(root, QStringLiteral("mediaTransportRow-%1").arg(row))));
        QVERIFY(quickItemByName(root, QStringLiteral("mediaAudioHeader-%1").arg(row)));
        QVERIFY(!transport->property("touchMode").toBool());
        QTRY_VERIFY(qAbs(transport->height() - transport->implicitHeight()) < 0.5);
        QTRY_VERIFY(title->mapToItem(transport, QPointF(0, title->height())).y()
                    < controls->mapToItem(transport, QPointF()).y());
        QCOMPARE(title->property("text").toString(), longFilename);
        QVERIFY(title->property("contentWidth").toReal() > title->width());
        QVERIFY(title->property("autoScroll").toBool());
        QVERIFY(title->property("clip").toBool());
        QVERIFY(title->property("readOnly").toBool());
        QVERIFY(title->height() >= title->property("implicitHeight").toReal() - 0.5);
        QVERIFY(play->mapToItem(transport, QPointF()).x() < title->mapToItem(transport, QPointF()).x());
        QVERIFY(title->mapToItem(transport, QPointF(title->width(), 0)).x()
                < actions->mapToItem(transport, QPointF()).x());

        QVERIFY(media->setProperty("transcriptExpanded", true));
        QTRY_VERIFY((panel = quickItemByName(root, QStringLiteral("mediaTranscriptPanel-%1").arg(row))));
        QTRY_VERIFY((text = quickItemByName(root, QStringLiteral("mediaTranscriptText-%1").arg(row))));
        QTRY_VERIFY(panel->isVisible() && panel->height() > 50);
        const QPointF panelTop = panel->mapToItem(media, QPointF());
        QVERIFY(panelTop.y() >= transport->y() + transport->height() + 4);
        const QPointF textTop = text->mapToItem(panel, QPointF());
        QVERIFY(textTop.x() >= 8);
        QVERIFY(textTop.y() >= 8);
        QVERIFY(text->property("contentHeight").toReal() > 30);
        QVERIFY(textTop.y() + text->height() <= panel->height() - 8 + 1.0);
        QVERIFY(panelTop.y() + panel->height() <= media->implicitHeight() + 1.0);

        // The inherited title field stays editable and restores its filename
        // fallback only when an empty editing transaction has finished.
        auto *quick = host.quickView();
        QTest::mouseClick(quick, Qt::LeftButton, Qt::NoModifier,
                          title->mapToScene(QPointF(title->width() / 2, title->height() / 2)).toPoint());
        QTRY_VERIFY(title->hasActiveFocus());
        QVERIFY(!title->property("readOnly").toBool());
        QVERIFY(QMetaObject::invokeMethod(title, "selectAll"));
        QTest::keyClick(quick, Qt::Key_Backspace);
        QTRY_COMPARE(title->property("text").toString(), QString());
        QCOMPARE(editor.model()->data(editor.model()->index(row), NoteBlockModel::AltRole).toString(), QString());
        QTest::keyClick(quick, Qt::Key_Return);
        QTRY_COMPARE(title->property("text").toString(), longFilename);
    }

    void audioRowsKeepConsistentInsetsAndActionSpacing_data()
    {
        QTest::addColumn<int>("viewportWidth");
        QTest::addColumn<bool>("canTranscribe");
        QTest::addColumn<bool>("syncAvailable");
        QTest::addColumn<bool>("touchMode");
        for (const bool touch : { false, true }) {
            for (const int width : { 320, 390, 520 }) {
                for (const bool transcription : { false, true }) {
                    for (const bool sync : { false, true }) {
                        const QByteArray name = QStringLiteral("%1-%2-stt%3-sync%4")
                                                    .arg(touch ? "touch" : "desktop")
                                                    .arg(width)
                                                    .arg(transcription)
                                                    .arg(sync)
                                                    .toLatin1();
                        QTest::newRow(name.constData()) << width << transcription << sync << touch;
                    }
                }
            }
        }
    }

    void audioRowsKeepConsistentInsetsAndActionSpacing()
    {
        QFETCH(int, viewportWidth);
        QFETCH(bool, canTranscribe);
        QFETCH(bool, syncAvailable);
        QFETCH(bool, touchMode);
        QQuickView quick;
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(viewportWidth, 200);
        installThemedIconImageProvider(quick.engine());

        const QString fixture = QFINDTESTDATA("qml/MediaTransportHarness.qml");
        QVERIFY2(!fixture.isEmpty(), "Shared media QML fixture is missing");
        const QUrl url = QUrl::fromLocalFile(fixture);
        QString    error;
        QVERIFY2(loadQuickFixture(&quick, url, { { QStringLiteral("touchMode"), touchMode } }, &error),
                 qPrintable(error));
        quick.show();
        auto *root = qobject_cast<QQuickItem *>(quick.rootObject());
        QVERIFY(root);

        QQuickItem *transport  = nullptr;
        QQuickItem *header     = nullptr;
        QQuickItem *slider     = nullptr;
        QQuickItem *sync       = nullptr;
        QQuickItem *transcribe = nullptr;
        QQuickItem *title      = nullptr;
        QQuickItem *time       = nullptr;
        QQuickItem *row        = nullptr;
        QQuickItem *actions    = nullptr;
        QQuickItem *play       = nullptr;
        QTRY_VERIFY((transport = quickItemByName(root, QStringLiteral("mediaLayoutUnderTest"))));
        QTRY_VERIFY((header = quickItemByName(root, QStringLiteral("mediaAudioHeader-23"))));
        QTRY_VERIFY((slider = quickItemByName(root, QStringLiteral("mediaSeekSlider-23"))));
        QTRY_VERIFY((sync = quickItemByName(root, QStringLiteral("mediaAudioSync-23"))));
        QTRY_VERIFY((transcribe = quickItemByName(root, QStringLiteral("mediaTranscriptionButton-23"))));
        QVERIFY(root->setProperty("canTranscribe", canTranscribe));
        QVERIFY(root->setProperty("syncStatus",
                                  QVariantMap { { QStringLiteral("valid"), syncAvailable },
                                                { QStringLiteral("progress"), 1 },
                                                { QStringLiteral("state"), 3 } }));
        QTRY_VERIFY((title = quickItemByName(root, QStringLiteral("mediaInlineTitle-23"))));
        QTRY_VERIFY((time = quickItemByName(root, QStringLiteral("mediaAudioTime-23"))));
        QTRY_VERIFY((row = quickItemByName(root, QStringLiteral("mediaTransportRow-23"))));
        QTRY_VERIFY((actions = quickItemByName(root, QStringLiteral("mediaActionsButton-23"))));
        QTRY_VERIFY((play = quickItemByName(root, QStringLiteral("mediaPlaybackButton-23"))));
        QTRY_VERIFY(transport->height()
                    >= header->height() + row->height() + 2 * transport->property("contentInset").toReal());
        QCOMPARE(title->property("text").toString(),
                 QStringLiteral("long_audio_filename_that_overflows_the_title_field.ogg"));
        QVERIFY(title->property("autoScroll").toBool());
        QVERIFY(title->height() >= title->implicitHeight() - 0.5);
        QCOMPARE(time->property("text").toString(), QStringLiteral("0:00 / 0:21"));
        const qreal minimumTarget = touchMode ? 48 : 32;
        QVERIFY(play->height() >= minimumTarget);
        QVERIFY(play->width() >= minimumTarget);
        QVERIFY(actions->height() >= minimumTarget);
        QVERIFY(actions->width() >= minimumTarget);
        QVERIFY(slider->height() >= minimumTarget);

        // Header text uses the content edges of the outer buttons, rather
        // than sitting against the card while the button glyphs are padded.
        QTRY_VERIFY(qAbs(title->mapToItem(transport, QPointF()).x()
                         - (play->mapToItem(transport, QPointF()).x() + play->property("leftPadding").toReal()))
                    <= 1.0);
        QTRY_VERIFY(qAbs(time->mapToItem(transport, QPointF(time->width(), 0)).x()
                         - (actions->mapToItem(transport, QPointF(actions->width(), 0)).x()
                            - actions->property("rightPadding").toReal()))
                    <= 1.0);
        QCOMPARE(transcribe->isVisible(), canTranscribe);
        QCOMPARE(sync->isVisible(), syncAvailable);
        QList<QQuickItem *> visibleControls { play, slider };
        if (syncAvailable)
            visibleControls.append(sync);
        if (canTranscribe)
            visibleControls.append(transcribe);
        visibleControls.append(actions);
        for (int index = 1; index < visibleControls.size(); ++index) {
            const auto *previous = visibleControls.at(index - 1);
            const auto *next     = visibleControls.at(index);
            QTRY_VERIFY(qAbs(next->mapToItem(row, QPointF()).x()
                             - previous->mapToItem(row, QPointF(previous->width(), 0)).x()
                             - row->property("spacing").toReal())
                        <= 1.0);
        }
        QVERIFY(slider->width() > 0);
        QVERIFY(title->width() > 0);
        QVERIFY(time->mapToItem(header, QPointF()).x() >= title->width());

        // A longer duration must only shorten the title in the header. It
        // must not reserve a wider grid column beside STT and shrink seeking.
        const qreal titleWidth = title->width();
        const qreal seekWidth  = slider->width();
        const qreal menuLeft   = actions->mapToItem(transport, QPointF()).x();
        QVERIFY(root->setProperty("knownDuration", 360000000));
        QTRY_COMPARE(time->property("text").toString(), QStringLiteral("0:00 / 6000:00"));
        QTRY_VERIFY(title->width() < titleWidth);
        QVERIFY(qAbs(slider->width() - seekWidth) <= 1.0);
        QTRY_VERIFY(qAbs(actions->mapToItem(transport, QPointF()).x() - menuLeft) <= 1.0);
        const qreal titleBottom = title->mapToItem(transport, QPointF(0, title->height())).y();
        const qreal controlTop  = row->mapToItem(transport, QPointF()).y();
        QVERIFY(titleBottom + (touchMode ? 8 : 2) <= controlTop);

        // Large fonts grow the shared title row without clipping glyphs or
        // overlapping the transport on either platform.
        QFont largeFont = title->property("font").value<QFont>();
        largeFont.setPixelSize(44);
        QVERIFY(title->setProperty("font", QVariant::fromValue(largeFont)));
        QTRY_VERIFY(title->height() >= title->implicitHeight() - 0.5);
        QTRY_VERIFY(title->mapToItem(transport, QPointF(0, title->height())).y() + (touchMode ? 8 : 2)
                    <= row->mapToItem(transport, QPointF()).y());
        QVERIFY(transport->height() >= title->height() + row->height() + 8);
    }

    void videoTransportUsesTheSharedSingleRow_data()
    {
        QTest::addColumn<bool>("touchMode");
        QTest::addColumn<bool>("detachedAvailable");
        QTest::addColumn<int>("viewportWidth");
        for (const bool touch : { false, true }) {
            for (const bool detached : { false, true }) {
                for (const int width : { 320, 520 }) {
                    const QByteArray name = QStringLiteral("%1-window%2-%3")
                                                .arg(touch ? "touch" : "desktop")
                                                .arg(detached)
                                                .arg(width)
                                                .toLatin1();
                    QTest::newRow(name.constData()) << touch << detached << width;
                }
            }
        }
    }

    void videoTransportUsesTheSharedSingleRow()
    {
        QFETCH(bool, touchMode);
        QFETCH(bool, detachedAvailable);
        QFETCH(int, viewportWidth);
        QQuickView quick;
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(viewportWidth, 200);
        installThemedIconImageProvider(quick.engine());
        const QString fixture = QFINDTESTDATA("qml/MediaTransportHarness.qml");
        QVERIFY(!fixture.isEmpty());
        QString error;
        QVERIFY2(loadQuickFixture(&quick, QUrl::fromLocalFile(fixture),
                                  { { QStringLiteral("touchMode"), touchMode },
                                    { QStringLiteral("audioMode"), false },
                                    { QStringLiteral("detachedAvailable"), detachedAvailable } },
                                  &error),
                 qPrintable(error));
        quick.show();
        auto *root = qobject_cast<QQuickItem *>(quick.rootObject());
        QVERIFY(root);
        auto *transport  = quickItemByName(root, QStringLiteral("mediaLayoutUnderTest"));
        auto *header     = quickItemByName(root, QStringLiteral("mediaAudioHeader-23"));
        auto *row        = quickItemByName(root, QStringLiteral("mediaTransportRow-23"));
        auto *time       = quickItemByName(root, QStringLiteral("mediaVideoTime-23"));
        auto *stt        = quickItemByName(root, QStringLiteral("mediaTranscriptionButton-23"));
        auto *sync       = quickItemByName(root, QStringLiteral("mediaAudioSync-23"));
        auto *fullscreen = quickItemByName(root, QStringLiteral("mediaFullscreenButton-23"));
        auto *detach     = quickItemByName(root, QStringLiteral("mediaSeparateWindowButton-23"));
        auto *slider     = quickItemByName(root, QStringLiteral("mediaSeekSlider-23"));
        QVERIFY(transport && header && row && time && stt && sync && fullscreen && detach && slider);
        QVERIFY(!header->isVisible());
        QVERIFY(!stt->isVisible());
        QVERIFY(!sync->isVisible());
        QVERIFY(!quickItemByName(root, QStringLiteral("mediaInlineTitle-23")));
        QVERIFY(fullscreen->isVisible());
        QCOMPARE(detach->isVisible(), detachedAvailable);
        QCOMPARE(time->property("text").toString(), QStringLiteral("0:00 / 0:21"));
        QTRY_VERIFY(qAbs(transport->height() - row->height() - 2 * transport->property("contentInset").toReal()) <= 1);
        QVERIFY(slider->width() > 0);
        for (const QString &name :
             { QStringLiteral("mediaPlaybackButton-23"), QStringLiteral("mediaSeekSlider-23"),
               QStringLiteral("mediaFullscreenButton-23"), QStringLiteral("mediaActionsButton-23") }) {
            auto *control = quickItemByName(root, name);
            QVERIFY(control);
            const QPointF top = control->mapToItem(transport, QPointF());
            QVERIFY(top.x() >= 0 && top.y() >= 0);
            QVERIFY(top.x() + control->width() <= transport->width() + 1);
            QVERIFY(top.y() + control->height() <= transport->height() + 1);
            QVERIFY(control->height() >= (touchMode ? 48 : 32));
        }
    }

    void mediaControlIconsAreBundledAndRenderWithoutUnicodeGlyphs()
    {
        // Android fonts may lack the play/pause, fullscreen, overflow and
        // reset symbols. Use packaged SVGs instead of Unicode text.
        for (const QString &name :
             { QStringLiteral("media-playback-start-symbolic.svg"), QStringLiteral("media-playback-pause-symbolic.svg"),
               QStringLiteral("view-fullscreen-symbolic.svg"), QStringLiteral("view-more-vertical-symbolic.svg"),
               QStringLiteral("view-refresh-symbolic.svg") }) {
            QVERIFY2(QFile::exists(QStringLiteral(":/svg/") + name), qPrintable(name));
        }

        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Media"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(editor.model()->rowCount(), QStringLiteral("qrc:/svg/anykeep"),
                                    QStringLiteral("Video"), QStringLiteral("video/mp4"), 4000);

        DesktopNoteEditorHost host(&editor);
        host.resize(670, 700);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QTRY_VERIFY(quickItemByName(root, QStringLiteral("mediaBlockEditor-2")));

        const QStringList names {
            QStringLiteral("mediaPlaybackGlyph-2"),
            QStringLiteral("mediaFullscreenGlyph-2"),
            QStringLiteral("mediaActionsGlyph-2"),
            QStringLiteral("mediaResetPresentationGlyph-2"),
        };
        const QStringList assets {
            QStringLiteral("media-playback-start-symbolic.svg"),
            QStringLiteral("view-fullscreen-symbolic.svg"),
            QStringLiteral("view-more-vertical-symbolic.svg"),
            QStringLiteral("view-refresh-symbolic.svg"),
        };
        for (int i = 0; i < names.size(); ++i) {
            QQuickItem *glyph = nullptr;
            QTRY_VERIFY((glyph = quickItemByName(root, names.at(i))));
            const auto source = glyph->property("iconSource").toUrl().toString();
            QVERIFY2(source.startsWith(QStringLiteral("image://anykeepicons/")), qPrintable(source));
            QVERIFY2(source.contains(assets.at(i)), qPrintable(source));
            QVERIFY(!glyph->childItems().isEmpty());
            // QML Image.Ready is 1. Validate SVG rendering, not only resource inclusion.
            QTRY_COMPARE(glyph->childItems().first()->property("status").toInt(), 1);
        }

        // Verify the pause glyph is also resolvable when playback switches.
        QQuickItem *playbackGlyph = quickItemByName(root, QStringLiteral("mediaPlaybackGlyph-2"));
        QVERIFY(playbackGlyph);
        QVERIFY(playbackGlyph->setProperty("fallbackName", QStringLiteral("media-playback-pause-symbolic.svg")));
        QTRY_VERIFY(playbackGlyph->property("iconSource")
                        .toUrl()
                        .toString()
                        .contains(QStringLiteral("media-playback-pause-symbolic.svg")));
        QTRY_COMPARE(playbackGlyph->childItems().first()->property("status").toInt(), 1);
    }

    void mediaSyncIndicatorRendersWaitingTransferErrorAndCompletion()
    {
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(plainNote(), drafts);
        DesktopNoteEditorHost host(&editor);
        auto                 *quick = host.quickView();
        QVERIFY(quick);
        QQmlComponent component(quick->engine(), QUrl(QStringLiteral("qrc:/qml/editor/MediaSyncIndicator.qml")));
        QTRY_COMPARE(component.status(), QQmlComponent::Ready);
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *item = qobject_cast<QQuickItem *>(object.get());
        QVERIFY(item);

        item->setWidth(26);
        item->setHeight(26);
        for (int state : { 0, 1, 2, 3 }) {
            QVERIFY(item->setProperty("syncState", state));
            QVERIFY(item->setProperty("progress", 0.625));
            const QString status = item->property("statusText").toString();
            QVERIFY(!status.isEmpty());
            QVERIFY(!status.contains(QStringLiteral("%")));
            QVERIFY(!status.contains(QStringLiteral("bytes")));
            QCOMPARE(item->property("fraction").toDouble(), state == 3 ? 1.0 : 0.625);
            QCOMPARE(item->property("syncState").toInt(), state);
        }
        QVERIFY(item->setProperty("noteWide", true));
        QVERIFY(item->property("statusText").toString().contains(QStringLiteral("Note")));
    }

    void mediaSyncIsPlacedInVisualAudioAndNoteToolbar()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Media sync"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        DraftManager   drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor     editor(note, drafts);
        MediaReference picture, recording;
        picture.id             = QUuid::createUuid();
        picture.portableName   = QStringLiteral("image.png");
        picture.mediaType      = QStringLiteral("image/png");
        picture.size           = 100;
        recording.id           = QUuid::createUuid();
        recording.portableName = QStringLiteral("audio.m4a");
        recording.mediaType    = QStringLiteral("audio/mp4");
        recording.size         = 1000;
        editor.setMedia({ picture, recording });
        editor.model()->insertMedia(editor.model()->rowCount(), picture.uri(), QStringLiteral("Image"),
                                    picture.mediaType);
        editor.model()->insertMedia(editor.model()->rowCount(), recording.uri(), QStringLiteral("Audio"),
                                    recording.mediaType, 4000);

        DesktopNoteEditorHost host(&editor);
        host.resize(700, 700);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QTRY_VERIFY(quickItemByName(root, QStringLiteral("noteMediaSyncDesktop")));
        QTRY_VERIFY(quickItemByName(root, QStringLiteral("mediaVisualSync-2")));
        QTRY_VERIFY(quickItemByName(root, QStringLiteral("mediaAudioSync-3")));
        // No image bytes are available yet. A visible waiting/error placeholder
        // must explain why the image area is blank instead of disappearing.
        QQuickItem *missingImage = nullptr;
        QTRY_VERIFY((missingImage = quickItemByName(root, QStringLiteral("imageSyncPlaceholder-2"))));
        QTRY_VERIFY(missingImage->isVisible());
        auto *placeholderState = quickItemByName(root, QStringLiteral("imageSyncPlaceholderStatus-2"));
        QVERIFY(placeholderState);
        QVERIFY(placeholderState->property("syncState").toInt() != 3);
        const auto *noteSync = quickItemByName(root, QStringLiteral("noteMediaSyncDesktop"));
        QVERIFY(noteSync->isVisible());
        QVERIFY(noteSync->property("progress").toDouble() < 1.0);
    }

    void favoriteButtonTracksBackendAcrossRepeatedClicks()
    {
        FavoriteEditorStorage storage;
        Note                  note(new NoteData(&storage));
        note.setId(QStringLiteral("favorite-note"));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Body"), Note::PlainText);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 420);
        host.show();
        auto *button
            = host.quickView()->rootObject()->findChild<QQuickItem *>(QStringLiteral("editorFavoriteButton"));
        QVERIFY(button);
        QTRY_VERIFY(button->isVisible());
        QTRY_VERIFY(button->property("enabled").toBool());
        QVERIFY(!button->property("checked").toBool());

        const auto center = [button] {
            return button->mapToScene(QPointF(button->width() / 2.0, button->height() / 2.0)).toPoint();
        };
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier, center());
        QTRY_VERIFY(editor.isFavorite());
        QTRY_VERIFY(button->property("checked").toBool());
        QVERIFY(editor.isDirty());

        // An independent second click, not the platform double-click gesture.
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 1);
        QVERIFY(waitForQuickFrame(button));
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier, center());
        QTRY_VERIFY(!editor.isFavorite());
        QTRY_VERIFY(!button->property("checked").toBool());
        QVERIFY(!editor.isDirty());
    }

    void editorFontPreviewUpdatesTextAndHeadings()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("# heading\n\nbody"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title   = nullptr;
        QQuickItem *heading = nullptr;
        QTRY_VERIFY(([&]() {
            title   = textEditorForBlock(root, 0);
            heading = textEditorForBlock(root, 1);
            return title && heading;
        })());
        const QVariant documentProperty = QQmlProperty(title, QStringLiteral("textDocument")).read();
        auto          *quickDocument    = qobject_cast<QQuickTextDocument *>(documentProperty.value<QObject *>());
        QVERIFY(quickDocument);
        QTextCharFormat titleFormat;
        const auto      readTitleFormat = [&]() {
            const QTextBlock block = quickDocument->textDocument()->begin();
            if (!block.isValid() || !block.layout())
                return false;
            for (const auto &range : block.layout()->formats()) {
                if (range.format.foreground().style() == Qt::NoBrush)
                    continue;
                titleFormat = range.format;
                return true;
            }
            return false;
        };

        QFont preview = QGuiApplication::font();
        preview.setPointSizeF(12.0);
        host.platformBackend()->setEditorFont(preview);
        QTRY_VERIFY(qAbs(title->property("font").value<QFont>().pointSizeF() - 12.0) < 0.01);
        // QML Font.pointSize is integral, so the structural scale is applied
        // with the same truncation as the rendered heading font.
        QTRY_VERIFY(qAbs(heading->property("font").value<QFont>().pointSizeF() - 20.0) < 0.01);
        QTRY_VERIFY(readTitleFormat() && qAbs(titleFormat.fontPointSize() - 18.0) < 0.01);

        preview.setPointSizeF(18.0);
        host.platformBackend()->setEditorFont(preview);
        QTRY_VERIFY(qAbs(title->property("font").value<QFont>().pointSizeF() - 18.0) < 0.01);
        QTRY_VERIFY(qAbs(heading->property("font").value<QFont>().pointSizeF() - 30.0) < 0.01);
        QTRY_VERIFY(readTitleFormat() && qAbs(titleFormat.fontPointSize() - 27.0) < 0.01);

        const QColor previewTitleColor(35, 145, 235);
        host.platformBackend()->setTitleHighlightColor(previewTitleColor);
        QTRY_VERIFY(readTitleFormat() && titleFormat.foreground().color() == previewTitleColor);
    }

    void editorFontPreviewUpdatesTableAndCode()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("| first | second |\n| --- | --- |\n| value | value |\n\n"
                                    "```cpp\nint value = 1;\n```"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(620, 420);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Table));
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::CodeBlock));
        QList<QQuickItem *> cells;
        QQuickItem         *code = nullptr;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            code  = textEditorForBlock(root, 2);
            return cells.size() == 4 && code;
        })());

        QFont preview = QGuiApplication::font();
        preview.setPointSizeF(12.0);
        host.platformBackend()->setEditorFont(preview);
        QTRY_VERIFY(qAbs(cells.constFirst()->property("font").value<QFont>().pointSizeF() - 12.0) < 0.01);
        QTRY_VERIFY(qAbs(code->property("font").value<QFont>().pointSizeF() - 12.0) < 0.01);

        preview.setPointSizeF(18.0);
        host.platformBackend()->setEditorFont(preview);
        QTRY_VERIFY(qAbs(cells.constFirst()->property("font").value<QFont>().pointSizeF() - 18.0) < 0.01);
        QTRY_VERIFY(qAbs(code->property("font").value<QFont>().pointSizeF() - 18.0) < 0.01);
    }

    void removingHeadingKeepsCursorInsideCoalescedText()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("before **bold**\n\n## heading\n\nafter"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *heading = nullptr;
        QTRY_VERIFY((heading = textEditorForBlock(root, 2)));
        heading->forceActiveFocus();
        heading->setProperty("cursorPosition", 3);
        QTRY_VERIFY(heading->hasActiveFocus());
        auto *blockEditor = ancestorWithProperty(heading, "currentFindText");
        QVERIFY(blockEditor);

        QVariant converted;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "convertActiveToHeading", Q_RETURN_ARG(QVariant, converted),
                                          Q_ARG(QVariant, 0)));
        QVERIFY(converted.toBool());
        QTRY_COMPARE(editor.model()->rowCount(), 2);

        QQuickItem *text = nullptr;
        QTRY_VERIFY((text = textEditorForBlock(root, 1)));
        QVariant plain;
        QVERIFY(QMetaObject::invokeMethod(text, "currentPlainText", Q_RETURN_ARG(QVariant, plain)));
        const int expectedPosition = plain.toString().indexOf(QStringLiteral("heading")) + 3;
        QVERIFY(expectedPosition >= 3);
        QTRY_COMPARE(text->property("cursorPosition").toInt(), expectedPosition);
    }

    void applyingHeadingAndQuoteKeepsCursorInsideSelectedParagraph()
    {
        const auto verifyConversion = [](bool quote) {
            Note note(new NoteData(nullptr));
            note.setTitle(QStringLiteral("title"));
            note.setText(QStringLiteral("before **bold**\n\ntarget text\n\nafter"), Note::Markdown);
            DraftManager          drafts(std::make_unique<MemoryDraftStore>());
            NoteEditor            editor(note, drafts);
            DesktopNoteEditorHost host(&editor);
            host.resize(520, 360);
            host.show();

            QFont preview = QGuiApplication::font();
            preview.setPointSizeF(12.0);
            host.platformBackend()->setEditorFont(preview);

            auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
            QVERIFY(root);
            QQuickItem *body = nullptr;
            QTRY_VERIFY((body = textEditorForBlock(root, 1)));
            QVariant plain;
            QVERIFY(QMetaObject::invokeMethod(body, "currentPlainText", Q_RETURN_ARG(QVariant, plain)));
            const int targetPosition = plain.toString().indexOf(QStringLiteral("target")) + 3;
            QVERIFY(targetPosition >= 3);
            body->forceActiveFocus();
            body->setProperty("cursorPosition", targetPosition);
            QTRY_VERIFY(body->hasActiveFocus());
            auto *blockEditor = ancestorWithProperty(body, "currentFindText");
            QVERIFY(blockEditor);

            QVariant converted;
            if (quote) {
                QVERIFY(QMetaObject::invokeMethod(blockEditor, "convertActiveToQuote",
                                                  Q_RETURN_ARG(QVariant, converted), Q_ARG(QVariant, true)));
            } else {
                QVERIFY(QMetaObject::invokeMethod(blockEditor, "convertActiveToHeading",
                                                  Q_RETURN_ARG(QVariant, converted), Q_ARG(QVariant, 2)));
            }
            QVERIFY(converted.toBool());
            QTRY_COMPARE(editor.model()->rowCount(), 4);
            QCOMPARE(editor.model()->blockTypeAt(2), int(quote ? NoteBlockModel::BlockQuote : NoteBlockModel::Heading));

            QQuickItem *structured = nullptr;
            QTRY_VERIFY((structured = textEditorForBlock(root, 2)));
            QTRY_VERIFY(structured->hasActiveFocus());
            QTRY_COMPARE(structured->property("cursorPosition").toInt(), 3);
            if (!quote) {
                QTRY_VERIFY(qAbs(structured->property("font").value<QFont>().pointSizeF() - 18.0) < 0.01);
                preview.setPointSizeF(16.0);
                host.platformBackend()->setEditorFont(preview);
                QTRY_VERIFY(qAbs(structured->property("font").value<QFont>().pointSizeF() - 24.0) < 0.01);
            }
        };

        verifyConversion(false);
        verifyConversion(true);
    }

    void blockQuoteConvertsEveryParagraphInTopDownSelection()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("before\n\nfirst selected\n\nsecond selected\n\nthird selected\n\nafter"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QVariant plain;
        QVERIFY(QMetaObject::invokeMethod(body, "currentPlainText", Q_RETURN_ARG(QVariant, plain)));
        const int selectionStart = plain.toString().indexOf(QStringLiteral("first selected"));
        const int selectionEnd
            = plain.toString().indexOf(QStringLiteral("third selected")) + QStringLiteral("third selected").size();
        QVERIFY(selectionStart >= 0);
        QVERIFY(selectionEnd > selectionStart);
        body->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, selectionStart), Q_ARG(int, selectionEnd)));
        QTRY_COMPARE(body->property("cursorPosition").toInt(), selectionEnd);
        auto *blockEditor = ancestorWithProperty(body, "currentFindText");
        QVERIFY(blockEditor);

        auto *toolbarButton = root->findChild<QQuickItem *>(QStringLiteral("editorFolderPickerButton"));
        QVERIFY(toolbarButton);
        toolbarButton->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(!body->hasActiveFocus());

        QVariant converted;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "insertBlockQuoteBlock", Q_RETURN_ARG(QVariant, converted)));
        QVERIFY(converted.toBool());
        QTRY_COMPARE(editor.model()->rowCount(), 4);
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::BlockQuote));
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::TextRole).toString(),
                 QStringLiteral("first selected\n\nsecond selected\n\nthird selected"));

        QQuickItem *quote = nullptr;
        QTRY_VERIFY((quote = textEditorForBlock(root, 2)));
        QTRY_VERIFY(quote->hasActiveFocus());
        QTRY_VERIFY(quote->property("selectedText").toString().contains(QStringLiteral("first selected")));
        QTRY_VERIFY(quote->property("selectedText").toString().contains(QStringLiteral("second selected")));
        QTRY_VERIFY(quote->property("selectedText").toString().contains(QStringLiteral("third selected")));
    }

    void codeToolbarActionCreatesEmptyCodeBlockWithoutSelection()
    {
        const auto verifyBoundary = [](int boundary) {
            Note note(new NoteData(nullptr));
            note.setTitle(QStringLiteral("title"));
            note.setText(QStringLiteral("## first\n\n## second"), Note::Markdown);
            DraftManager          drafts(std::make_unique<MemoryDraftStore>());
            NoteEditor            editor(note, drafts);
            DesktopNoteEditorHost host(&editor);
            host.resize(520, 360);
            host.show();

            auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
            QVERIFY(root);
            QCOMPARE(editor.model()->rowCount(), 3);
            QQuickItem *existing = nullptr;
            QTRY_VERIFY((existing = textEditorForBlock(root, 1)));
            auto *blockEditor = ancestorWithProperty(existing, "currentFindText");
            QVERIFY(blockEditor);
            QVariant inserted;
            QVERIFY(QMetaObject::invokeMethod(blockEditor, "insertParagraphAtBoundary",
                                              Q_RETURN_ARG(QVariant, inserted), Q_ARG(QVariant, boundary)));
            QVERIFY(inserted.toBool());
            QTRY_COMPARE(editor.model()->rowCount(), 4);
            QQuickItem *placeholder = nullptr;
            QTRY_VERIFY((placeholder = textEditorForBlock(root, boundary)));
            QTRY_VERIFY(placeholder->hasActiveFocus());
            auto *toolbarButton = root->findChild<QQuickItem *>(QStringLiteral("editorFolderPickerButton"));
            QVERIFY(toolbarButton);
            toolbarButton->forceActiveFocus(Qt::MouseFocusReason);
            QTRY_VERIFY(!placeholder->hasActiveFocus());
            // Exercise both possible event-loop orders: the command can run
            // before the deferred placeholder cleanup or after it.
            if (boundary == 3 && editor.model()->rowCount() == 4)
                editor.model()->removeBlock(boundary);

            QVariant handled;
            QVERIFY(QMetaObject::invokeMethod(blockEditor, "applyActiveInlineStyle", Q_RETURN_ARG(QVariant, handled),
                                              Q_ARG(QVariant, QStringLiteral("code"))));
            QVERIFY(handled.toBool());
            QTRY_COMPARE(editor.model()->rowCount(), 4);
            QCOMPARE(editor.model()->blockTypeAt(boundary), int(NoteBlockModel::CodeBlock));
            QQuickItem *code = nullptr;
            QTRY_VERIFY((code = textEditorForBlock(root, boundary)));
            QTRY_VERIFY(code->hasActiveFocus());
        };

        verifyBoundary(2);
        verifyBoundary(3);
    }

    void typedCodeFenceReplacesOnlyTheTargetRow_data()
    {
        QTest::addColumn<int>("inputMode");
        QTest::newRow("hardware") << 0;
        QTest::newRow("ime-commit") << 1;
        QTest::newRow("ime-preedit") << 2;
        QTest::newRow("ime-whole-fence") << 3;
    }

    void typedCodeFenceReplacesOnlyTheTargetRow()
    {
        QFETCH(int, inputMode);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("## before\n\n## after"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(620, 540);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *previous = nullptr;
        QTRY_VERIFY((previous = textEditorForBlock(root, 1)));
        auto *blockEditor = ancestorWithProperty(previous, "currentFindText");
        QVERIFY(blockEditor);
        QVariant inserted;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "insertParagraphAtBoundary", Q_RETURN_ARG(QVariant, inserted),
                                          Q_ARG(QVariant, 2)));
        QVERIFY(inserted.toBool());
        QTRY_COMPARE(editor.model()->rowCount(), 4);

        QQuickItem *body      = nullptr;
        QQuickItem *following = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 2)) && body->hasActiveFocus());
        QTRY_VERIFY((following = textEditorForBlock(root, 3)));
        const QPointer<QQuickItem>  beforeEditor(previous), afterEditor(following);
        const QPersistentModelIndex beforeIndex(editor.model()->index(1)), afterIndex(editor.model()->index(3));
        QSignalSpy                  resets(editor.model(), &QAbstractItemModel::modelReset);
        QSignalSpy                  removed(editor.model(), &QAbstractItemModel::rowsRemoved);
        QSignalSpy                  added(editor.model(), &QAbstractItemModel::rowsInserted);
        QVERIFY(body->setProperty("androidImeWorkaround", inputMode != 0));

        if (inputMode != 3) {
            // Verify each hardware key and wait for the same model state the
            // next input action operates on (including IME replacement).
            QTest::keyClick(host.quickView(), Qt::Key_QuoteLeft);
            QTRY_COMPARE(editor.model()->blockTextAt(2), QStringLiteral("`"));
            QVERIFY(body->hasActiveFocus());
            QCOMPARE(body->property("cursorPosition").toInt(), 1);
            QTest::keyClick(host.quickView(), Qt::Key_QuoteLeft);
            QTRY_COMPARE(editor.model()->blockTextAt(2), QStringLiteral("``"));
            QVERIFY(body->hasActiveFocus());
            QCOMPARE(body->property("cursorPosition").toInt(), 2);
            QCOMPARE(body->property("selectionStart").toInt(), 2);
            QCOMPARE(body->property("selectionEnd").toInt(), 2);
            QVariant candidate;
            QVERIFY(QMetaObject::invokeMethod(body, "canAcceptCodeFenceCommit", Q_RETURN_ARG(QVariant, candidate),
                                              Q_ARG(QVariant, 1)));
            QVERIFY(candidate.toBool());
        }
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Text));
        const QString beforeFence = editor.model()->contents();

        if (inputMode == 0) {
            QTest::keyClick(host.quickView(), Qt::Key_QuoteLeft);
        } else {
            if (inputMode == 2) {
                QInputMethodEvent preedit(QStringLiteral("`"), {});
                QCoreApplication::sendEvent(body, &preedit);
                QCOMPARE(editor.model()->contents(), beforeFence);
            }
            QInputMethodEvent commit;
            commit.setCommitString(inputMode == 3 ? QStringLiteral("```") : QStringLiteral("`"));
            QCoreApplication::sendEvent(body, &commit);
        }

        QTRY_COMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::CodeBlock));
        QCOMPARE(editor.model()->rowCount(), 4);
        QCOMPARE(editor.model()->blockTextAt(2), QString());
        QCOMPARE(resets.count(), 0);
        QCOMPARE(removed.count(), 1);
        QCOMPARE(added.count(), 1);
        QCOMPARE(removed.at(0).at(1).toInt(), 2);
        QCOMPARE(removed.at(0).at(2).toInt(), 2);
        QCOMPARE(added.at(0).at(1).toInt(), 2);
        QCOMPARE(added.at(0).at(2).toInt(), 2);
        QVERIFY(beforeIndex.isValid());
        QVERIFY(afterIndex.isValid());
        QCOMPARE(beforeIndex.row(), 1);
        QCOMPARE(afterIndex.row(), 3);
        QVERIFY(beforeEditor);
        QVERIFY(afterEditor);
        QCOMPARE(textEditorForBlock(root, 1), beforeEditor.data());
        QCOMPARE(textEditorForBlock(root, 3), afterEditor.data());

        QQuickItem *code = nullptr;
        QTRY_VERIFY((code = textEditorForBlock(root, 2)) && code->property("codeDocument").toBool()
                    && code->hasActiveFocus());
        QCOMPARE(code->property("cursorPosition").toInt(), 0);

        QVERIFY(editor.undo());
        QTRY_COMPARE(editor.model()->contents(), beforeFence);
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Text));
        QVERIFY(editor.redo());
        QTRY_COMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::CodeBlock));
        QTRY_VERIFY((code = textEditorForBlock(root, 2)) && code->property("codeDocument").toBool()
                    && code->hasActiveFocus());
        typeKeys(host.quickView(), QStringLiteral("```"));
        QTRY_COMPARE(editor.model()->blockTextAt(2), QStringLiteral("```"));
        QCOMPARE(editor.model()->rowCount(), 4);
        QCOMPARE(resets.count(), 0);
        QVERIFY(beforeIndex.isValid());
        QVERIFY(afterIndex.isValid());
    }

    void typedBackticksInsideProseStayLiteral()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("prose "), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        body->forceActiveFocus();
        QTRY_VERIFY(body->hasActiveFocus());
        body->setProperty("cursorPosition", body->property("length"));
        const int  oldLength = body->property("length").toInt();
        QSignalSpy resets(editor.model(), &QAbstractItemModel::modelReset);
        typeKeys(host.quickView(), QStringLiteral("```"));
        QTRY_COMPARE(body->property("length").toInt(), oldLength + 3);
        QCOMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Text));
        QCOMPARE(resets.count(), 0);
    }

    void upFromFirstCodeLineInsertsTemporaryTitleParagraph()
    {
        Note note(new NoteData(nullptr));
        note.setText(QStringLiteral("```qml\nItem {}\n```"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QCOMPARE(editor.model()->rowCount(), 1);
        QCOMPARE(editor.model()->blockTypeAt(0), int(NoteBlockModel::CodeBlock));
        QQuickItem *code = nullptr;
        QTRY_VERIFY((code = textEditorForBlock(root, 0)));
        code->forceActiveFocus(Qt::MouseFocusReason);
        code->setProperty("cursorPosition", 0);
        QTRY_VERIFY(code->hasActiveFocus());

        QTest::keyClick(host.quickView(), Qt::Key_Up);

        QTRY_COMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->blockTypeAt(0), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::CodeBlock));
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)) && !title->property("codeDocument").toBool());
        QTRY_VERIFY(title->property("focus").toBool());
        QTest::qWait(50);
        QCOMPARE(editor.model()->rowCount(), 2);
    }

    void touchGapTapInsertsParagraphBetweenTitleAndAttachment()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("<a href=\"anykeep-media:/44444444-4444-4444-4444-444444444444/spec.pdf\" "
                                    "data-anykeep-attachment=\"1\" data-anykeep-media-type=\"application/pdf\" "
                                    "data-anykeep-size=\"12\">Specification.pdf</a>"),
                     Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QCOMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->blockTypeAt(0), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Attachment));

        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 580);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *root = view.rootObject();
        QVERIFY(root);
        QQuickItem *attachment = nullptr;
        QQuickItem *title      = nullptr;
        QTRY_VERIFY((attachment = quickItemByName(root, QStringLiteral("attachmentBlockEditor-1"))));
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        auto *titleDelegate = ancestorWithProperty(title, "reorderSourceActive");
        QVERIFY(titleDelegate);
        const qreal spacing = root->property("spacing").toReal();
        QVERIFY(spacing > 0);
        const QPoint gapPoint
            = titleDelegate->mapToItem(root, QPointF(titleDelegate->width() / 2, titleDelegate->height() + spacing / 2))
                  .toPoint();
        auto *device = QTest::createTouchDevice();
        QTest::touchEvent(&view, device).press(0, gapPoint);
        QTest::touchEvent(&view, device).release(0, gapPoint);
        QTRY_COMPARE(editor.model()->rowCount(), 3);
        QCOMPARE(editor.model()->blockTypeAt(0), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Attachment));
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY(body->hasActiveFocus());
        QInputMethodEvent bodyText;
        bodyText.setCommitString(QStringLiteral("Body"));
        QCoreApplication::sendEvent(body, &bodyText);
        QTRY_COMPARE(editor.model()->blockTextAt(1), QStringLiteral("Body"));
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Attachment));
        QVERIFY(attachment->isVisible());
    }

    void interBlockInsertionIsMarkdownOnly()
    {
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(plainNote(), drafts);
        DesktopNoteEditorHost host(&editor);

        auto *layer = host.quickView()->rootObject()->findChild<QQuickItem *>(QStringLiteral("interBlockHitLayer"));
        QVERIFY(layer);
        QVERIFY(!layer->property("formatEnabled").toBool());
        auto *copyMarkdown
            = host.quickView()->rootObject()->findChild<QObject *>(QStringLiteral("copyMarkdownMenuItem"));
        QVERIFY(copyMarkdown);
        QVERIFY(!copyMarkdown->property("formatEnabled").toBool());

        editor.setMarkdown(true);
        QTRY_VERIFY(layer->property("formatEnabled").toBool());
        QTRY_VERIFY(copyMarkdown->property("formatEnabled").toBool());

        editor.setMarkdown(false);
        QTRY_VERIFY(!layer->property("formatEnabled").toBool());
        QTRY_VERIFY(!copyMarkdown->property("formatEnabled").toBool());
    }

    void discardingGapParagraphKeepsScrolledViewportAndClickedLine()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(longSectionedMarkdown(), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QCOMPARE(editor.model()->rowCount(), 81);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        auto *blockEditor = ancestorWithProperty(title, "currentFindText");
        QVERIFY(blockEditor);

        QQuickItem *previous = nullptr;
        QVERIFY((previous = scrollToMiddleParagraph(editor.model(), root, blockEditor)));
        const int previousRow      = previous->property("blockIndex").toInt();
        auto     *previousDelegate = ancestorWithProperty(previous, "reorderSourceActive");
        QVERIFY(previousDelegate);

        const qreal  spacing = blockEditor->property("spacing").toReal();
        const QPoint gapPoint
            = previousDelegate
                  ->mapToItem(root, QPointF(previousDelegate->width() / 2, previousDelegate->height() + spacing / 2))
                  .toPoint();
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier, gapPoint);
        QTRY_COMPARE(editor.model()->rowCount(), 82);
        QVERIFY(editor.model()->isExplicitEmptyTextBlock(previousRow + 1));
        QQuickItem *placeholder = nullptr;
        QTRY_VERIFY((placeholder = textEditorForBlock(root, previousRow + 1)) && placeholder->hasActiveFocus());
        QTest::qWait(50);

        // Change of mind: click back into the preceding line. The temporary
        // paragraph disappears, but the document must stay where it was and
        // the clicked line must keep the caret it was just given.
        const qreal          contentYBefore = blockEditor->property("contentY").toReal();
        const qreal          previousTop    = previous->mapToItem(root, QPointF()).y();
        const QPointF        localClick(qMin<qreal>(30, previous->width() / 2), previous->height() / 2);
        QPointer<QQuickItem> clicked(previous);
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier,
                          previous->mapToItem(root, localClick).toPoint());
        QTRY_COMPARE(editor.model()->rowCount(), 81);
        QTest::qWait(100);

        QVERIFY2(qAbs(blockEditor->property("contentY").toReal() - contentYBefore) < 1,
                 qPrintable(QStringLiteral("Viewport jumped from %1 to %2 after discarding the gap paragraph")
                                .arg(contentYBefore)
                                .arg(blockEditor->property("contentY").toReal())));
        QVERIFY2(clicked, "Discarding the gap paragraph recreated the clicked line's editor");
        QCOMPARE(clicked->property("blockIndex").toInt(), previousRow);
        QVERIFY(clicked->hasActiveFocus());
        QVERIFY(qAbs(clicked->mapToItem(root, QPointF()).y() - previousTop) < 1);
        int expectedCursor = -1;
        QVERIFY(QMetaObject::invokeMethod(clicked, "positionAt", Q_RETURN_ARG(int, expectedCursor),
                                          Q_ARG(qreal, localClick.x()), Q_ARG(qreal, localClick.y())));
        QVERIFY(expectedCursor > 0);
        QCOMPARE(clicked->property("cursorPosition").toInt(), expectedCursor);
    }

    void structuralEditsAndHistoryKeepScrolledViewport()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(longSectionedMarkdown(), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        auto *blockEditor = ancestorWithProperty(title, "currentFindText");
        QVERIFY(blockEditor);
        QQuickItem *paragraph = nullptr;
        QVERIFY((paragraph = scrollToMiddleParagraph(editor.model(), root, blockEditor)));
        const int            row = paragraph->property("blockIndex").toInt();
        QPointer<QQuickItem> above(textEditorForBlock(root, row - 2));
        QVERIFY(above);

        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier,
                          paragraph->mapToItem(root, QPointF(30, paragraph->height() / 2)).toPoint());
        QTRY_VERIFY(paragraph->hasActiveFocus());
        QTest::qWait(50);
        const qreal contentY   = blockEditor->property("contentY").toReal();
        const qreal top        = paragraph->mapToItem(blockEditor, QPointF()).y();
        const qreal aboveTop   = above->mapToItem(blockEditor, QPointF()).y();
        const auto  verifyKept = [&](const char *step, int expectedType) {
            QQuickItem *current = nullptr;
            QTRY_VERIFY2((current = textEditorForBlock(root, row)) && current->hasActiveFocus(), step);
            QCOMPARE(editor.model()->blockTypeAt(row), expectedType);
            QTest::qWait(100);
            QVERIFY2(qAbs(blockEditor->property("contentY").toReal() - contentY) < 1,
                     qPrintable(QStringLiteral("%1 moved the viewport from %2 to %3")
                                    .arg(QLatin1String(step))
                                    .arg(contentY)
                                    .arg(blockEditor->property("contentY").toReal())));
            QVERIFY2(qAbs(current->mapToItem(blockEditor, QPointF()).y() - top) < 1,
                     qPrintable(QStringLiteral("%1 moved the edited block from %2 to %3")
                                    .arg(QLatin1String(step))
                                    .arg(top)
                                    .arg(current->mapToItem(blockEditor, QPointF()).y())));
            QVERIFY2(above, qPrintable(QStringLiteral("%1 recreated an unrelated block").arg(QLatin1String(step))));
            QVERIFY(qAbs(above->mapToItem(blockEditor, QPointF()).y() - aboveTop) < 1);
        };

        QTest::keyClick(host.quickView(), Qt::Key_2, Qt::ControlModifier);
        QTRY_COMPARE(editor.model()->blockTypeAt(row), int(NoteBlockModel::Heading));
        verifyKept("Heading conversion", int(NoteBlockModel::Heading));

        QTest::keyClick(host.quickView(), Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(editor.model()->blockTypeAt(row), int(NoteBlockModel::Text));
        verifyKept("Undo", int(NoteBlockModel::Text));

        QTest::keyClick(host.quickView(), Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(editor.model()->blockTypeAt(row), int(NoteBlockModel::Heading));
        verifyKept("Redo", int(NoteBlockModel::Heading));
    }

    void tallBlockEditsAndFindDoNotSnapToBlockTop()
    {
        QStringList sentences;
        for (int sentence = 1; sentence <= 80; ++sentence)
            sentences << QStringLiteral("Sentence number %1 keeps this paragraph growing.").arg(sentence);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("## Intro\n\nshort\n\n## Long\n\n") + sentences.join(QLatin1Char(' '))
                         + QStringLiteral(" needle end\n\n## After\n\ntail"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QQuickItem *tall  = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        QTRY_VERIFY((tall = textEditorForBlock(root, 4)));
        auto *blockEditor = ancestorWithProperty(title, "currentFindText");
        QVERIFY(blockEditor);
        QTRY_VERIFY(tall->height() > 2 * blockEditor->height());

        // Edit at the end of a paragraph much taller than the viewport.
        const qreal tallBottom
            = tall->mapToItem(blockEditor, QPointF(0, tall->height())).y() + blockEditor->property("contentY").toReal();
        blockEditor->setProperty("contentY", tallBottom - blockEditor->height() + 60);
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier,
                          tall->mapToItem(root, QPointF(tall->width() - 5, tall->height() - 5)).toPoint());
        QTRY_VERIFY(tall->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_End, Qt::ControlModifier);
        QTest::qWait(100);
        {
            ContentYRecorder recorder(blockEditor);
            typeKeys(host.quickView(), QStringLiteral("x"));
            QTRY_VERIFY(editor.model()->blockTextAt(4).endsWith(QLatin1Char('x')));
            QTest::keyClick(host.quickView(), Qt::Key_Z, Qt::ControlModifier);
            QTRY_VERIFY(!editor.model()->blockTextAt(4).endsWith(QLatin1Char('x')));
            QTRY_VERIFY(tall->hasActiveFocus());
            QTest::qWait(150);
            QVERIFY2(
                recorder.values.isEmpty(),
                qPrintable(
                    QStringLiteral("Typing and undo at the visible caret scrolled through %1").arg(recorder.trace())));
        }

        // Finding text near the end of the tall paragraph goes straight there
        // instead of first snapping the paragraph's top into the viewport.
        blockEditor->setProperty("contentY", 0);
        QTest::qWait(50);
        ContentYRecorder recorder(blockEditor);
        QVariant         found;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "findNext", Q_RETURN_ARG(QVariant, found),
                                          Q_ARG(QVariant, QStringLiteral("needle")), Q_ARG(QVariant, false),
                                          Q_ARG(QVariant, true)));
        QVERIFY(found.toBool());
        QTRY_VERIFY(tall->hasActiveFocus());
        QTest::qWait(150);
        const qreal finalY = blockEditor->property("contentY").toReal();
        QVERIFY(!recorder.values.isEmpty());
        for (const qreal value : std::as_const(recorder.values))
            QVERIFY2(qAbs(value - finalY) < 1,
                     qPrintable(QStringLiteral("Find scrolled through %1 before settling at %2")
                                    .arg(recorder.trace())
                                    .arg(finalY)));
        QRectF caret;
        QVERIFY(QMetaObject::invokeMethod(tall, "positionToRectangle", Q_RETURN_ARG(QRectF, caret),
                                          Q_ARG(int, tall->property("cursorPosition").toInt())));
        const qreal caretTop = tall->mapToItem(blockEditor, caret.topLeft()).y();
        QVERIFY(caretTop >= 0 && caretTop + caret.height() <= blockEditor->height());
    }

    void windowActivationKeepsViewportAndMediaArrowsStayNearby()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(longSectionedMarkdown(), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(50, QStringLiteral("qrc:/svg/video-x-generic-symbolic.svg"),
                                    QStringLiteral("Image"), QStringLiteral("image/png"), 0, 64, 48);
        // Descriptor dimensions define the ratio, not the display size. Keep
        // this fixture smaller than the viewport on every platform/font.
        editor.model()->setMediaDisplayWidth(50, 64);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QQuickItem *first = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        QTRY_VERIFY((first = textEditorForBlock(root, 2)));
        auto *blockEditor = ancestorWithProperty(title, "currentFindText");
        QVERIFY(blockEditor);
        const auto reactivateWindow = [&host]() {
            QFocusEvent focusOut(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
            QCoreApplication::sendEvent(host.quickView(), &focusOut);
            QTest::qWait(30);
            QFocusEvent focusIn(QEvent::FocusIn, Qt::ActiveWindowFocusReason);
            QCoreApplication::sendEvent(host.quickView(), &focusIn);
            QTest::qWait(150);
        };

        // Scrolling away from the caret and switching windows must not bring
        // the document back to the caret.
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier,
                          first->mapToItem(root, QPointF(20, first->height() / 2)).toPoint());
        QTRY_VERIFY(first->hasActiveFocus());
        QTest::qWait(100);
        blockEditor->setProperty("contentY", 1200.0);
        QTest::qWait(50);
        QCOMPARE(blockEditor->property("contentY").toReal(), 1200.0);
        {
            ContentYRecorder recorder(blockEditor);
            reactivateWindow();
            QTRY_VERIFY(first->hasActiveFocus());
            QVERIFY2(recorder.values.isEmpty(), "Window activation scrolled back to the caret");
        }

        // Activation keeps a selected image and the viewport. Arrow navigation
        // reveals the adjacent block without jumping back to the title.
        QVariant handled;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "focusMediaBlock", Q_RETURN_ARG(QVariant, handled),
                                          Q_ARG(QVariant, 50)));
        QTRY_COMPARE(blockEditor->property("selectedMediaIndex").toInt(), 50);
        QTRY_VERIFY(blockEditor->property("contentY").toReal() > 1000);
        auto *media = quickItemByName(root, QStringLiteral("mediaBlockEditor-50"));
        QVERIFY(media);
        QVERIFY(media->height() < blockEditor->height());
        QTest::qWait(100);
        ContentYRecorder recorder(blockEditor);
        reactivateWindow();
        QCOMPARE(blockEditor->property("selectedMediaIndex").toInt(), 50);
        QVERIFY(!title->hasActiveFocus());
        QVERIFY2(recorder.values.isEmpty(), "Window activation scrolled away from the selected image");
        const qreal imageViewportY = blockEditor->property("contentY").toReal();
        QTest::keyClick(host.quickView(), Qt::Key_Down);
        QTRY_VERIFY(textEditorForBlock(root, 51) && textEditorForBlock(root, 51)->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "focusMediaBlock", Q_RETURN_ARG(QVariant, handled),
                                          Q_ARG(QVariant, 50)));
        QTRY_COMPARE(blockEditor->property("selectedMediaIndex").toInt(), 50);
        QTRY_VERIFY(quickItemByName(root, QStringLiteral("mediaBlockEditor-50"))->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Up);
        QTRY_VERIFY(textEditorForBlock(root, 49) && textEditorForBlock(root, 49)->hasActiveFocus());
        QTest::qWait(100);
        for (const qreal value : std::as_const(recorder.values))
            QVERIFY2(qAbs(value - imageViewportY) < blockEditor->height(),
                     qPrintable(QStringLiteral("Media navigation scrolled too far through %1").arg(recorder.trace())));
        QVERIFY(!title->hasActiveFocus());
    }

    void longListEditsKeepViewportAndSurvivingEditors_data()
    {
        QTest::addColumn<QString>("operation");
        QTest::addColumn<bool>("touch");
        QTest::addColumn<int>("editedItem");
        QTest::addColumn<bool>("sectioned");
        QTest::newRow("desktop-return") << QStringLiteral("return") << false << 60 << false;
        QTest::newRow("touch-sized-return") << QStringLiteral("return") << true << 60 << false;
        QTest::newRow("touch-ime-return") << QStringLiteral("ime-return") << true << 60 << false;
        QTest::newRow("desktop-backspace") << QStringLiteral("backspace") << false << 60 << false;
        QTest::newRow("touch-sized-backspace") << QStringLiteral("backspace") << true << 60 << false;
        QTest::newRow("desktop-delete") << QStringLiteral("delete") << false << 60 << false;
        QTest::newRow("touch-swipe") << QStringLiteral("swipe") << true << 60 << false;
        QTest::newRow("desktop-append") << QStringLiteral("return") << false << 79 << false;
        QTest::newRow("ime-append") << QStringLiteral("ime-return") << true << 79 << false;
        QTest::newRow("native-item-selection") << QStringLiteral("native-selection") << false << 60 << false;
        QTest::newRow("native-tail-selection") << QStringLiteral("native-selection") << false << 78 << false;
        QTest::newRow("sectioned-nested-return") << QStringLiteral("return") << false << 27 << true;
        QTest::newRow("sectioned-nested-backspace") << QStringLiteral("backspace") << false << 27 << true;
        QTest::newRow("sectioned-nested-selection") << QStringLiteral("native-selection") << false << 26 << true;
        QTest::newRow("desktop-drag-outside") << QStringLiteral("drag-outside") << false << 60 << false;
        QTest::newRow("desktop-duplicate-drag-outside")
            << QStringLiteral("drag-duplicate-outside") << false << 60 << false;
        QTest::newRow("desktop-tail-drag-outside") << QStringLiteral("drag-outside") << false << 79 << false;
        QTest::newRow("sectioned-drag-outside") << QStringLiteral("drag-outside") << false << 27 << true;
        QTest::newRow("sectioned-subtree-drag-outside")
            << QStringLiteral("drag-subtree-outside") << false << 25 << true;
    }

    void longListEditsKeepViewportAndSurvivingEditors()
    {
        QFETCH(QString, operation);
        QFETCH(bool, touch);
        QFETCH(int, editedItem);
        QFETCH(bool, sectioned);
        const int        count     = sectioned ? 28 : 80;
        const int        listBlock = sectioned ? 2 : 1;
        QStringList      items;
        const QList<int> depths { 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 2, 2, 3, 1, 1, 1, 1, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1 };
        const QString    link
            = QStringLiteral("https://example.test/docs/encoded%20document?revision=123456789&view=details");
        for (int item = 0; item < count; ++item) {
            QString text = QStringLiteral("Item %1").arg(item);
            if (sectioned) {
                text = QStringLiteral("Review the platform work for item %1").arg(item);
                if (item == 0)
                    text = QStringLiteral("[%1](%1) assign work for [unstable tests](%1)").arg(link);
                else if (item == 13)
                    text = QStringLiteral(
                        "Consider automating the generation of extension modules and their documentation");
                else if (item == 27)
                    text = QStringLiteral("Configure [assistant](%1)").arg(link);
            }
            items << QString(sectioned ? depths[item] * 4 : 0, QLatin1Char(' ')) + QStringLiteral("- [ ] ") + text;
        }
        if (operation == QLatin1String("drag-duplicate-outside"))
            items[editedItem + 1] = items[editedItem];
        QString body = items.join(QLatin1Char('\n'));
        if (sectioned) {
            body.prepend(QStringLiteral("# Priority\n\n"));
            for (int section = 0; section < 6; ++section)
                body += QStringLiteral("\n\n### **Section %1**\n\n- [ ] Later task\n- [ ] Another task\n\n%2")
                            .arg(section)
                            .arg(QStringLiteral("A longer explanatory paragraph after the list. ").repeated(8));
            body += QStringLiteral("\n\n```python\nsetting = ['first', 'second']\n```\n\n# Final section");
        }
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Long list"));
        note.setText(body, Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        if (operation == QLatin1String("backspace"))
            editor.model()->setListItem(listBlock, editedItem, QString());
        DesktopNoteEditorHost host(&editor);
        host.resize(sectioned ? 700 : 520, sectioned ? 700 : 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        const auto listEditor = [root, listBlock](int item) -> QQuickItem * {
            for (auto *candidate : textEditors(root))
                if (candidate->property("blockIndex").toInt() == listBlock
                    && candidate->property("listItemIndex").toInt() == item)
                    return candidate;
            return nullptr;
        };
        QQuickItem *cell = nullptr;
        QTRY_VERIFY((cell = listEditor(editedItem)));
        auto *view = ancestorWithProperty(cell, "currentFindText");
        QVERIFY(view);
        if (sectioned) {
            auto *list = ancestorWithProperty(cell, "itemData");
            QVERIFY(list);
            QTRY_VERIFY(list->height() > 0 && view->height() > 0);
            QTest::qWait(50);
            // The first list fits in this viewport, but the note continues
            // below it. Editing a lower item must reveal that caret alone.
            const qreal chrome = host.height() - view->height();
            const qreal margin = 3 * view->property("editorFontMetricsHeight").toReal();
            host.resize(700, qCeil(chrome + list->height() + margin));
            QTRY_VERIFY(view->height() > list->height());
        }
        // Exercise the shared editor with Android-sized rows as well as the
        // desktop geometry. The soft-Return case uses the real IME handler.
        if (touch) {
            for (int item = 0; item < count; ++item) {
                auto *marker = quickItemByName(root, QStringLiteral("listMarker-%1-%2").arg(listBlock).arg(item));
                auto *field  = listEditor(item);
                QVERIFY(marker && field);
                QVERIFY(
                    QQmlProperty(marker, QStringLiteral("Layout.preferredHeight"), QQmlEngine::contextForObject(marker))
                        .write(44));
                field->setProperty("topPadding", 4);
                field->setProperty("bottomPadding", 4);
            }
        }
        QTest::qWait(50);
        const qreal itemTop  = cell->mapToItem(view, QPointF()).y() + view->property("contentY").toReal();
        const qreal maximumY = view->property("originY").toReal() + view->property("contentHeight").toReal()
            + view->property("bottomMargin").toReal() - view->height();
        QVERIFY(view->setProperty("contentY", qMin(maximumY, itemTop - view->height() / 3)));
        cell->forceActiveFocus();
        cell->setProperty("cursorPosition", cell->property("length"));
        QTRY_VERIFY(cell->hasActiveFocus());
        QTest::qWait(80);
        const qreal initialY = view->property("contentY").toReal();
        QVERIFY(initialY > view->height() * (sectioned ? 0.3 : 2));
        const bool inserting      = operation.endsWith(QLatin1String("return"));
        const int  removedCount   = operation == QLatin1String("native-selection") ? 2
            : operation == QLatin1String("drag-subtree-outside")                   ? 3
                                                                                   : 1;
        const int  afterCandidate = qMin(count - 1, editedItem + 2);
        const int  afterItem = !inserting && afterCandidate >= editedItem && afterCandidate < editedItem + removedCount
            ? qMax(0, editedItem - 2)
            : afterCandidate;
        QPointer<QQuickItem> before(listEditor(editedItem - 1));
        QPointer<QQuickItem> after(listEditor(afterItem));
        QPointer<QQuickItem> original(cell);
        QVERIFY(before && after);
        const auto           *afterDocument = after->property("textDocument").value<QQuickTextDocument *>();
        QPersistentModelIndex listIndex(editor.model()->index(listBlock));
        QPersistentModelIndex followingIndex(editor.model()->index(listBlock + 1));
        QPointer<QQuickItem>  followingEditor(sectioned ? textEditorForBlock(root, listBlock + 1) : nullptr);
        if (sectioned)
            QVERIFY(followingEditor && followingIndex.isValid());
        QSignalSpy       resets(editor.model(), &QAbstractItemModel::modelReset);
        ContentYRecorder recorder(view);
        auto *editedRow = quickItemByName(root, QStringLiteral("listRow-%1-%2").arg(listBlock).arg(editedItem));
        QVERIFY(editedRow);
        const qreal maximumScroll = editedRow->property("naturalHeight").toReal() * 2 + 1;
        if (operation == QLatin1String("native-selection")) {
            auto *next = listEditor(editedItem + 1);
            QVERIFY(next);
            QVERIFY(
                QMetaObject::invokeMethod(cell, "select", Q_ARG(int, 0), Q_ARG(int, cell->property("length").toInt())));
            QVERIFY(
                QMetaObject::invokeMethod(next, "select", Q_ARG(int, 0), Q_ARG(int, next->property("length").toInt())));
            QTest::keyClick(host.quickView(), Qt::Key_Delete);
        } else if (operation == QLatin1String("ime-return")) {
            QVERIFY(cell->setProperty("androidImeWorkaround", true));
            QInputMethodEvent enter;
            enter.setCommitString(QStringLiteral("\n"));
            QCoreApplication::sendEvent(cell, &enter);
        } else if (operation == QLatin1String("swipe")) {
            QVERIFY(QMetaObject::invokeMethod(editedRow, "removeBySwipe"));
        } else if (operation.startsWith(QLatin1String("drag-"))) {
            auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
            auto *list       = ancestorWithProperty(cell, "itemData");
            QVERIFY(controller && list);
            QVERIFY(QMetaObject::invokeMethod(controller, "startListDrag", Q_ARG(QVariant, QVariant::fromValue(list)),
                                              Q_ARG(QVariant, QVariant::fromValue(editedRow))));
            QTRY_VERIFY(controller->property("dragging").toBool());
            QTest::qWait(180);
            // Drag horizontally out of the viewport so vertical autoscroll
            // cannot obscure the focus/viewport effect of deleting the range.
            QVERIFY(QMetaObject::invokeMethod(controller, "moveListDrag", Q_ARG(QVariant, view->width() + 100),
                                              Q_ARG(QVariant, 0.0)));
            QVERIFY(QMetaObject::invokeMethod(controller, "finishListDrag"));
            QTRY_VERIFY(!controller->property("dragging").toBool());
        } else {
            QTest::keyClick(host.quickView(),
                            inserting                                  ? Qt::Key_Return
                                : operation == QLatin1String("delete") ? Qt::Key_Delete
                                                                       : Qt::Key_Backspace);
        }
        QTRY_COMPARE(
            editor.model()->data(editor.model()->index(listBlock), NoteBlockModel::ItemsRole).toStringList().size(),
            inserting ? count + 1 : count - removedCount);
        const int targetItem = inserting              ? editedItem + 1
            : operation == QLatin1String("backspace") ? editedItem - 1
                                                      : qMin(editedItem, count - removedCount - 1);
        QTRY_VERIFY(listEditor(targetItem) && listEditor(targetItem)->hasActiveFocus());
        QTest::qWait(100);
        QVERIFY(listIndex.isValid());
        QVERIFY(before && after);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(listEditor(editedItem - 1), before.data());
        QCOMPARE(listEditor(afterItem + (afterItem > editedItem ? (inserting ? 1 : -removedCount) : 0)), after.data());
        QCOMPARE(after->property("textDocument").value<QQuickTextDocument *>(), afterDocument);
        if (inserting)
            QCOMPARE(listEditor(editedItem), original.data());
        else if (operation.startsWith(QLatin1String("drag-")))
            QTRY_VERIFY(!original);
        if (sectioned && inserting) {
            QVERIFY(editor.undo());
            QTRY_COMPARE(editor.model()->listItemCountAt(listBlock), count);
            QTRY_VERIFY(listEditor(editedItem) && listEditor(editedItem)->hasActiveFocus());
            QTest::qWait(50);
            QVERIFY(editor.redo());
            QTRY_COMPARE(editor.model()->listItemCountAt(listBlock), count + 1);
            QTRY_VERIFY(listEditor(targetItem) && listEditor(targetItem)->hasActiveFocus());
            QTest::qWait(100);
            // History can replace the affected list block. Other sections
            // retain their delegates/indexes, and every scroll change remains
            // subject to the same caret-only visibility assertion below.
            QVERIFY(followingEditor && followingIndex.isValid());
            QCOMPARE(textEditorForBlock(root, listBlock + 1), followingEditor.data());
            QCOMPARE(resets.count(), 0);
        }
        // The caret and its new/previous sibling fit in the viewport. Observe
        // every contentY change, so a later correction cannot hide a jump.
        QVERIFY2(recorder.within(initialY, maximumScroll), qPrintable(recorder.trace()));
    }

    void crossListDropKeepsViewport_data()
    {
        QTest::addColumn<bool>("downward");
        QTest::addColumn<int>("movedCount");
        QTest::addColumn<bool>("wholeSource");
        QTest::addColumn<bool>("selectedRange");
        QTest::addColumn<bool>("touchMode");
        QTest::addColumn<bool>("appendAtEnd");
        QTest::addColumn<bool>("headingSeparator");

        QTest::newRow("single-up") << false << 1 << false << false << false << false << false;
        QTest::newRow("single-down") << true << 1 << false << false << false << false << false;
        QTest::newRow("selected-up") << false << 3 << false << true << false << false << false;
        QTest::newRow("selected-down") << true << 3 << false << true << false << false << false;
        QTest::newRow("last-item-up") << false << 1 << true << false << false << false << false;
        QTest::newRow("last-item-down") << true << 1 << true << false << false << false << false;
        QTest::newRow("whole-list-up") << false << 3 << true << false << false << false << false;
        QTest::newRow("whole-list-down") << true << 3 << true << false << false << false << false;
        QTest::newRow("touch-selected-down") << true << 3 << false << true << true << false << false;
        // Removing the one-item source joins the paragraphs on either side.
        QTest::newRow("append-last-item-up-between-paragraphs")
            << false << 1 << true << false << false << true << false;
        QTest::newRow("touch-append-last-item-up-between-paragraphs")
            << false << 1 << true << false << true << true << false;
        // The desktop heading case is exercised with real pointer grabs below.
        QTest::newRow("touch-append-last-item-up-after-heading") << false << 1 << true << false << true << true << true;
    }

    void crossListDropKeepsViewport()
    {
        QFETCH(bool, downward);
        QFETCH(int, movedCount);
        QFETCH(bool, wholeSource);
        QFETCH(bool, selectedRange);
        QFETCH(bool, touchMode);
        QFETCH(bool, appendAtEnd);
        QFETCH(bool, headingSeparator);

        const int sourceCount      = wholeSource ? movedCount : 60;
        const int first            = wholeSource ? 0 : (downward ? sourceCount - movedCount - 2 : 2);
        const int targetCount      = 80;
        const int insertion        = appendAtEnd ? targetCount : 65;
        const int sourceBlock      = downward ? 1 : 3;
        const int targetBlock      = downward ? 3 : 1;
        const int finalTargetBlock = wholeSource && downward ? targetBlock - 1 : targetBlock;

        QStringList sourceItems, targetItems;
        for (int i = 0; i < sourceCount; ++i)
            sourceItems << QStringLiteral("Source task %1").arg(i);
        for (int i = 0; i < targetCount; ++i)
            targetItems << QStringLiteral("Resident task %1").arg(i);
        const auto markdown = [](const QStringList &items) {
            QStringList lines;
            for (const auto &item : items)
                lines << QStringLiteral("- [ ] ") + item;
            return lines.join(QLatin1Char('\n'));
        };

        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Cross-list viewport"));
        const auto separator = appendAtEnd && !headingSeparator ? QStringLiteral("\n\nSeparator paragraph\n\n")
                                                                : QStringLiteral("\n\n## Separator\n\n");
        const auto trailing  = appendAtEnd ? QStringLiteral("\n\nFollowing paragraph")
                                           : QStringLiteral("\n\n## Following section\n\n") + longSectionedMarkdown();
        note.setText((downward ? markdown(sourceItems) + separator + markdown(targetItems)
                               : markdown(targetItems) + separator + markdown(sourceItems))
                         + trailing,
                     Note::Markdown);

        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        QQuickView   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(560, 640);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("touchMode"), touchMode } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *root = view.rootObject();
        QVERIFY(root);
        auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
        QVERIFY(controller);
        auto *editorView = qobject_cast<QQuickItem *>(controller->property("editorView").value<QObject *>());
        QVERIFY(editorView);
        // Retain the source while scrolling the active drag to a distant
        // destination. This isolates the drop/focus regression from eviction.
        QVERIFY(editorView->setProperty("cacheBuffer", 20000));

        const auto row        = [root](int block, int item) { return listItemRow(root, block, item); };
        const auto field      = [root](int block, int item) { return listItemEditor(root, block, item); };
        const auto centerItem = [editorView](QQuickItem *item) {
            QMetaObject::invokeMethod(editorView, "forceLayout");
            const qreal y      = item->mapToItem(editorView, QPointF()).y();
            const qreal middle = editorView->height() / 2;
            if (qAbs(y - middle) < editorView->height() / 8)
                return true;
            const qreal current = editorView->property("contentY").toReal();
            const qreal minimum = editorView->property("originY").toReal() - editorView->property("topMargin").toReal();
            const qreal maximum = qMax(minimum, bottomContentY(editorView));
            const qreal next    = qBound(minimum, current + y - middle, maximum);
            if (qAbs(next - current) < 1)
                return y >= 0 && y + item->height() <= editorView->height();
            editorView->setProperty("contentY", next);
            return false;
        };

        QCOMPARE(editor.model()->listItemCountAt(sourceBlock), sourceCount);
        QCOMPARE(editor.model()->listItemCountAt(targetBlock), targetCount);
        if (headingSeparator)
            QCOMPARE(editor.model()->rowCount(), 5);
        QQuickItem *source = nullptr;
        QTRY_VERIFY((source = field(sourceBlock, first)));
        QTRY_VERIFY(centerItem(source));
        source->forceActiveFocus();
        source->setProperty("cursorPosition", 3);
        QTRY_VERIFY(source->hasActiveFocus());
        QTest::qWait(80);
        QTRY_VERIFY(centerItem(source));
        auto *sourceList = ancestorWithProperty(source, "itemData");
        auto *marker     = quickItemByName(root, QStringLiteral("listMarker-%1-%2").arg(sourceBlock).arg(first));
        QVERIFY(sourceList && marker);

        QQuickItem *destination = nullptr;
        QTRY_VERIFY((destination = row(targetBlock, qMin(insertion, targetCount - 1))));
        auto *targetList = ancestorWithProperty(destination, "itemData");
        QVERIFY(targetList);
        QPointer<QQuickItem> before(field(targetBlock, insertion - 1));
        QPointer<QQuickItem> after(field(targetBlock, insertion));
        QVERIFY(before);
        if (!appendAtEnd)
            QVERIFY(after);
        const auto *beforeDocument = before->property("textDocument").value<QQuickTextDocument *>();
        const auto *afterDocument  = after ? after->property("textDocument").value<QQuickTextDocument *>() : nullptr;
        QPersistentModelIndex targetIndex(editor.model()->index(targetBlock));
        QPersistentModelIndex sourceIndex(editor.model()->index(sourceBlock));
        QPersistentModelIndex separatorIndex(editor.model()->index(2));
        QPersistentModelIndex followingIndex(editor.model()->index(sourceBlock + 1));
        QSignalSpy            resets(editor.model(), &QAbstractItemModel::modelReset);

        // The marker, level and selection handles all enter this adapter.
        const QVariant press = selectedRange
            ? QVariant::fromValue(marker->mapToScene(QPointF(marker->width() / 2, marker->height() / 2)))
            : QVariant();
        QVERIFY(QMetaObject::invokeMethod(
            controller, "beginListRangeDrag", Q_ARG(QVariant, QVariant::fromValue(sourceList)), Q_ARG(QVariant, first),
            Q_ARG(QVariant, first + movedCount), Q_ARG(QVariant, QVariant::fromValue(marker)),
            Q_ARG(QVariant, QVariant()), Q_ARG(QVariant, press)));
        QTRY_VERIFY(controller->property("dragging").toBool());
        QCOMPARE(controller->property("selectedListDrag").toBool(), selectedRange);
        QCOMPARE(controller->property("wholeListBlockDrag").toBool(), wholeSource);

        // Resolve against the post-removal geometry after the preview settles.
        const auto moveToDestination = [&]() {
            QVariant result;
            if (!QMetaObject::invokeMethod(controller, "listInsertionBoundaries", Q_RETURN_ARG(QVariant, result),
                                           Q_ARG(QVariant, QVariant::fromValue(targetList))))
                return false;
            const auto boundaries
                = result.canConvert<QJSValue>() ? result.value<QJSValue>().toVariant().toList() : result.toList();
            if (insertion >= boundaries.size())
                return false;
            const auto boundary = boundaries.at(insertion).toMap();
            if (boundary.value(QStringLiteral("item")).toInt() != insertion)
                return false;
            const qreal dy = boundary.value(QStringLiteral("position")).toReal()
                - controller->property("startDraggedTopY").toReal() - editorView->property("contentY").toReal()
                + controller->property("startContentY").toReal();
            return QMetaObject::invokeMethod(controller, "moveListDrag", Q_ARG(QVariant, 0.0), Q_ARG(QVariant, dy));
        };
        for (int pass = 0; pass < 2; ++pass) {
            QTest::qWait(220);
            QTRY_VERIFY(centerItem(destination));
            QVERIFY(moveToDestination());
            QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
            QTRY_COMPARE(controller->property("targetBlock").value<QObject *>(), static_cast<QObject *>(targetList));
            QTRY_COMPARE(controller->property("targetItem").toInt(), insertion);
            QCOMPARE(controller->property("targetIndent").toInt(), 0);
        }

        const qreal initialY  = editorView->property("contentY").toReal();
        const qreal rowHeight = destination->property("naturalHeight").toReal();
        QVERIFY(rowHeight > 0);
        // Verify geometry rather than assuming an absolute ListView origin.
        QVERIFY(row(targetBlock, 0)->mapToItem(editorView, QPointF()).y() < -rowHeight * 5);
        const qreal targetY = destination->mapToItem(editorView, QPointF()).y();
        QVERIFY(targetY > 0 && targetY < editorView->height() - rowHeight);
        const qreal      maximumScroll = controller->property("structuralDraggedHeight").toReal() + 3 * rowHeight + 1;
        ContentYRecorder recorder(editorView);
        QVERIFY(QMetaObject::invokeMethod(controller, "finishListDrag"));
        QTRY_VERIFY(!controller->property("dragging").toBool());

        const auto moved = sourceItems.mid(first, movedCount);
        for (int i = 0; i < movedCount; ++i)
            targetItems.insert(insertion + i, moved.at(i));
        QTRY_COMPARE(editor.model()->index(finalTargetBlock).data(NoteBlockModel::ItemsRole).toStringList(),
                     targetItems);
        if (wholeSource) {
            QVERIFY(!sourceIndex.isValid());
        } else {
            sourceItems.remove(first, movedCount);
            QVERIFY(sourceIndex.isValid());
            QCOMPARE(sourceIndex.data(NoteBlockModel::ItemsRole).toStringList(), sourceItems);
        }
        QTRY_VERIFY(field(finalTargetBlock, insertion) && field(finalTargetBlock, insertion)->hasActiveFocus());
        QTest::qWait(100);
        QCOMPARE(resets.count(), 0);
        if (headingSeparator) {
            QCOMPARE(editor.model()->rowCount(), 4);
            QVERIFY(separatorIndex.isValid());
            QVERIFY(followingIndex.isValid());
            QCOMPARE(separatorIndex.row(), 2);
            QCOMPARE(followingIndex.row(), 3);
            QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Heading));
            QCOMPARE(editor.model()->blockTextAt(2), QStringLiteral("Separator"));
            QCOMPARE(editor.model()->blockTypeAt(3), int(NoteBlockModel::Text));
            QCOMPARE(editor.model()->blockTextAt(3), QStringLiteral("Following paragraph"));
        } else if (appendAtEnd) {
            QCOMPARE(editor.model()->rowCount(), 3);
            QCOMPARE(editor.model()->blockTextAt(2), QStringLiteral("Separator paragraph\n\nFollowing paragraph"));
        } else {
            QVERIFY(separatorIndex.isValid());
        }
        // The receiving list is never removed, even when the source is.
        QVERIFY(targetIndex.isValid());
        QCOMPARE(targetIndex.row(), finalTargetBlock);
        QVERIFY(before);
        QCOMPARE(field(finalTargetBlock, insertion - 1), before.data());
        QCOMPARE(before->property("textDocument").value<QQuickTextDocument *>(), beforeDocument);
        if (!appendAtEnd) {
            QVERIFY(after);
            QCOMPARE(field(finalTargetBlock, insertion + movedCount), after.data());
            QCOMPARE(after->property("textDocument").value<QQuickTextDocument *>(), afterDocument);
        }
        QVERIFY2(recorder.within(initialY, maximumScroll), qPrintable(recorder.trace()));
    }

    void listTailPointerDropKeepsViewport_data()
    {
        QTest::addColumn<bool>("crossList");
        QTest::addColumn<bool>("sourceFocused");
        QTest::addColumn<bool>("levelHandle");
        QTest::addColumn<bool>("nearHeading");
        QTest::addColumn<bool>("nested");
        QTest::addColumn<bool>("penultimate");
        QTest::addColumn<bool>("atBottom");

        QTest::newRow("marker-unfocused-source") << true << false << false << false << false << false << true;
        QTest::newRow("marker-focused-source") << true << true << false << false << false << false << true;
        QTest::newRow("level-unfocused-source") << true << false << true << false << false << false << true;
        QTest::newRow("level-focused-source") << true << true << true << false << false << false << true;
        QTest::newRow("boundary-before-heading") << true << false << false << true << false << false << true;
        QTest::newRow("boundary-before-heading-with-source-focus")
            << true << true << false << true << false << false << true;
        QTest::newRow("last-root-item") << false << true << false << true << false << false << false;
        QTest::newRow("last-nested-item") << false << true << false << true << true << false << false;
        QTest::newRow("move-to-end") << false << true << false << true << false << true << false;
        QTest::newRow("last-root-item-at-bottom") << false << true << false << true << false << false << true;
    }

    void listTailPointerDropKeepsViewport()
    {
        QFETCH(bool, crossList);
        QFETCH(bool, sourceFocused);
        QFETCH(bool, levelHandle);
        QFETCH(bool, nearHeading);
        QFETCH(bool, nested);
        QFETCH(bool, penultimate);
        QFETCH(bool, atBottom);
        constexpr int targetBlock = 2, headingBlock = 3, count = 48;
        const int     sourceBlock = crossList ? 4 : targetBlock;
        const int     sourceItem  = crossList ? 0 : count - (penultimate ? 2 : 1);
        QStringList   markdown, expectedItems;
        for (int i = 0; i < count; ++i) {
            const auto item     = QStringLiteral("Task %1").arg(i);
            const bool indented = crossList ? i % 3 && i < count - 1 : nested && i == sourceItem;
            markdown << (indented ? QStringLiteral("    - [ ] ") : QStringLiteral("- [ ] ")) + item;
            expectedItems << item;
        }

        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("List boundary drag"));
        note.setText(QStringLiteral("# ASAP\n\n") + markdown.join(QLatin1Char('\n'))
                         + (crossList ? QStringLiteral("\n\n### **Daily**\n\n- [ ] ff\n\nff")
                                      : QStringLiteral("\n\n### Daily\n\nFollowing paragraph\n\nAnother paragraph")),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(600, 520);
        host.show();
        auto *quick = host.quickView();
        auto *root  = quick->rootObject();
        QVERIFY(root);
        auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
        QVERIFY(controller);
        auto *view = qobject_cast<QQuickItem *>(controller->property("editorView").value<QObject *>());
        QVERIFY(view);
        const auto  field  = [root](int block, int item) { return listItemEditor(root, block, item); };
        QQuickItem *source = nullptr, *last = nullptr, *heading = nullptr;
        QTRY_VERIFY((source = field(sourceBlock, sourceItem)));
        QTRY_VERIFY((last = field(targetBlock, count - 1)));
        QTRY_VERIFY((heading = textEditorForBlock(root, headingBlock)));
        QCOMPARE(editor.model()->listItemCountAt(targetBlock), count);
        auto *headingDelegate = ancestorWithProperty(heading, "reorderTargetBefore");
        auto *targetList      = ancestorWithProperty(last, "itemData");
        QVERIFY(headingDelegate && targetList);

        // Dragging a marker need not move the keyboard focus from a distant caret.
        auto *focused = sourceFocused ? source : field(targetBlock, 0);
        QVERIFY(focused);
        const int cursor = crossList ? 1 : 3;
        focused->forceActiveFocus();
        focused->setProperty("cursorPosition", cursor);
        QTRY_VERIFY(focused->hasActiveFocus());
        QTest::qWait(80);
        const auto scroll = [&] {
            QMetaObject::invokeMethod(view, "forceLayout");
            view->setProperty("contentY", bottomContentY(view) - (atBottom ? 0 : 2 * source->height()));
        };
        scroll();
        if (crossList) {
            QTRY_VERIFY(last->mapToItem(view, QPointF()).y() > 0
                        && source->mapToItem(view, QPointF(0, source->height())).y() < view->height());
            QTest::qWait(80);
            scroll();
        }
        QVERIFY(field(targetBlock, 0)->mapToItem(view, QPointF()).y() < -view->height());

        auto *handle
            = quickItemByName(root,
                              levelHandle ? QStringLiteral("listLevelReorderHandle-%1-0-0").arg(sourceBlock)
                                          : QStringLiteral("listReorderHandle-%1-%2").arg(sourceBlock).arg(sourceItem));
        QVERIFY(handle);
        const QPoint from      = handle->mapToScene(QPointF(handle->width() / 2, handle->height() / 2)).toPoint();
        const int    direction = crossList ? -1 : 1;
        const QPoint start     = from + QPoint(0, direction * 16);
        const int    stop      = crossList ? qMax(1, last->mapToScene(QPointF()).toPoint().y() - 30)
                                           : heading->mapToScene(QPointF(0, heading->height() / 2)).toPoint().y();
        QTest::mouseMove(quick, from);
        const qreal      dragStartY = view->property("contentY").toReal();
        ContentYRecorder dragScroll(view);
        const bool       checkDragScroll = !crossList && atBottom;
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, from);
        moveMouseAlong(quick, from, start, 4);
        QTRY_VERIFY(controller->property("dragging").toBool());
        QCOMPARE(controller->property("wholeListBlockDrag").toBool(), crossList);
        if (!crossList)
            QTest::qWait(220);
        const auto atTarget = [&] {
            if (nearHeading)
                return headingDelegate->property("reorderTargetBefore").toBool();
            return controller->property("targetKind").toString() == QStringLiteral("list")
                && controller->property("targetBlock").value<QObject *>() == targetList
                && controller->property("targetItem").toInt() == count;
        };
        QPoint drop = start;
        for (int y = start.y() + direction; !atTarget() && direction * (stop - y) >= 0; y += direction) {
            drop.setY(y);
            QTest::mouseMove(quick, drop, 1);
            QCoreApplication::processEvents();
        }
        QVERIFY2(atTarget(), "The pointer never reached the requested drop boundary");
        QTest::qWait(220);
        QVERIFY(atTarget());
        if (checkDragScroll) {
            QTest::mouseMove(quick, from);
            QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
            QTest::qWait(220);
            QTest::mouseMove(quick, drop);
            QTRY_VERIFY(atTarget());
            QTest::qWait(220);
            QVERIFY2(dragScroll.within(dragStartY, 1), qPrintable(dragScroll.trace()));
        }

        if (crossList)
            expectedItems.append(QStringLiteral("ff"));
        else
            expectedItems.move(sourceItem, count - 1);
        const QPersistentModelIndex targetIndex(editor.model()->index(targetBlock));
        const QPersistentModelIndex headingIndex(editor.model()->index(headingBlock));
        const QPersistentModelIndex sourceIndex(editor.model()->index(sourceBlock));
        const QPersistentModelIndex followingIndex(editor.model()->index(headingBlock + (crossList ? 2 : 1)));
        const int                   neighborIndex = crossList ? count - 1 : sourceItem - 1;
        QPointer<QQuickItem>        neighbor(field(targetBlock, neighborIndex)), moved(source), tail(last);
        QVERIFY(neighbor && tail);
        const auto *document = neighbor->property("textDocument").value<QQuickTextDocument *>();
        const qreal initialY = view->property("contentY").toReal();
        const qreal maxScroll
            = (crossList ? controller->property("structuralDraggedHeight").toReal() + 3 * last->height()
                         : 3 * source->height())
            + 1;
        QSignalSpy       removed(editor.model(), &QAbstractItemModel::rowsRemoved);
        QSignalSpy       inserted(editor.model(), &QAbstractItemModel::rowsInserted);
        QSignalSpy       updated(editor.model(), &QAbstractItemModel::dataChanged);
        QSignalSpy       resets(editor.model(), &QAbstractItemModel::modelReset);
        ContentYRecorder recorder(view);
        QTest::mouseRelease(quick, Qt::LeftButton, Qt::NoModifier, drop);
        QTRY_VERIFY(!controller->property("dragging").toBool());
        QTest::qWait(100);
        if (checkDragScroll)
            QVERIFY2(dragScroll.within(dragStartY, 1), qPrintable(dragScroll.trace()));
        QVERIFY2(recorder.within(initialY, maxScroll), qPrintable(recorder.trace()));
        QVERIFY(targetIndex.isValid() && headingIndex.isValid() && followingIndex.isValid());
        QCOMPARE(targetIndex.data(NoteBlockModel::ItemsRole).toStringList(), expectedItems);
        QCOMPARE(targetIndex.data(NoteBlockModel::IndentsRole).toList().last().toInt(), 0);
        QCOMPARE(headingIndex.row(), headingBlock);
        QCOMPARE(editor.model()->blockTypeAt(headingBlock), int(NoteBlockModel::Heading));
        QCOMPARE(followingIndex.row(), headingBlock + 1);
        auto *destination = field(targetBlock, expectedItems.size() - 1);
        QVERIFY(destination && destination->hasActiveFocus());
        QCOMPARE(destination->property("cursorPosition").toInt(), sourceFocused ? cursor : 0);
        QVERIFY(neighbor);
        QCOMPARE(field(targetBlock, neighborIndex), neighbor.data());
        QCOMPARE(neighbor->property("textDocument").value<QQuickTextDocument *>(), document);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(inserted.count(), 0);
        QCOMPARE(removed.count(), crossList ? 1 : 0);
        if (crossList) {
            QVERIFY(!sourceIndex.isValid());
            QCOMPARE(editor.model()->rowCount(), 5);
            QCOMPARE(editor.model()->blockTextAt(sourceBlock), QStringLiteral("ff"));
            QCOMPARE(removed.first().at(1).toInt(), sourceBlock);
            QCOMPARE(removed.first().at(2).toInt(), sourceBlock);
        } else {
            QCOMPARE(destination, moved.data());
            QVERIFY(tail);
            if (penultimate)
                QCOMPARE(field(targetBlock, sourceItem), tail.data());
            if (!penultimate && !nested)
                QCOMPARE(updated.count(), 0);
        }
    }

    void draggingLastListItemKeepsFollowingBlocksStationary()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist drag"));
        note.setText(QStringLiteral("- [ ] First\n- [ ] Last\n\n## Heading\n\nParagraph"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(600, 520);
        host.show();
        auto *quick = host.quickView();
        auto *root  = qobject_cast<QQuickItem *>(quick->rootObject());
        QVERIFY(root);
        auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
        QVERIFY(controller);
        QQuickItem *handle    = nullptr;
        QQuickItem *heading   = nullptr;
        QQuickItem *paragraph = nullptr;
        QTRY_VERIFY((handle = quickItemByName(root, QStringLiteral("listReorderHandle-1-1"))));
        QTRY_VERIFY((heading = textEditorForBlock(root, 2)));
        QTRY_VERIFY((paragraph = textEditorForBlock(root, 3)));
        const QPoint from = handle->mapToScene(QPointF(handle->width() / 2, handle->height() / 2)).toPoint();
        const QPoint to   = from + QPoint(24, 0);

        QTest::mouseMove(quick, from);
        const auto  yInView    = [root](QQuickItem *item) { return item->mapToItem(root, QPointF()).y(); };
        const qreal headingY   = yInView(heading);
        const qreal paragraphY = yInView(paragraph);
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, from);
        moveMouseAlong(quick, from, to, 6);
        QTRY_VERIFY(controller->property("dragging").toBool());
        QCOMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
        QCOMPARE(controller->property("targetItem").toInt(), 1);
        for (int frame = 0; frame < 15; ++frame) {
            QTest::qWait(16);
            QVERIFY2(qAbs(yInView(heading) - headingY) < 1,
                     qPrintable(QStringLiteral("Heading moved from %1 to %2").arg(headingY).arg(yInView(heading))));
            QVERIFY(qAbs(yInView(paragraph) - paragraphY) < 1);
        }
        QVERIFY(QMetaObject::invokeMethod(controller, "cancelDrag"));
        QTest::mouseRelease(quick, Qt::LeftButton, Qt::NoModifier, to);
    }

    void listEditsAtDocumentTopKeepViewport()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("- one\n    - two\n- three\n\nbody"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title  = nullptr;
        QQuickItem *nested = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        QTRY_VERIFY(
            (nested = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1)));
        auto *blockEditor = ancestorWithProperty(title, "currentFindText");
        QVERIFY(blockEditor);
        QTest::qWait(100);
        const qreal top = blockEditor->property("contentY").toReal();

        // Outdenting restores the viewport it captured; at the very top that
        // position lies inside ListView's top margin and must not be clamped.
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier,
                          nested->mapToItem(root, QPointF(2, nested->height() / 2)).toPoint());
        QTRY_VERIFY(nested->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Home);
        QTest::qWait(50);
        ContentYRecorder recorder(blockEditor);
        QTest::keyClick(host.quickView(), Qt::Key_Backspace);
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::IndentsRole).toList(),
                     QVariantList({ 0, 0, 0 }));
        QTest::qWait(100);
        QVERIFY2(recorder.values.isEmpty() || qAbs(recorder.values.constLast() - top) < 1,
                 qPrintable(QStringLiteral("Outdenting at the top scrolled through %1").arg(recorder.trace())));
        QCOMPARE(blockEditor->property("contentY").toReal(), top);
    }

    void backspacingSeparatorMergesListsIntoResidentDelegate()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("- bullet\n\nx\n\n1. numbered"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QCOMPARE(editor.model()->rowCount(), 4);
        const auto listItemEditor = [root](int item) -> QQuickItem * {
            for (QQuickItem *candidate : textEditors(root))
                if (candidate->property("blockIndex").toInt() == 1
                    && candidate->property("listItemIndex").toInt() == item) {
                    return candidate;
                }
            return nullptr;
        };
        QQuickItem *bullet    = nullptr;
        QQuickItem *separator = nullptr;
        QTRY_VERIFY((bullet = listItemEditor(0)));
        QTRY_VERIFY((separator = textEditorForBlock(root, 2)));
        QPointer<QQuickItem> residentList(ancestorWithProperty(bullet, "itemData"));
        QVERIFY(residentList);

        separator->forceActiveFocus(Qt::MouseFocusReason);
        separator->setProperty("cursorPosition", 1);
        QTRY_VERIFY(separator->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Backspace);
        QTRY_COMPARE(editor.model()->blockTextAt(2), QString());
        QTest::keyClick(host.quickView(), Qt::Key_Backspace);

        QTRY_COMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                 QStringList({ QStringLiteral("bullet"), QStringLiteral("numbered") }));
        QVERIFY2(residentList, "Merging adjacent lists recreated the resident list delegate");
        QQuickItem *merged = nullptr;
        QTRY_VERIFY((merged = listItemEditor(1)) && merged->hasActiveFocus());
        QVariant mergedText;
        QVERIFY(QMetaObject::invokeMethod(merged, "currentPlainText", Q_RETURN_ARG(QVariant, mergedText)));
        QCOMPARE(mergedText.toString(), QStringLiteral("numbered"));
        QTRY_COMPARE(merged->property("cursorPosition").toInt(), merged->property("length").toInt());
    }

    void tableBordersUseSinglePixelTextColorGrid()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("| First | Second |\n| --- | --- |\n| value | value |"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Table));
        host.resize(520, 420);
        host.show();

        QList<QQuickItem *> tableCells;
        QTRY_VERIFY(([&]() {
            tableCells.clear();
            QList<QQuickItem *> pending { qobject_cast<QQuickItem *>(host.quickView()->rootObject()) };
            while (!pending.isEmpty()) {
                QQuickItem *candidate = pending.takeLast();
                if (!candidate)
                    continue;
                if (candidate->property("tableCell").toBool())
                    tableCells.append(candidate);
                pending.append(candidate->childItems());
            }
            return tableCells.size() == 4;
        })());

        QQuickItem    *tableCell = tableCells.constFirst();
        const QColor   border    = tableCell->property("gridBorderColor").value<QColor>();
        const QPalette palette   = tableCell->property("palette").value<QPalette>();
        const QColor   text      = palette.color(QPalette::Text);
        QVERIFY(border.isValid());
        QVERIFY(text.isValid());
        QVERIFY(qAbs(border.redF() - text.redF()) < 0.01);
        QVERIFY(qAbs(border.greenF() - text.greenF()) < 0.01);
        QVERIFY(qAbs(border.blueF() - text.blueF()) < 0.01);
        QVERIFY(qAbs(border.alphaF() - 0.28) < 0.01);

        int rightBorderOwners  = 0;
        int bottomBorderOwners = 0;
        for (QQuickItem *cell : std::as_const(tableCells)) {
            const int  column      = cell->property("columnIndex").toInt();
            const int  row         = cell->property("tableRow").toInt();
            const bool drawsRight  = cell->property("drawsRightGridBorder").toBool();
            const bool drawsBottom = cell->property("drawsBottomGridBorder").toBool();
            QCOMPARE(drawsRight, column == 1);
            QCOMPARE(drawsBottom, row == 1);
            rightBorderOwners += drawsRight;
            bottomBorderOwners += drawsBottom;
        }
        QCOMPARE(rightBorderOwners, 2);
        QCOMPARE(bottomBorderOwners, 2);
    }

    void tableColumnsUseCachedIntrinsicWidths()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        // Font weight is not required to change glyph advances (Segoe UI on
        // Windows can report identical widths for regular and bold text). Use
        // different text lengths so this cache/distribution test is independent
        // of the platform font while still exercising rich text in the cell.
        note.setText(QStringLiteral("| A | B |\n| --- | --- |\n| iiiiiiii | **iiiiiiiiiiiiiiiiiiiiiiii** |"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Table));
        host.resize(620, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);

        QList<QQuickItem *> cells;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 4;
        })());
        QTRY_VERIFY(cells.at(2)->property("comfortableWidth").toReal() > 0);
        QTRY_VERIFY(cells.at(3)->property("comfortableWidth").toReal() > 0);

        const qreal narrowWidth = cells.at(2)->property("comfortableWidth").toReal();
        const qreal wideWidth   = cells.at(3)->property("comfortableWidth").toReal();
        QVERIFY2(wideWidth > narrowWidth,
                 qPrintable(QStringLiteral("wide=%1 narrow=%2").arg(wideWidth).arg(narrowWidth)));
        QTRY_VERIFY(cells.at(1)->width() > cells.at(0)->width());
        QVERIFY(qAbs(cells.at(0)->width() - cells.at(2)->width()) < 0.5);
        QVERIFY(qAbs(cells.at(1)->width() - cells.at(3)->width()) < 0.5);

        editor.model()->setTableCell(1, 2, QStringLiteral("iiii\niiii"));
        QTRY_VERIFY(cells.at(2)->property("comfortableWidth").toReal() < narrowWidth - 0.25);

        const QList<qreal> intrinsicBeforeResize { cells.at(0)->property("comfortableWidth").toReal(),
                                                   cells.at(1)->property("comfortableWidth").toReal(),
                                                   cells.at(2)->property("comfortableWidth").toReal(), wideWidth };
        const qreal        totalWidthBeforeResize = cells.at(0)->width() + cells.at(1)->width();
        host.resize(820, 420);
        QTRY_VERIFY(cells.at(0)->width() + cells.at(1)->width() > totalWidthBeforeResize);
        for (int index = 0; index < cells.size(); ++index)
            QCOMPARE(cells.at(index)->property("comfortableWidth").toReal(), intrinsicBeforeResize.at(index));

        cells.at(2)->forceActiveFocus(Qt::MouseFocusReason);
        cells.at(2)->setProperty("text", QString(160, QLatin1Char('i')));
        QTRY_VERIFY(cells.at(2)->property("comfortableWidth").toReal() > wideWidth * 2);
        QTRY_VERIFY(cells.at(0)->width() > cells.at(1)->width());

        editor.model()->insertTableRow(1, 2);
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 6;
        })());
        for (QQuickItem *cell : std::as_const(cells))
            QTRY_VERIFY(cell->property("comfortableWidth").toReal() > 0);
    }

    // Profiling aid, skipped unless ANYKEEP_TABLE_OPEN_BENCHMARK is set: opens
    // a note with a 4x44 table, the size where opening took seconds.
    void tableNoteOpenBenchmark()
    {
        if (qEnvironmentVariableIsEmpty("ANYKEEP_TABLE_OPEN_BENCHMARK"))
            QSKIP("Set ANYKEEP_TABLE_OPEN_BENCHMARK to run");
        QString markdown
            = QStringLiteral("Intro paragraph\n\n| Name | Value | Notes | Link |\n| --- | --- | --- | --- |\n");
        for (int row = 0; row < 43; ++row)
            markdown += QStringLiteral(
                            "| item %1 | **%2** | some longer text in row %1 | [site](https://example.org/%1) |\n")
                            .arg(row)
                            .arg(row * 17);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(markdown, Note::Markdown);
        DraftManager  drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor    editor(note, drafts);
        QElapsedTimer timer;
        timer.start();
        DesktopNoteEditorHost host(&editor);
        host.resize(900, 1400);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QTRY_VERIFY_WITH_TIMEOUT(tableCellEditors(root, 2).size() == 176, 30000);
        const qint64 created = timer.elapsed();
        for (int turn = 0; turn < 20; ++turn)
            QCoreApplication::processEvents();
        qInfo().noquote() << "table open: cells after" << created << "ms, settled after" << timer.elapsed() << "ms";
    }

    void noteScrollBarIsDrawnByTheEditorUnderAnyStyle()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        QString text;
        for (int line = 0; line < 80; ++line)
            text += QStringLiteral("line %1\n\n").arg(line);
        note.setText(text, Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(420, 320);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        auto *view = qobject_cast<QQuickItem *>(ancestorWithProperty(body, "currentFindText"));
        QVERIFY(view);
        QQuickItem *scrollBar = nullptr;
        for (QQuickItem *child : view->findChildren<QQuickItem *>()) {
            if (child->inherits("QQuickScrollBar") && child->parentItem() == view) {
                scrollBar = child;
                break;
            }
        }
        QVERIFY(scrollBar);
        QTRY_VERIFY(scrollBar->isVisible());
        // A style's own scrollbar must not be drawn under the editor's thumb
        // (KDE's org.kde.desktop draws a native Breeze one there).
        QVERIFY(!scrollBar->property("background").value<QQuickItem *>());
        QVERIFY2(scrollBar->width() <= 10.5, qPrintable(QString::number(scrollBar->width())));

        // Scrolling runs the style's position handlers against our thumb.
        view->setProperty("contentY", 200);
        QTRY_VERIFY(scrollBar->property("position").toReal() > 0);
    }

    void tableHeadersWrapBetweenWordsUnlessTheTableCannotFit()
    {
        // A long third column used to squeeze the second one below its header
        // word, which then wrapped letter by letter.
        QString longText;
        for (int word = 0; word < 30; ++word)
            longText += QStringLiteral("commentary ");
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("| Name | Category | Commentary |\n| --- | --- | --- |\n| a | b | %1 |\n")
                         .arg(longText.trimmed()),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(620, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QList<QQuickItem *> cells;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 6;
        })());
        for (int column = 0; column < 3; ++column) {
            QQuickItem *header = cells.at(column);
            QTRY_VERIFY(header->width() + 0.5 >= header->property("wordWidth").toReal());
            QCOMPARE(header->property("lineCount").toInt(), 1);
        }

        // Too narrow for the header words: the table still fits the note.
        host.resize(170, 420);
        QQuickItem *grid = cells.first()->parentItem();
        QTRY_VERIFY(([&]() {
            qreal total = 0;
            for (int column = 0; column < 3; ++column)
                total += cells.at(column)->width();
            return total <= grid->width() + 1 && grid->width() < 170;
        })());
        bool broken = false;
        for (int column = 0; column < 3; ++column)
            broken = broken || cells.at(column)->width() + 0.5 < cells.at(column)->property("wordWidth").toReal();
        QVERIFY(broken);
    }

    void inlineCodeFollowsEditorFontChanges()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("NoteBlockTextArea\\.qml:\\d+: TypeError:")));
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("Text with `code` here\n\n| A | B |\n| --- | --- |\n| x | `cell code` |\n\n"
                                    "> Quote with `code` here"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        QFont                 font = QGuiApplication::font();
        font.setPointSizeF(10.6);
        host.platformBackend()->setEditorFont(font);
        host.resize(620, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem         *body  = nullptr;
        QQuickItem         *quote = nullptr;
        QList<QQuickItem *> cells;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 2);
            return cells.size() == 4;
        })());
        QTRY_VERIFY((quote = textEditorForBlock(root, 3)));

        // The size inline code gets from a fresh import with the document's font.
        const auto importedCodeSize = [](QTextDocument *document) {
            QTextDocument probe;
            probe.setDefaultFont(document->defaultFont());
            probe.setMarkdown(QStringLiteral("`x`"), QTextDocument::MarkdownDialectGitHub);
            for (auto it = probe.begin().begin(); !it.atEnd(); ++it) {
                if (it.fragment().charFormat().fontFixedPitch())
                    return it.fragment().charFormat().fontPointSize();
            }
            return qreal(-1);
        };
        const auto codeMatchesFont = [&](QQuickItem *item) {
            auto *document = item->property("textDocument").value<QQuickTextDocument *>()->textDocument();
            for (auto block = document->begin(); block.isValid(); block = block.next()) {
                for (auto it = block.begin(); !it.atEnd(); ++it) {
                    const auto format = it.fragment().charFormat();
                    if (format.fontFixedPitch())
                        return qFuzzyCompare(format.fontPointSize(), importedCodeSize(document));
                }
            }
            return false;
        };
        QVERIFY(codeMatchesFont(body));
        QVERIFY(codeMatchesFont(cells.at(3)));
        QVERIFY(codeMatchesFont(quote));

        QFont larger = font;
        larger.setPointSizeF(13.2);
        host.platformBackend()->setEditorFont(larger);
        QTRY_VERIFY(codeMatchesFont(body));
        QTRY_VERIFY(codeMatchesFont(cells.at(3)));
        QTRY_VERIFY(codeMatchesFont(quote));
        // The text itself is unchanged: nothing to commit or to undo.
        QCOMPARE(editor.model()->blockTextAt(1), QStringLiteral("Text with `code` here"));
    }

    void tableDragSelectionOrdersEditorsOncePerGesture()
    {
        QString markdown = QStringLiteral("| A | B | C | D |\n| --- | --- | --- | --- |\n");
        for (int row = 0; row < 8; ++row)
            markdown += QStringLiteral("| a%1 | b%1 | c%1 | d%1 |\n").arg(row);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(markdown, Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(620, 520);
        host.show();
        auto *quick = host.quickView();
        auto *root  = qobject_cast<QQuickItem *>(quick->rootObject());
        QVERIFY(root);

        QList<QQuickItem *> cells;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 36;
        })());
        auto *blockEditor = ancestorWithProperty(cells.first(), "currentFindText");
        QVERIFY(blockEditor);

        // Drag from the first data cell across its row and down the table.
        const auto centre = [](QQuickItem *cell) {
            return cell->mapToScene(QPointF(cell->width() * 0.5, cell->height() * 0.5)).toPoint();
        };
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, centre(cells.at(4)));
        const int passesAtPress = blockEditor->property("editorOrderPasses").toInt();
        for (int cell : { 5, 6, 7, 11, 15, 19, 23, 27 })
            QTest::mouseMove(quick, centre(cells.at(cell)), 5);
        const int passesDuringDrag = blockEditor->property("editorOrderPasses").toInt() - passesAtPress;
        QTest::mouseRelease(quick, Qt::LeftButton, Qt::NoModifier, centre(cells.at(27)));

        QVERIFY(blockEditor->property("selectionSpansEditors").toBool());
        QVERIFY(cells.at(5)->property("selectedText").toString().size() > 0);
        // Before the gesture cache every move sorted all editors twice.
        QVERIFY2(passesDuringDrag <= 1, qPrintable(QString::number(passesDuringDrag)));
    }

    void codeBlockBorderUsesTableGridColor()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("```cpp\nint main() {}\n```"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::CodeBlock));
        host.resize(520, 420);
        host.show();

        QQuickItem *codeBlock = nullptr;
        QTRY_VERIFY(([&]() {
            QList<QQuickItem *> pending { qobject_cast<QQuickItem *>(host.quickView()->rootObject()) };
            while (!pending.isEmpty()) {
                QQuickItem *candidate = pending.takeLast();
                if (!candidate)
                    continue;
                if (candidate->objectName() == QLatin1String("codeBlock")) {
                    codeBlock = candidate;
                    return true;
                }
                pending.append(candidate->childItems());
            }
            return false;
        })());
        const QColor border = codeBlock->property("codeBorderColor").value<QColor>();
        const QColor text   = codeBlock->property("codeTextColor").value<QColor>();
        QVERIFY(border.isValid());
        QVERIFY(text.isValid());
        QVERIFY(qAbs(border.redF() - text.redF()) < 0.01);
        QVERIFY(qAbs(border.greenF() - text.greenF()) < 0.01);
        QVERIFY(qAbs(border.blueF() - text.blueF()) < 0.01);
        QVERIFY(qAbs(border.alphaF() - 0.28) < 0.01);

        auto *wrapButton = quickItemByName(codeBlock, QStringLiteral("wrapCodeButton"));
        auto *codeEditor = textEditorForBlock(qobject_cast<QQuickItem *>(host.quickView()->rootObject()), 1);
        QVERIFY(wrapButton);
        QVERIFY(codeEditor);
        QVERIFY(wrapButton->property("checkable").toBool());
        auto *wrapActions = wrapButton->parentItem() ? wrapButton->parentItem()->parentItem() : nullptr;
        QVERIFY(wrapActions);
        QVERIFY(wrapActions->setProperty("revealRequested", true));
        QTRY_VERIFY(wrapButton->property("enabled").toBool());
        QVERIFY(!codeBlock->property("lineWrapEnabled").toBool());
        const int     noWrapMode         = codeEditor->property("wrapMode").toInt();
        const QString contentsBeforeWrap = editor.model()->contents();
        const auto    wrapButtonCenter
            = wrapButton->mapToScene(QPointF(wrapButton->width() / 2.0, wrapButton->height() / 2.0)).toPoint();
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier, wrapButtonCenter);
        QTRY_VERIFY(codeBlock->property("lineWrapEnabled").toBool());
        QTRY_VERIFY(codeEditor->property("wrapMode").toInt() != noWrapMode);
        QCOMPARE(editor.model()->contents(), contentsBeforeWrap);
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier, wrapButtonCenter);
        QTRY_VERIFY(!codeBlock->property("lineWrapEnabled").toBool());
        QTRY_COMPARE(codeEditor->property("wrapMode").toInt(), noWrapMode);
        QCOMPARE(editor.model()->contents(), contentsBeforeWrap);
    }

    void codeBlockCopyIsAlwaysVisibleAndLanguageRevealsOnHover()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("```cpp\nint main() {}\n```"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *codeBlock       = nullptr;
        QQuickItem *copyButton      = nullptr;
        QQuickItem *wrapButton      = nullptr;
        QQuickItem *languageControl = nullptr;
        QTRY_VERIFY((codeBlock = quickItemByName(root, QStringLiteral("codeBlock"))));
        QTRY_VERIFY((copyButton = quickItemByName(codeBlock, QStringLiteral("copyCodeButton"))));
        QTRY_VERIFY((wrapButton = quickItemByName(codeBlock, QStringLiteral("wrapCodeButton"))));
        QTRY_VERIFY((languageControl = quickItemByName(codeBlock, QStringLiteral("codeLanguageSelector"))));
        auto *codeActions = wrapButton->parentItem() ? wrapButton->parentItem()->parentItem() : nullptr;
        QVERIFY(codeActions);
        QTest::mouseMove(host.quickView(), QPoint(2, 2), 10);
        QTRY_VERIFY(!codeActions->property("revealRequested").toBool());
        QTRY_VERIFY(!codeActions->isVisible());
        QVERIFY(copyButton->isVisible());
        QVERIFY(!wrapButton->isVisible());
        QVERIFY(!languageControl->isVisible());

        QGuiApplication::clipboard()->clear();
        clickQuickItem(host.quickView(), copyButton);
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("int main() {}"));

        const QPoint hoverPoint
            = codeBlock->mapToScene(QPointF(codeBlock->width() / 2.0, codeBlock->height() / 2.0)).toPoint();
        QTest::mouseMove(host.quickView(), hoverPoint, 10);
        QTRY_VERIFY(codeActions->property("revealRequested").toBool());
        QTRY_VERIFY(wrapButton->isVisible());
        QTRY_VERIFY(languageControl->isVisible());
        QTest::mouseMove(host.quickView(), QPoint(2, 2), 10);
        QTRY_VERIFY(!codeActions->isVisible());
        QVERIFY(copyButton->isVisible());
    }

    void codeBlockTouchKeepsCopyAndUsesOverflowMenu()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("```cpp\nint main() {}\n```"), Note::Markdown);
        DraftManager                 drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor                   editor(note, drafts);
        DesktopEditorPlatformBackend platform(&editor);
        QQuickView                   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 420);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("platformBackend"), QVariant::fromValue(&platform) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *root = view.rootObject();
        QVERIFY(root);
        QQuickItem *codeBlock  = nullptr;
        QQuickItem *copyButton = nullptr;
        QQuickItem *menuButton = nullptr;
        QQuickItem *wrapButton = nullptr;
        QTRY_VERIFY((codeBlock = quickItemByName(root, QStringLiteral("codeBlock"))));
        QTRY_VERIFY((copyButton = quickItemByName(codeBlock, QStringLiteral("copyCodeButton"))));
        QTRY_VERIFY((menuButton = quickItemByName(codeBlock, QStringLiteral("codeMenuButton"))));
        QQuickItem *menuGlyph = menuButton->property("contentItem").value<QQuickItem *>();
        QVERIFY(menuGlyph);
        QCOMPARE(menuGlyph->property("fallbackName").toString(), QStringLiteral("view-more-vertical-symbolic.svg"));
        QTRY_VERIFY((wrapButton = quickItemByName(codeBlock, QStringLiteral("wrapCodeButton"))));
        auto *codeActions = wrapButton->parentItem() ? wrapButton->parentItem()->parentItem() : nullptr;
        QVERIFY(codeActions);
        QVERIFY(copyButton->isVisible());
        QVERIFY(menuButton->isVisible());
        QVERIFY(!codeActions->isVisible());

        QGuiApplication::clipboard()->clear();
        clickQuickItem(&view, copyButton);
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("int main() {}"));

        clickQuickItem(&view, menuButton);
        QObject *menu = codeBlock->property("optionsMenu").value<QObject *>();
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("visible").toBool());
        QCOMPARE(menu->property("count").toInt(), 2);
        QTRY_VERIFY(menu->property("width").toReal() > 280);
        QVERIFY(menu->property("width").toReal() <= root->width() - 32);
        QVERIFY(menu->property("y").toReal() >= 48);
        QVERIFY(menu->property("y").toReal() + menu->property("height").toReal() <= root->height() - 48 + 1);
        QQuickItem *menuContent = menu->property("contentItem").value<QQuickItem *>();
        QVERIFY(menuContent);
        QQuickItem *wrapItem = nullptr;
        QTRY_VERIFY((wrapItem = quickItemByName(menuContent, QStringLiteral("codeWrapMenuItem"))));
        QCOMPARE(wrapItem->property("text").toString(), QStringLiteral("Wrap lines"));
        QVERIFY(!quickItemByName(menuContent, QStringLiteral("codeLanguageMenuItem-")));
        QObject *languageMenu = menu->findChild<QObject *>(QStringLiteral("codeLanguageMenu"));
        QVERIFY(languageMenu);
        QCOMPARE(languageMenu->property("title").toString(), QStringLiteral("Language"));
        QVERIFY(languageMenu->property("count").toInt() > 2);
        const auto findLanguageEntry = [](auto &&self, QQuickItem *item) -> QQuickItem * {
            if (!item)
                return nullptr;
            if (item->property("text").toString() == QLatin1String("Language"))
                return item;
            for (QQuickItem *child : item->childItems()) {
                if (QQuickItem *found = self(self, child))
                    return found;
            }
            return nullptr;
        };
        QQuickItem *languageEntry = nullptr;
        QTRY_VERIFY((languageEntry = findLanguageEntry(findLanguageEntry, menuContent)));
        clickQuickItem(&view, languageEntry);
        QTRY_VERIFY(languageMenu->property("visible").toBool());
        QTRY_VERIFY(languageMenu->property("width").toReal() > 280);
        QTRY_VERIFY(languageMenu->property("height").toReal() <= root->height() - 96);
        QQuickItem *languageContent = languageMenu->property("contentItem").value<QQuickItem *>();
        QVERIFY(languageContent);
        const QPointF languageTop = languageContent->mapToItem(root, QPointF(0, 0));
        QVERIFY(languageTop.y() >= 48);
        QVERIFY(languageTop.y() + languageMenu->property("height").toReal() <= root->height() - 48 + 1);
        QQuickItem *languageItem = nullptr;
        QTRY_VERIFY((languageItem = quickItemByName(languageContent, QStringLiteral("codeLanguageMenuItem-"))));
        clickQuickItem(&view, languageItem);
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::LanguageRole).toString(),
                     QString());
    }

    void codeBlockTabAndShiftTabAdjustSelectedLineIndentation()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("```qml\n    Item {\n        width: 10\n    }\n```"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *code = nullptr;
        QTRY_VERIFY((code = textEditorForBlock(root, 1)) && code->property("codeDocument").toBool());
        code->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(code->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(code, "select", Q_ARG(int, 0), Q_ARG(int, code->property("length").toInt())));

        QTest::keyClick(host.quickView(), Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString(),
                     QStringLiteral("Item {\n    width: 10\n}"));

        QTest::keyClick(host.quickView(), Qt::Key_Tab);
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString(),
                     QStringLiteral("    Item {\n        width: 10\n    }"));
    }

    void listToolbarSelectionBindingStaysStable_data()
    {
        QTest::addColumn<QString>("markdown");
        QTest::newRow("bullet-list") << QStringLiteral("- first\n- second\n- third");
        QTest::newRow("ordered-list") << QStringLiteral("1. first\n2. second\n3. third");
        QTest::newRow("checklist") << QStringLiteral("- [ ] first\n- [x] second\n- [ ] third");
    }

    void listToolbarSelectionBindingStaysStable()
    {
        QFETCH(QString, markdown);
        // Opening a short list used to make the toolbar's selection query
        // mutate its own binding dependencies while registering the editors.
        QTest::failOnWarning(
            QRegularExpression(QStringLiteral("Binding loop detected for property \"multiListItemSelection\"")));
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(markdown, Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        const QString         originalContents = editor.model()->contents();
        DesktopNoteEditorHost host(&editor);
        host.resize(620, 420);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *first  = nullptr;
        QQuickItem *second = nullptr;
        QQuickItem *third  = nullptr;
        QTRY_VERIFY(
            (first = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 0)));
        QTRY_VERIFY(
            (second = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1)));
        QTRY_VERIFY(
            (third = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 2)));
        auto *blockEditor = ancestorWithProperty(first, "currentFindText");
        QVERIFY(blockEditor);
        auto *folderButton = quickItemByName(root, QStringLiteral("editorFolderPickerButton"));
        QVERIFY(folderButton);
        auto *toolbar = ancestorWithProperty(folderButton, "multiListItemSelection");
        QVERIFY(toolbar);
        QVERIFY(!toolbar->property("multiListItemSelection").toBool());

        first->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(first->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(first, "select", Q_ARG(int, 1), Q_ARG(int, 3)));
        QVERIFY(!toolbar->property("multiListItemSelection").toBool());
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "applyDocumentSelection", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(first))),
            Q_ARG(QVariant, 1), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(second))),
            Q_ARG(QVariant, 3), Q_ARG(QVariant, false)));
        QTRY_VERIFY(toolbar->property("multiListItemSelection").toBool());

        // The toolbar must update when a multi-item selection becomes a
        // single-item selection, even though selected text still remains.
        QVERIFY(QMetaObject::invokeMethod(first, "deselect"));
        QTRY_VERIFY(!toolbar->property("multiListItemSelection").toBool());
        QVERIFY(second->property("selectionStart") != second->property("selectionEnd"));
        QVERIFY(QMetaObject::invokeMethod(first, "select", Q_ARG(int, 1), Q_ARG(int, 3)));
        QTRY_VERIFY(toolbar->property("multiListItemSelection").toBool());
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "clearDocumentSelection"));
        QTRY_VERIFY(!toolbar->property("multiListItemSelection").toBool());
        QCOMPARE(editor.model()->contents(), originalContents);
    }

    void consecutiveListToolbarFormatsPreserveTextAndSelection_data()
    {
        QTest::addColumn<bool>("reverseSelection");
        QTest::addColumn<QString>("firstStyle");
        QTest::addColumn<bool>("mixedContent");
        for (const QString &style : { QStringLiteral("bold"), QStringLiteral("italic"), QStringLiteral("underline") }) {
            QTest::newRow(qPrintable(style + QStringLiteral("-forward"))) << false << style << false;
            QTest::newRow(qPrintable(style + QStringLiteral("-backward"))) << true << style << false;
        }
        QTest::newRow("code-links-and-literal-markup") << false << QStringLiteral("bold") << true;
    }

    void consecutiveListToolbarFormatsPreserveTextAndSelection()
    {
        QFETCH(bool, reverseSelection);
        QFETCH(QString, firstStyle);
        QFETCH(bool, mixedContent);
        QStringList texts { QStringLiteral("Сходить в магазин"), QStringLiteral("Купить шоколадку"),
                            QStringLiteral("Съездить на экскурсию") };
        QStringList markdownItems = texts;
        if (mixedContent) {
            texts
                = { QStringLiteral("<em> &amp; [item]"),
                    QStringLiteral("one %1 & two %2").arg(QChar(0xe300), QChar(0xe301)), QStringLiteral("Visit site") };
            markdownItems = { QStringLiteral("\\<em\\> \\&amp; \\[item\\]"),
                              QStringLiteral("`one %1` & `two %2`").arg(QChar(0xe300), QChar(0xe301)),
                              QStringLiteral("[Visit site](https://example.org)") };
        }
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("- [ ] ") + markdownItems.join(QStringLiteral("\n- [ ] ")), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(620, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QList<QQuickItem *>    items;
        QList<QTextDocument *> documents;
        for (int index = 0; index < texts.size(); ++index) {
            QQuickItem *item = nullptr;
            QTRY_VERIFY(
                (item = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", index)));
            items << item;
            auto *quickDocument = item->property("textDocument").value<QQuickTextDocument *>();
            QVERIFY(quickDocument);
            documents << quickDocument->textDocument();
        }
        auto *blockEditor = ancestorWithProperty(items.first(), "currentFindText");
        QVERIFY(blockEditor);
        auto *folderButton = quickItemByName(root, QStringLiteral("editorFolderPickerButton"));
        QVERIFY(folderButton);
        auto *toolbar = ancestorWithProperty(folderButton, "multiListItemSelection");
        QVERIFY(toolbar);
        auto *anchor = reverseSelection ? items.last() : items.first();
        auto *focus  = reverseSelection ? items.first() : items.last();
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "applyDocumentSelection", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(anchor))),
            Q_ARG(QVariant, reverseSelection ? texts.last().size() : 0),
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(focus))),
            Q_ARG(QVariant, reverseSelection ? 0 : texts.last().size()), Q_ARG(QVariant, false)));
        QTRY_VERIFY(focus->hasActiveFocus());

        const QStringList  styles { firstStyle, QStringLiteral("strike"), QStringLiteral("strike"), firstStyle };
        QList<QStringList> snapshots {
            editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList()
        };
        for (int step = 0; step < styles.size(); ++step) {
            QVariant applied;
            QVERIFY(QMetaObject::invokeMethod(toolbar, "formatSelection", Q_RETURN_ARG(QVariant, applied),
                                              Q_ARG(QVariant, styles.at(step))));
            QVERIFY(applied.toBool());
            QCoreApplication::processEvents();
            for (int index = 0; index < texts.size(); ++index) {
                QCOMPARE(items.at(index)->property("textDocument").value<QQuickTextDocument *>()->textDocument(),
                         documents.at(index));
                QCOMPARE(documents.at(index)->toPlainText(), texts.at(index));
                QCOMPARE(items.at(index)->property("selectedText").toString(), texts.at(index));
                QCOMPARE(items.at(index)->property("selectionStart").toInt(), 0);
                QCOMPARE(items.at(index)->property("selectionEnd").toInt(), texts.at(index).size());
                for (int position = 0; position < texts.at(index).size(); ++position) {
                    QTextCursor cursor(documents.at(index));
                    cursor.setPosition(position);
                    cursor.setPosition(position + 1, QTextCursor::KeepAnchor);
                    QVERIFY2((cursor.charFormat().fontWeight() >= QFont::Bold)
                                 == (firstStyle == QLatin1String("bold") && step < 3),
                             qPrintable(QStringLiteral("Bold mismatch: step=%1 item=%2 position=%3 source=%4")
                                            .arg(step)
                                            .arg(index)
                                            .arg(position)
                                            .arg(editor.model()
                                                     ->data(editor.model()->index(1), NoteBlockModel::ItemsRole)
                                                     .toStringList()
                                                     .join(" | "))));
                    QCOMPARE(cursor.charFormat().fontItalic(), firstStyle == QLatin1String("italic") && step < 3);
                    QCOMPARE(cursor.charFormat().fontUnderline(), firstStyle == QLatin1String("underline") && step < 3);
                    QCOMPARE(cursor.charFormat().fontStrikeOut(), step == 1);
                    if (mixedContent) {
                        QCOMPARE(cursor.charFormat().fontFixedPitch(), index == 1 && (position < 5 || position >= 8));
                        QCOMPARE(cursor.charFormat().anchorHref(),
                                 index == 2 ? QStringLiteral("https://example.org") : QString());
                    }
                }
            }
            snapshots << editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList();
            // Loading a saved note must retain the same valid Markdown, rather
            // than canonicalizing it back to crossed emphasis delimiters.
            NoteBlockModel reopened;
            reopened.load(editor.model()->contents(), true);
            QCOMPARE(reopened.data(reopened.index(1), NoteBlockModel::ItemsRole).toStringList(), snapshots.last());
        }
        if (!mixedContent)
            QCOMPARE(snapshots.last(), texts);
        for (int step = styles.size() - 1; step >= 0; --step) {
            QVERIFY(editor.undo());
            QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     snapshots.at(step));
        }
        QVERIFY(!editor.canUndo());
        for (int step = 1; step < snapshots.size(); ++step) {
            QVERIFY(editor.redo());
            QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     snapshots.at(step));
        }
    }

    void listMenuConvertsCapturedSelectionInPlace_data()
    {
        QTest::addColumn<int>("listType");
        QTest::addColumn<QString>("actionName");
        QTest::addColumn<QString>("scenario");
        QTest::addColumn<bool>("reverse");
        for (const QString &scenario :
             { QStringLiteral("text"), QStringLiteral("cross-block"), QStringLiteral("native-selection-cleared"),
               QStringLiteral("plain-text"), QStringLiteral("single-line"), QStringLiteral("formatted"),
               QStringLiteral("ime-commit") }) {
            QTest::newRow(qPrintable(scenario + "-bullet"))
                << int(NoteBlockModel::BulletList) << QStringLiteral("editorBulletListAction") << scenario << false;
            QTest::newRow(qPrintable(scenario + "-numbered-reverse"))
                << int(NoteBlockModel::NumberedList) << QStringLiteral("editorNumberedListAction") << scenario << true;
            QTest::newRow(qPrintable(scenario + "-task"))
                << int(NoteBlockModel::CheckList) << QStringLiteral("editorTaskListAction") << scenario << false;
        }
    }

    void listMenuConvertsCapturedSelectionInPlace()
    {
        QFETCH(int, listType);
        QFETCH(QString, actionName);
        QFETCH(QString, scenario);
        QFETCH(bool, reverse);
        const bool crossBlock = scenario == QLatin1String("cross-block");
        const bool plainText  = scenario == QLatin1String("plain-text");
        const bool imeCommit  = scenario == QLatin1String("ime-commit");
        const bool singleLine = scenario == QLatin1String("single-line");
        const bool formatted  = scenario == QLatin1String("formatted");
        Note       note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(
            crossBlock      ? QStringLiteral("before\n\nfirst selected\n\n- second selected\n\nlast selected\n\nafter")
                : plainText ? QStringLiteral("before\nfirst selected\nsecond selected\nlast selected\nafter")
                            : QStringLiteral("before\n\nfirst selected\n\nsecond selected\n\nlast selected\n\nafter"),
            plainText ? Note::PlainText : Note::Markdown);
        if (formatted)
            note.setText(QStringLiteral("before\n\n**first selected**\n\n[second "
                                        "selected](https://example.org)\n\n~~last selected~~\n\nafter"),
                         Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        QString               originalContents = editor.model()->contents();
        DesktopNoteEditorHost host(&editor);
        host.resize(1000, 520);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *first = nullptr;
        QQuickItem *last  = nullptr;
        QTRY_VERIFY((first = textEditorForBlock(root, 1)));
        QTRY_VERIFY((last = textEditorForBlock(root, crossBlock ? 3 : 1)));
        auto *blockEditor = ancestorWithProperty(first, "currentFindText");
        QVERIFY(blockEditor);
        if (imeCommit) {
            first->setProperty("androidImeWorkaround", true);
            first->forceActiveFocus(Qt::MouseFocusReason);
            QTRY_VERIFY(first->hasActiveFocus());
            first->setProperty("cursorPosition", first->property("length"));
            QInputMethodEvent preedit(QStringLiteral(" tail"), {});
            QCoreApplication::sendEvent(first, &preedit);
            QInputMethodEvent commit;
            commit.setCommitString(QStringLiteral(" tail"));
            QCoreApplication::sendEvent(first, &commit);
            originalContents += QStringLiteral(" tail");
        }
        QSignalSpy resets(editor.model(), &QAbstractItemModel::modelReset);
        auto      *titleEditor = textEditorForBlock(root, 0);
        QVERIFY(titleEditor);
        const QString firstText
            = first->property("textDocument").value<QQuickTextDocument *>()->textDocument()->toPlainText();
        const QString lastText
            = last->property("textDocument").value<QQuickTextDocument *>()->textDocument()->toPlainText();
        const int start
            = firstText.indexOf(singleLine ? QStringLiteral("second selected") : QStringLiteral("first selected"));
        const int end
            = lastText.indexOf(singleLine ? QStringLiteral("second selected") : QStringLiteral("last selected"))
            + (singleLine ? QStringLiteral("second selected").size() : QStringLiteral("last selected").size());
        QVERIFY(start >= 0);
        QVERIFY(end >= QStringLiteral("last selected").size());
        if (crossBlock) {
            QVERIFY(QMetaObject::invokeMethod(
                blockEditor, "applyDocumentSelection",
                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(reverse ? last : first))),
                Q_ARG(QVariant, reverse ? end : start),
                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(reverse ? first : last))),
                Q_ARG(QVariant, reverse ? start : end), Q_ARG(QVariant, false)));
        } else {
            first->forceActiveFocus(Qt::MouseFocusReason);
            QTRY_VERIFY(first->hasActiveFocus());
            QVERIFY(QMetaObject::invokeMethod(first, "select", Q_ARG(int, reverse ? end : start),
                                              Q_ARG(int, reverse ? start : end)));
        }
        auto *button = quickItemByName(root, QStringLiteral("editorInsertListButton"));
        QVERIFY(button);
        QVERIFY(button->isVisible());
        auto *menu = root->findChild<QObject *>(QStringLiteral("editorListMenu"));
        QVERIFY(menu);
        clickQuickItem(host.quickView(), button);
        QTRY_VERIFY(menu->property("visible").toBool());
        if (scenario == QLatin1String("native-selection-cleared")) {
            // An Android focus/IME handoff may invalidate the native selection
            // while the list-type popup is open. The command still owns the
            // range captured when the toolbar was activated.
            QVERIFY(QMetaObject::invokeMethod(blockEditor, "clearDocumentSelection"));
        }
        auto *action = root->findChild<QQuickItem *>(actionName);
        QVERIFY(action);
        clickQuickItem(host.quickView(), action);
        QCOMPARE(editor.model()->rowCount(), 4);
        QCOMPARE(editor.model()->blockTypeAt(2), listType);
        const QStringList expected = singleLine ? QStringList { QStringLiteral("second selected") }
            : formatted ? QStringList { QStringLiteral("**first selected**"),
                                        QStringLiteral("[second selected](https://example.org)"),
                                        QStringLiteral("~~last selected~~") }
                        : QStringList { QStringLiteral("first selected"), QStringLiteral("second selected"),
                                        QStringLiteral("last selected") };
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::ItemsRole).toStringList(), expected);
        QCOMPARE(editor.model()->blockTextAt(1),
                 singleLine ? QStringLiteral("before\n\nfirst selected") : QStringLiteral("before"));
        QCOMPARE(editor.model()->blockTextAt(3),
                 singleLine      ? QStringLiteral("last selected\n\nafter")
                     : imeCommit ? QStringLiteral("after tail")
                                 : QStringLiteral("after"));
        QCOMPARE(resets.count(), plainText ? 1 : 0);
        if (!plainText)
            QCOMPARE(textEditorForBlock(root, 0), titleEditor);
        QQuickItem *focusedItem  = nullptr;
        const int   focusedIndex = reverse || singleLine ? 0 : expected.size() - 1;
        QTRY_VERIFY((focusedItem = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"),
                                                              "listItemIndex", focusedIndex)));
        QTRY_VERIFY(focusedItem->hasActiveFocus());
        QCOMPARE(focusedItem->property("cursorPosition").toInt(),
                 reverse ? 0 : focusedItem->property("length").toInt());
        const QString converted = editor.model()->contents();
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->contents(), originalContents);
        QCOMPARE(editor.isMarkdown(), !plainText);
        if (!imeCommit)
            QVERIFY(!editor.canUndo());
        QVERIFY(editor.redo());
        QCOMPARE(editor.model()->contents(), converted);
    }

    void listMenuConvertsSelectedItemsWithoutReplacingEditors()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("- [x] keep\n- [ ] first\n- [ ] last\n- [x] keep after"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        const QString         original = editor.model()->contents();
        DesktopNoteEditorHost host(&editor);
        host.resize(1000, 500);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *first = nullptr;
        QQuickItem *last  = nullptr;
        QTRY_VERIFY(
            (first = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1)));
        QTRY_VERIFY((last = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 2)));
        QPointer<QQuickItem> keptFirst(first);
        QPointer<QQuickItem> keptLast(last);
        auto                *view = ancestorWithProperty(first, "currentFindText");
        QVERIFY(view);
        QVERIFY(QMetaObject::invokeMethod(
            view, "applyDocumentSelection", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(first))),
            Q_ARG(QVariant, 0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(last))),
            Q_ARG(QVariant, last->property("length")), Q_ARG(QVariant, false)));
        auto *button = quickItemByName(root, QStringLiteral("editorInsertListButton"));
        auto *menu   = root->findChild<QObject *>(QStringLiteral("editorListMenu"));
        auto *action = root->findChild<QQuickItem *>(QStringLiteral("editorNumberedListAction"));
        QVERIFY(button);
        QVERIFY(menu);
        QVERIFY(action);
        clickQuickItem(host.quickView(), button);
        QTRY_VERIFY(menu->property("visible").toBool());
        clickQuickItem(host.quickView(), action);
        QCOMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemTypesRole).toList(),
                 QVariantList({ int(NoteBlockModel::CheckList), int(NoteBlockModel::NumberedList),
                                int(NoteBlockModel::NumberedList), int(NoteBlockModel::CheckList) }));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::CheckedRole).toList(),
                 QVariantList({ true, false, false, true }));
        QVERIFY(keptFirst);
        QVERIFY(keptLast);
        QCOMPARE(quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 1),
                 keptFirst.data());
        QCOMPARE(quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 2),
                 keptLast.data());
        QTRY_VERIFY(keptLast->hasActiveFocus());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->contents(), original);
        QVERIFY(!editor.canUndo());
    }

    void listMenuRecapturesAfterCancellationAndRepeatedUndo()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("before\n\nfirst\n\nsecond\n\nafter"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        const QString         original = editor.model()->contents();
        DesktopNoteEditorHost host(&editor);
        host.resize(1000, 500);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        auto *button = quickItemByName(root, QStringLiteral("editorInsertListButton"));
        auto *menu   = root->findChild<QObject *>(QStringLiteral("editorListMenu"));
        auto *action = root->findChild<QQuickItem *>(QStringLiteral("editorBulletListAction"));
        QVERIFY(button);
        QVERIFY(menu);
        QVERIFY(action);
        QSignalSpy resets(editor.model(), &QAbstractItemModel::modelReset);
        for (int repeat = 0; repeat < 20; ++repeat) {
            QQuickItem *body = nullptr;
            QTRY_VERIFY((body = textEditorForBlock(root, 1)));
            QTRY_COMPARE(body->property("textDocument").value<QQuickTextDocument *>()->textDocument()->toPlainText(),
                         QStringLiteral("before\nfirst\nsecond\nafter"));
            body->forceActiveFocus(Qt::MouseFocusReason);
            QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 7), Q_ARG(int, 19)));
            clickQuickItem(host.quickView(), button);
            QTRY_VERIFY(menu->property("visible").toBool());
            QVERIFY(QMetaObject::invokeMethod(menu, "close"));
            QTRY_VERIFY(!menu->property("visible").toBool());
            body->forceActiveFocus(Qt::MouseFocusReason);
            const bool oneLine = repeat % 2;
            QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, oneLine ? 13 : 7), Q_ARG(int, 19)));
            clickQuickItem(host.quickView(), button);
            QTRY_VERIFY(menu->property("visible").toBool());
            if (repeat % 3 == 0) {
                auto *view = ancestorWithProperty(body, "currentFindText");
                QVERIFY(view);
                QVERIFY(QMetaObject::invokeMethod(view, "clearDocumentSelection"));
            }
            clickQuickItem(host.quickView(), action);
            QCOMPARE(editor.model()->rowCount(), 4);
            const QStringList expected = oneLine ? QStringList { QStringLiteral("second") }
                                                 : QStringList { QStringLiteral("first"), QStringLiteral("second") };
            QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::ItemsRole).toStringList(),
                     expected);
            QCOMPARE(editor.model()->blockTextAt(3), QStringLiteral("after"));
            QVERIFY(editor.undo());
            QCOMPARE(editor.model()->contents(), original);
            QVERIFY(!editor.canUndo());
        }
        QCOMPARE(resets.count(), 0);
    }

    void listMenuDoesNotInsertAfterItsDocumentChanges()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("before\n\nfirst\n\nsecond\n\nafter"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(1000, 500);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        body->forceActiveFocus(Qt::MouseFocusReason);
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 7), Q_ARG(int, 19)));
        auto *button = quickItemByName(root, QStringLiteral("editorInsertListButton"));
        auto *menu   = root->findChild<QObject *>(QStringLiteral("editorListMenu"));
        auto *action = root->findChild<QQuickItem *>(QStringLiteral("editorBulletListAction"));
        QVERIFY(button);
        QVERIFY(menu);
        QVERIFY(action);
        clickQuickItem(host.quickView(), button);
        QTRY_VERIFY(menu->property("visible").toBool());
        editor.model()->setBlockText(1, QStringLiteral("A different document revision"));
        const QString changed  = editor.model()->contents();
        const QString undoText = editor.undoText();
        clickQuickItem(host.quickView(), action);
        QCOMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->contents(), changed);
        QCOMPARE(editor.undoText(), undoText);
    }

    void listMenuKeepsTheTargetAfterEditorDelegateUnloads()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("before\n\nfirst\n\nsecond\n\nafter\n\n```\n")
                         + QStringLiteral("long code line\n").repeated(180) + QStringLiteral("```\n\nlast"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(1000, 500);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        auto *view = ancestorWithProperty(body, "currentFindText");
        QVERIFY(view);
        view->setProperty("cacheBuffer", 0);
        body->forceActiveFocus(Qt::MouseFocusReason);
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 7), Q_ARG(int, 19)));
        auto *button = quickItemByName(root, QStringLiteral("editorInsertListButton"));
        auto *menu   = root->findChild<QObject *>(QStringLiteral("editorListMenu"));
        auto *action = root->findChild<QQuickItem *>(QStringLiteral("editorBulletListAction"));
        QVERIFY(button);
        QVERIFY(menu);
        QVERIFY(action);
        QPointer<QQuickItem>        retired(body);
        const QPersistentModelIndex codeIndex(editor.model()->index(2));
        QSignalSpy                  resets(editor.model(), &QAbstractItemModel::modelReset);
        clickQuickItem(host.quickView(), button);
        QTRY_VERIFY(menu->property("visible").toBool());
        view->setProperty("contentY", view->property("contentHeight").toReal() - view->height());
        QVERIFY(QMetaObject::invokeMethod(view, "forceLayout"));
        QTRY_VERIFY(retired.isNull());
        clickQuickItem(host.quickView(), action);
        QCOMPARE(editor.model()->rowCount(), 6);
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::ItemsRole).toStringList(),
                 QStringList({ QStringLiteral("first"), QStringLiteral("second") }));
        QCOMPARE(editor.model()->blockTextAt(1), QStringLiteral("before"));
        QCOMPARE(editor.model()->blockTextAt(3), QStringLiteral("after"));
        QVERIFY(codeIndex.isValid());
        QCOMPARE(codeIndex.row(), 4);
        QCOMPARE(codeIndex.data(NoteBlockModel::TypeRole).toInt(), int(NoteBlockModel::CodeBlock));
        QCOMPARE(resets.count(), 0);
    }

    void listToolbarConvertsMultilineTextSelection()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("before\n\nfirst selected\n\nsecond selected\n\nthird selected\n\nafter"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(560, 400);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QVariant plain;
        QVERIFY(QMetaObject::invokeMethod(body, "currentPlainText", Q_RETURN_ARG(QVariant, plain)));
        const int start = plain.toString().indexOf(QStringLiteral("first selected"));
        const int end
            = plain.toString().indexOf(QStringLiteral("third selected")) + QStringLiteral("third selected").size();
        QVERIFY(start >= 0);
        body->forceActiveFocus(Qt::MouseFocusReason);
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, start), Q_ARG(int, end)));
        QTest::keyClick(host.quickView(), Qt::Key_8, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(editor.model()->rowCount(), 4);
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::BulletList));
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::ItemsRole).toStringList(),
                 QStringList({ "first selected", "second selected", "third selected" }));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString(),
                 QStringLiteral("before"));
        QCOMPARE(editor.model()->data(editor.model()->index(3), NoteBlockModel::TextRole).toString(),
                 QStringLiteral("after"));
        QQuickItem *thirdItem = nullptr;
        QTRY_VERIFY(([&] {
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 2
                    && candidate->property("listItemIndex").toInt() == 2) {
                    thirdItem = candidate;
                    return true;
                }
            }
            return false;
        })());
        QTRY_VERIFY(thirdItem->hasActiveFocus());
        QCOMPARE(thirdItem->property("cursorPosition").toInt(), thirdItem->property("length").toInt());
    }

    void unlistingAtItemStartKeepsCursorAtFormerItemStart()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("before\n\n- item"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *item = nullptr;
        QTRY_VERIFY(([&] {
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 2
                    && candidate->property("listItemIndex").toInt() == 0) {
                    item = candidate;
                    return true;
                }
            }
            return false;
        })());
        item->forceActiveFocus(Qt::MouseFocusReason);
        item->setProperty("cursorPosition", 0);
        QTRY_VERIFY(item->hasActiveFocus());
        auto *blockEditor = ancestorWithProperty(item, "currentFindText");
        QVERIFY(blockEditor);
        QTest::keyClick(host.quickView(), Qt::Key_Backspace);

        // Unlisting replaces both the preceding paragraph row and the list
        // row with one merged paragraph. The focus request must resolve to the
        // new row at once, not to a delegate ListView is still removing: focus
        // would disappear together with that delegate.
        QCOMPARE(editor.model()->rowCount(), 2);
        auto *focused = qobject_cast<QQuickItem *>(blockEditor->property("activeEditor").value<QObject *>());
        QVERIFY(focused);
        QCOMPARE(focused->property("blockIndex").toInt(), 1);
        QVERIFY(focused->hasActiveFocus());

        QQuickItem *text = nullptr;
        QTRY_VERIFY((text = textEditorForBlock(root, 1)));
        QCOMPARE(text, focused);
        QVariant plain;
        QVERIFY(QMetaObject::invokeMethod(text, "currentPlainText", Q_RETURN_ARG(QVariant, plain)));
        QTRY_COMPARE(text->property("cursorPosition").toInt(), plain.toString().indexOf(QStringLiteral("item")));
        QVERIFY(text->hasActiveFocus());
        // Typing must reach the merged paragraph immediately.
        typeKeys(host.quickView(), QStringLiteral("X"));
        QTRY_VERIFY(editor.model()->blockTextAt(1).contains(QStringLiteral("Xitem")));
        QVERIFY(text->hasActiveFocus());
    }

private:
    void pendingSourceSyncPreservesToolbarSelection()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("before selected after"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(560, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        auto *blockEditor = ancestorWithProperty(body, "currentFindText");
        QVERIFY(blockEditor);

        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(body->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 7), Q_ARG(int, 15)));
        QCOMPARE(body->property("selectedText").toString(), QStringLiteral("selected"));

        // Reapplying a pending model value is what used to reset the cursor
        // when a toolbar button or another window took focus.
        body->setProperty("sourceTextPending", true);
        QVariant synchronized;
        QVERIFY(QMetaObject::invokeMethod(body, "applyPendingSourceText", Q_RETURN_ARG(QVariant, synchronized)));
        QVERIFY(synchronized.toBool());
        QCOMPARE(body->property("selectionStart").toInt(), 7);
        QCOMPARE(body->property("selectionEnd").toInt(), 15);

        QVariant opened;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "editActiveLink", Q_RETURN_ARG(QVariant, opened)));
        QVERIFY(opened.toBool());
        QObject *linkPopup = blockEditor->property("linkEditorPopup").value<QObject *>();
        QVERIFY(linkPopup);
        QCOMPARE(linkPopup->property("selectionStart").toInt(), 7);
        QCOMPARE(linkPopup->property("selectionEnd").toInt(), 15);
        QVERIFY(QMetaObject::invokeMethod(linkPopup, "close"));

        QTRY_VERIFY(body->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 7), Q_ARG(int, 15)));
        body->setProperty("sourceTextPending", true);
        QVERIFY(QMetaObject::invokeMethod(body, "applyPendingSourceText", Q_RETURN_ARG(QVariant, synchronized)));
        QVERIFY(synchronized.toBool());

        // A real toolbar click takes active focus before its onClicked handler
        // runs. The editor reference and native selection must survive that
        // focus transfer and be restored by the formatting command.
        auto *toolbarButton = root->findChild<QQuickItem *>(QStringLiteral("editorFolderPickerButton"));
        QVERIFY(toolbarButton);
        toolbarButton->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(!body->hasActiveFocus());

        QVariant formatted;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "applyActiveInlineStyle", Q_RETURN_ARG(QVariant, formatted),
                                          Q_ARG(QVariant, QStringLiteral("code"))));
        QVERIFY(formatted.toBool());
        QTRY_VERIFY(editor.model()->contents().contains(QStringLiteral("`selected`")));
        QTRY_VERIFY(body->hasActiveFocus());
        QTRY_COMPARE(body->property("selectionStart").toInt(), 7);
        QTRY_COMPARE(body->property("selectionEnd").toInt(), 15);
    }

    void codeActionConvertsMultilineTextSelectionWithoutBlankParagraphs()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("keep before selected first\n\nselected second keep after"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        const QString         originalText = editor.text();

        host.resize(620, 440);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        auto *blockEditor = ancestorWithProperty(body, "currentFindText");
        QVERIFY(blockEditor);

        QVariant renderedValue;
        QVERIFY(QMetaObject::invokeMethod(body, "currentPlainText", Q_RETURN_ARG(QVariant, renderedValue)));
        const QString rendered   = renderedValue.toString();
        const int     firstStart = rendered.indexOf(QStringLiteral("selected first"));
        const int     lastEnd
            = rendered.indexOf(QStringLiteral("selected second")) + QStringLiteral("selected second").size();
        QVERIFY(firstStart >= 0);
        QVERIFY(lastEnd > firstStart);
        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(body->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, firstStart), Q_ARG(int, lastEnd)));
        QTRY_VERIFY(body->property("selectedText").toString().contains(QStringLiteral("selected first")));
        QTRY_VERIFY(body->property("selectedText").toString().contains(QStringLiteral("selected second")));

        QTest::keyClick(host.quickView(), Qt::Key_QuoteLeft, Qt::ControlModifier);

        QTRY_COMPARE(editor.model()->rowCount(), 4);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::CodeBlock));
        QCOMPARE(editor.model()->blockTypeAt(3), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::TextRole).toString(),
                 QStringLiteral("selected first\nselected second"));
        QVERIFY(!editor.model()
                     ->data(editor.model()->index(2), NoteBlockModel::TextRole)
                     .toString()
                     .contains(QStringLiteral("\n\n")));
        QVERIFY2(editor.text().contains(QStringLiteral("```\nselected first\nselected second\n```")),
                 qPrintable(editor.text()));

        QVERIFY(editor.canUndo());
        QVERIFY(editor.undo());
        QTRY_COMPARE(editor.text(), originalText);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Text));
        QVERIFY(editor.redo());
        QTRY_COMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::CodeBlock));
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::TextRole).toString(),
                 QStringLiteral("selected first\nselected second"));

        // The same action remains inline for a one-line selection.
        QQuickItem *prefix = nullptr;
        QTRY_VERIFY((prefix = textEditorForBlock(root, 1)));
        prefix->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(prefix->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(prefix, "select", Q_ARG(int, 0), Q_ARG(int, 4)));
        QVariant converted;
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "applyActiveInlineStyle", Q_RETURN_ARG(QVariant, converted),
                                          Q_ARG(QVariant, QStringLiteral("code"))));
        QVERIFY(converted.toBool());
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString(),
                     QStringLiteral("`keep` before"));
        int codeBlocks = 0;
        for (int row = 0; row < editor.model()->rowCount(); ++row)
            codeBlocks += editor.model()->blockTypeAt(row) == NoteBlockModel::CodeBlock;
        QCOMPARE(codeBlocks, 1);
    }

    void deletingAcrossAdjacentCodeBlocksKeepsLiteralLineBreaks()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("```cpp\n"
                                    "first 1\n"
                                    "first 2\n"
                                    "first 3\n"
                                    "```\n\n"
                                    "```python\n"
                                    "second 1\n"
                                    "second 2\n"
                                    "second 3\n"
                                    "```"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 460);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *first = nullptr;
        QQuickItem *last  = nullptr;
        QTRY_VERIFY((first = textEditorForBlock(root, 1)));
        QTRY_VERIFY((last = textEditorForBlock(root, 2)));
        QVERIFY(first->property("codeDocument").toBool());
        QVERIFY(last->property("codeDocument").toBool());
        auto *blockEditor = ancestorWithProperty(first, "currentFindText");
        QVERIFY(blockEditor);

        const QString firstText  = first->property("text").toString();
        const int     firstStart = firstText.indexOf(QStringLiteral("first 3")) + QStringLiteral("first ").size();
        const int     lastEnd    = QStringLiteral("second ").size();
        QVERIFY(firstStart > 0);
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "applyDocumentSelection", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(first))),
            Q_ARG(QVariant, firstStart), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(last))),
            Q_ARG(QVariant, lastEnd), Q_ARG(QVariant, false)));
        QTRY_VERIFY(first->property("selectionStart").toInt() != first->property("selectionEnd").toInt());
        QTRY_VERIFY(last->property("selectionStart").toInt() != last->property("selectionEnd").toInt());

        QTest::keyClick(host.quickView(), Qt::Key_Delete);

        QTRY_COMPARE(editor.model()->rowCount(), 3);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::CodeBlock));
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::CodeBlock));
        const QString firstRemainder
            = editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString();
        const QString lastRemainder
            = editor.model()->data(editor.model()->index(2), NoteBlockModel::TextRole).toString();
        QCOMPARE(firstRemainder, QStringLiteral("first 1\nfirst 2\nfirst "));
        QCOMPARE(lastRemainder, QStringLiteral("1\nsecond 2\nsecond 3"));
        QVERIFY(!firstRemainder.contains(QStringLiteral("\n\n")));
        QVERIFY(!lastRemainder.contains(QStringLiteral("\n\n")));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("cpp"));
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("python"));
    }

    void typingAndPasteCollapseSelectionAcrossListItems()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("- first\n- second\n- third"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 420);
        host.show();
        auto *quick = host.quickView();
        auto *root  = qobject_cast<QQuickItem *>(quick->rootObject());
        QVERIFY(root);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::BulletList));

        QList<QQuickItem *> items;
        QTRY_VERIFY(([&]() {
            items.clear();
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 1
                    && candidate->property("listItemIndex").toInt() >= 0) {
                    items.append(candidate);
                }
            }
            std::sort(items.begin(), items.end(), [](QQuickItem *left, QQuickItem *right) {
                return left->property("listItemIndex").toInt() < right->property("listItemIndex").toInt();
            });
            return items.size() == 3;
        })());

        auto *blockEditor = ancestorWithProperty(items.constFirst(), "currentFindText");
        QVERIFY(blockEditor);
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "applyDocumentSelection",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constFirst()))), Q_ARG(QVariant, 2),
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constLast()))), Q_ARG(QVariant, 2),
            Q_ARG(QVariant, false)));
        QTRY_VERIFY(items.constFirst()->property("selectionStart").toInt()
                    != items.constFirst()->property("selectionEnd").toInt());
        QTRY_VERIFY(items.constLast()->hasActiveFocus());

        typeKeys(quick, QStringLiteral("x"));

        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("fixird") }));
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::BulletList));
        QCOMPARE(editor.model()->rowCount(), 2);
        QList<QQuickItem *> updatedItems;
        QTRY_VERIFY(([&]() {
            updatedItems.clear();
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 1
                    && candidate->property("listItemIndex").toInt() >= 0) {
                    updatedItems.append(candidate);
                }
            }
            std::sort(updatedItems.begin(), updatedItems.end(), [](QQuickItem *left, QQuickItem *right) {
                return left->property("listItemIndex").toInt() < right->property("listItemIndex").toInt();
            });
            return updatedItems.size() == 1;
        })());
        for (QQuickItem *item : std::as_const(updatedItems))
            QTRY_COMPARE(item->property("selectionStart").toInt(), item->property("selectionEnd").toInt());
        QTRY_VERIFY(updatedItems.constFirst()->hasActiveFocus());

        QVERIFY(editor.canUndo());
        QVERIFY(editor.undo());
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("first"), QStringLiteral("second"), QStringLiteral("third") }));

        QTRY_VERIFY(([&]() {
            items.clear();
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 1
                    && candidate->property("listItemIndex").toInt() >= 0) {
                    items.append(candidate);
                }
            }
            std::sort(items.begin(), items.end(), [](QQuickItem *left, QQuickItem *right) {
                return left->property("listItemIndex").toInt() < right->property("listItemIndex").toInt();
            });
            return items.size() == 3;
        })());
        blockEditor = ancestorWithProperty(items.constFirst(), "currentFindText");
        QVERIFY(blockEditor);
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "applyDocumentSelection",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constFirst()))), Q_ARG(QVariant, 0),
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constLast()))),
            Q_ARG(QVariant, items.constLast()->property("length").toInt()), Q_ARG(QVariant, false)));
        typeKeys(quick, QStringLiteral("z"));
        QTRY_COMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Text));
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString(),
                     QStringLiteral("z"));

        QVERIFY(editor.undo());
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("first"), QStringLiteral("second"), QStringLiteral("third") }));
        QTRY_VERIFY(([&]() {
            items.clear();
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 1
                    && candidate->property("listItemIndex").toInt() >= 0) {
                    items.append(candidate);
                }
            }
            std::sort(items.begin(), items.end(), [](QQuickItem *left, QQuickItem *right) {
                return left->property("listItemIndex").toInt() < right->property("listItemIndex").toInt();
            });
            return items.size() == 3;
        })());
        blockEditor = ancestorWithProperty(items.constFirst(), "currentFindText");
        QVERIFY(blockEditor);
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "applyDocumentSelection",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constFirst()))), Q_ARG(QVariant, 2),
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constLast()))), Q_ARG(QVariant, 2),
            Q_ARG(QVariant, false)));
        QGuiApplication::clipboard()->setText(QStringLiteral("paste"));
        QVariant pasted;
        QVERIFY(QMetaObject::invokeMethod(root, "pasteClipboard", Q_RETURN_ARG(QVariant, pasted)));
        QVERIFY(pasted.toBool());
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("fipasteird") }));

        QVERIFY(editor.undo());
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("first"), QStringLiteral("second"), QStringLiteral("third") }));
        QTRY_VERIFY(([&]() {
            items.clear();
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 1
                    && candidate->property("listItemIndex").toInt() >= 0) {
                    items.append(candidate);
                }
            }
            std::sort(items.begin(), items.end(), [](QQuickItem *left, QQuickItem *right) {
                return left->property("listItemIndex").toInt() < right->property("listItemIndex").toInt();
            });
            return items.size() == 3;
        })());
        blockEditor = ancestorWithProperty(items.constFirst(), "currentFindText");
        QVERIFY(blockEditor);
        // Exercise the reverse selection direction as well. Delete and text
        // replacement must use the same boundary-collapse operation.
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "applyDocumentSelection",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constLast()))), Q_ARG(QVariant, 2),
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(items.constFirst()))), Q_ARG(QVariant, 2),
            Q_ARG(QVariant, false)));
        QTest::keyClick(quick, Qt::Key_Delete);
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("fiird") }));
    }

    void draggingTextSelectionAcrossTrailingAudioHighlightsPlayer()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Binding loop detected")));
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Select this text"), Note::Markdown);
        DraftManager  drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor    editor(note, drafts);
        const QString source = QStringLiteral("anykeep-media:/00000000-0000-0000-0000-000000000001/audio.m4a");
        editor.model()->insertMedia(editor.model()->rowCount(), source, QStringLiteral("Voice memo"),
                                    QStringLiteral("audio/*"), 2500);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *quick = host.quickView();
        auto *root  = qobject_cast<QQuickItem *>(quick->rootObject());
        QVERIFY(root);
        QQuickItem *body  = nullptr;
        QQuickItem *audio = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY((audio = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QVERIFY(!audio->property("selected").toBool());

        const QPoint start = body->mapToScene(QPointF(body->width() * 0.25, body->height() * 0.5)).toPoint();
        const QPoint end   = audio->mapToScene(QPointF(audio->width() * 0.5, audio->height() + 10)).toPoint();
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(quick, end, 50);
        QTRY_VERIFY(audio->property("selected").toBool());
        QTest::mouseMove(quick, start, 50);
        QTRY_VERIFY(!audio->property("selected").toBool());
        QTest::mouseMove(quick, end, 50);
        QTest::mouseRelease(quick, Qt::LeftButton, Qt::NoModifier, end);

        QTRY_VERIFY(audio->property("selected").toBool());
    }

    void draggingUpFromTrailingAreaKeepsTemporarySelectionAnchor()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Binding loop detected")));
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Select this text"), Note::Markdown);
        DraftManager  drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor    editor(note, drafts);
        const QString source = QStringLiteral("anykeep-media:/00000000-0000-0000-0000-000000000001/audio.m4a");
        editor.model()->insertMedia(editor.model()->rowCount(), source, QStringLiteral("Voice memo"),
                                    QStringLiteral("audio/*"), 2500);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *quick = host.quickView();
        auto *root  = qobject_cast<QQuickItem *>(quick->rootObject());
        QVERIFY(root);
        QQuickItem *body       = nullptr;
        QQuickItem *audio      = nullptr;
        QQuickItem *outline    = nullptr;
        QQuickItem *titleField = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY((audio = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QTRY_VERIFY((outline = quickItemByName(root, QStringLiteral("mediaSelectionOutline-2"))));
        QTRY_VERIFY((titleField = quickItemByName(root, QStringLiteral("mediaInlineTitle-2"))));
        auto *blockEditor = ancestorWithProperty(body, "currentFindText");
        QVERIFY(blockEditor);

        QVERIFY(!outline->isVisible());
        QVERIFY(!QQmlProperty(titleField, QStringLiteral("font.bold")).read().toBool());
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "selectAllDocument"));
        QTRY_VERIFY(audio->property("selected").toBool());
        QTRY_VERIFY(outline->isVisible());
        QTRY_VERIFY(QQmlProperty(titleField, QStringLiteral("font.bold")).read().toBool());
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "clearDocumentSelection"));
        QTRY_VERIFY(!outline->isVisible());

        const QPoint trailingPoint = audio->mapToScene(QPointF(audio->width() * 0.5, audio->height() + 20)).toPoint();
        QTest::mouseClick(quick, Qt::LeftButton, Qt::NoModifier, trailingPoint);
        QTRY_COMPARE(editor.model()->rowCount(), 4);
        QQuickItem *temporaryParagraph = nullptr;
        QTRY_VERIFY((temporaryParagraph = textEditorForBlock(root, 3)));
        QTRY_VERIFY(temporaryParagraph->hasActiveFocus());

        const QPoint selectionStart
            = temporaryParagraph
                  ->mapToScene(QPointF(temporaryParagraph->width() * 0.5, temporaryParagraph->height() + 20))
                  .toPoint();
        const QPoint audioPoint = audio->mapToScene(QPointF(audio->width() * 0.5, audio->height() - 2)).toPoint();
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, selectionStart);
        QTRY_COMPARE(blockEditor->property("blankSelectionBoundary").toInt(), 4);
        QVERIFY(!blockEditor->property("mouseSelectionActive").toBool());
        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(!temporaryParagraph->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "scheduleDiscardEmptyInsertedParagraph",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(temporaryParagraph)))));
        QTest::qWait(50);
        QCOMPARE(editor.model()->rowCount(), 4);
        QTest::mouseMove(quick, audioPoint, 50);
        QTRY_VERIFY(audio->property("selected").toBool());
        QTRY_VERIFY(outline->isVisible());
        QTRY_VERIFY(QQmlProperty(titleField, QStringLiteral("font.bold")).read().toBool());
        QTest::qWait(100);
        QTest::mouseRelease(quick, Qt::LeftButton, Qt::NoModifier, audioPoint);

        QTRY_VERIFY(audio->property("selected").toBool());
        QTest::qWait(200);
        QVERIFY(audio->property("selected").toBool());
        QVERIFY(outline->isVisible());
        QVERIFY(QQmlProperty(titleField, QStringLiteral("font.bold")).read().toBool());
        QCOMPARE(editor.model()->rowCount(), 4);

        QVERIFY(QMetaObject::invokeMethod(blockEditor, "clearDocumentSelection"));
        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_COMPARE(editor.model()->rowCount(), 3);
    }

    void draggingUpFromTrailingAreaVisuallySelectsFinalImage()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Binding loop detected")));
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Select this text"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->insertMedia(editor.model()->rowCount(), QStringLiteral("qrc:/svg/anykeep"),
                                    QStringLiteral("Diagram"), QStringLiteral("image/*"));
        editor.model()->setMediaDisplayWidth(2, 240);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *quick = host.quickView();
        auto *root  = qobject_cast<QQuickItem *>(quick->rootObject());
        QVERIFY(root);
        QQuickItem *body    = nullptr;
        QQuickItem *image   = nullptr;
        QQuickItem *outline = nullptr;
        QQuickItem *alt     = nullptr;
        QQuickItem *actions = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY((image = quickItemByName(root, QStringLiteral("mediaBlockEditor-2"))));
        QTRY_VERIFY((outline = quickItemByName(root, QStringLiteral("mediaSelectionOutline-2"))));
        QTRY_VERIFY((alt = quickItemByName(root, QStringLiteral("mediaTitleEditor-2"))));
        QTRY_VERIFY((actions = quickItemByName(root, QStringLiteral("mediaVisualActions-2"))));
        auto *blockEditor = ancestorWithProperty(body, "currentFindText");
        QVERIFY(blockEditor);

        QVERIFY(!image->property("selected").toBool());
        QVERIFY(!outline->isVisible());
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "selectAllDocument"));
        QTRY_VERIFY(image->property("selected").toBool());
        QTRY_VERIFY(outline->isVisible());
        QVERIFY(!alt->isVisible());
        QVERIFY(!actions->isVisible());
        QVERIFY(QMetaObject::invokeMethod(blockEditor, "clearDocumentSelection"));
        QTRY_VERIFY(!outline->isVisible());

        const QPoint trailingPoint = image->mapToScene(QPointF(image->width() * 0.5, image->height() + 20)).toPoint();
        QTest::mouseClick(quick, Qt::LeftButton, Qt::NoModifier, trailingPoint);
        QTRY_COMPARE(editor.model()->rowCount(), 4);
        QQuickItem *temporaryParagraph = nullptr;
        QTRY_VERIFY((temporaryParagraph = textEditorForBlock(root, 3)));
        QTRY_VERIFY(temporaryParagraph->hasActiveFocus());

        const QPoint selectionStart
            = temporaryParagraph
                  ->mapToScene(QPointF(temporaryParagraph->width() * 0.5, temporaryParagraph->height() + 20))
                  .toPoint();
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, selectionStart);
        QTRY_COMPARE(blockEditor->property("blankSelectionBoundary").toInt(), 4);
        QVERIFY(!blockEditor->property("mouseSelectionActive").toBool());
        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(!temporaryParagraph->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(
            blockEditor, "scheduleDiscardEmptyInsertedParagraph",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(temporaryParagraph)))));
        QTest::qWait(50);
        QCOMPARE(editor.model()->rowCount(), 4);
        // Focus changes can move the viewport. Drag into the visible interior
        // of the image after layout, away from the trailing paragraph boundary.
        QVERIFY(waitForQuickFrame(image));
        const QRectF visibleImage = image->mapRectToScene(image->boundingRect()).intersected(
            QRectF(QPointF(), quick->size()));
        QVERIFY(!visibleImage.isEmpty());
        const QPoint imagePoint = visibleImage.center().toPoint();
        moveMouseAlong(quick, selectionStart, imagePoint, 6);
        QTRY_VERIFY(image->property("selected").toBool());
        QTRY_VERIFY(outline->isVisible());
        QVERIFY(!alt->isVisible());
        QVERIFY(!actions->isVisible());
        QTest::mouseRelease(quick, Qt::LeftButton, Qt::NoModifier, imagePoint);

        QTest::qWait(200);
        QVERIFY(image->property("selected").toBool());
        QVERIFY(outline->isVisible());
        QVERIFY(!alt->isVisible());
        QVERIFY(!actions->isVisible());

        QVERIFY(QMetaObject::invokeMethod(blockEditor, "clearDocumentSelection"));
        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_COMPARE(editor.model()->rowCount(), 3);
    }

    void externalTextInsertionUsesDropPosition()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("alpha omega"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(520, 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));

        QString firstLogLine = QStringLiteral("Qt Creator log one:");
        for (int index = 0; index < 24; ++index)
            firstLogLine += QStringLiteral(" payload");
        const QString secondLogLine = QStringLiteral("Qt Creator log two");
        QMimeData     mimeData;
        mimeData.setData(QStringLiteral("text/plain;charset=utf-8"),
                         (firstLogLine + QLatin1Char('\n') + secondLogLine).toUtf8());
        const QPointF   dragPoint = body->mapToItem(root, QPointF(body->width() / 2, body->height() / 2));
        QDragEnterEvent enterEvent(dragPoint.toPoint(), Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &enterEvent);
        QVERIFY(enterEvent.isAccepted());
        QCOMPARE(enterEvent.dropAction(), Qt::CopyAction);
        QDropEvent dropEvent(dragPoint, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QCOMPARE(dropEvent.dropAction(), Qt::CopyAction);
        QTRY_VERIFY(editor.model()->contents().contains(QStringLiteral("Qt Creator log one")));
        const QString droppedMarkdown = editor.model()->contents();
        QVERIFY2(droppedMarkdown.contains(firstLogLine + QStringLiteral("\n\n") + secondLogLine),
                 qPrintable(droppedMarkdown));
        QVERIFY(!droppedMarkdown.contains(QStringLiteral("ANYKEEP")));

        editor.setMarkdown(false);
        const QString droppedPlainText = editor.model()->contents();
        QVERIFY2(droppedPlainText.contains(firstLogLine + QStringLiteral("\n\n") + secondLogLine),
                 qPrintable(droppedPlainText));
        editor.setMarkdown(true);
        const QString roundTrippedMarkdown = editor.model()->contents();
        QVERIFY2(roundTrippedMarkdown.contains(QStringLiteral("Qt Creator log one:")),
                 qPrintable(roundTrippedMarkdown));
        QVERIFY2(roundTrippedMarkdown.contains(QStringLiteral("\n\n") + secondLogLine),
                 qPrintable(roundTrippedMarkdown));
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));

        QVariant inserted;
        QVERIFY(QMetaObject::invokeMethod(body, "insertExternalText", Q_RETURN_ARG(QVariant, inserted),
                                          Q_ARG(QVariant, QStringLiteral("browser")), Q_ARG(QVariant, 6)));
        QVERIFY(inserted.toBool());
        QTRY_VERIFY(editor.model()->contents().contains(QStringLiteral("browser")));
        QCOMPARE(body->property("cursorPosition").toInt(), 13);
    }

    void findRunsWhileTheQueryIsTyped()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("alpha needle omega"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(560, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QVERIFY(QMetaObject::invokeMethod(root, "openFind"));
        QQuickItem *field = nullptr;
        QTRY_VERIFY((field = quickVisibleItemByName(root, QStringLiteral("noteFindField"))));
        field->forceActiveFocus(Qt::ShortcutFocusReason);
        QTRY_VERIFY(field->hasActiveFocus());
        typeKeys(host.quickView(), QStringLiteral("needle"));

        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_COMPARE(body->property("selectedText").toString(), QStringLiteral("needle"));
        QTRY_VERIFY(field->hasActiveFocus());
        QCOMPARE(field->property("text").toString(), QStringLiteral("needle"));
    }

    void deletingSelectedSuffixInvalidatesSpellingRanges()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("QTextCursor::setPosition: Position .* out of range")));
        Note note(new NoteData(nullptr));
        note.setText(QStringLiteral("keep badone badtwo"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.platformBackend()->addHighlightExtension(
            makeSpellCheckExtension(std::make_shared<RejectAllEditorSpellCheckProvider>()),
            int(NoteHighlighter::SpellCheck));
        host.resize(560, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(body->hasActiveFocus());
        QTRY_COMPARE(body->property("spellingRanges").toList().size(), 3);
        auto *quick = body->property("textDocument").value<QQuickTextDocument *>();
        QVERIFY(quick);
        auto *document = quick->textDocument();
        const auto oldFormats = document->begin().layout()->formats();
        const int end = body->property("length").toInt();
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 4), Q_ARG(int, end)));
        // Delete synchronously so QtTest cannot process the queued refresh first.
        const int start = body->property("selectionStart").toInt();
        QVERIFY(QMetaObject::invokeMethod(body, "remove", Q_ARG(int, start), Q_ARG(int, end)));
        QCOMPARE(document->toPlainText(), QStringLiteral("keep"));
        // A paint may run immediately, before the queued spelling refresh.
        QVERIFY(body->property("spellingRanges").toList().isEmpty());

        // Also simulate a layout that has not yet caught up with the edit.
        auto *layout = document->begin().layout();
        const auto currentFormats = layout->formats();
        layout->setFormats(oldFormats);
        const auto ranges = host.platformBackend()->spellCheckRanges(quick);
        layout->setFormats(currentFormats);
        QCOMPARE(ranges.size(), 1);
        QCOMPARE(ranges.first().toMap().value(QStringLiteral("length")).toInt(), 4);
        QTRY_COMPARE(body->property("spellingRanges").toList().size(), 1);
    }

    void spellCheckDefaultsToActiveBlockAndCanCheckWholeNote()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("badtitle"));
        note.setText(QStringLiteral("badone\n\nbadtwo"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.platformBackend()->addHighlightExtension(
            makeSpellCheckExtension(std::make_shared<RejectAllEditorSpellCheckProvider>()),
            int(NoteHighlighter::SpellCheck));

        host.resize(560, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);

        QQuickItem *title  = nullptr;
        QQuickItem *first  = nullptr;
        QQuickItem *second = nullptr;
        QTRY_VERIFY(([&]() {
            title  = textEditorForBlock(root, 0);
            first  = textEditorForBlock(root, 1);
            second = textEditorForBlock(root, 2);
            return title && first && second;
        })());

        first->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(first->hasActiveFocus());
        QTRY_VERIFY(!first->property("spellingRanges").toList().isEmpty());
        QTRY_VERIFY(title->property("spellingRanges").toList().isEmpty());
        QTRY_VERIFY(second->property("spellingRanges").toList().isEmpty());

        host.platformBackend()->checkSpellingInAllDocuments();
        QTRY_VERIFY(!title->property("spellingRanges").toList().isEmpty());
        QTRY_VERIFY(!first->property("spellingRanges").toList().isEmpty());
        QTRY_VERIFY(!second->property("spellingRanges").toList().isEmpty());
    }

    void tableNoteOpensWithoutRehighlightingEveryCellPerCell()
    {
        QString markdown = QStringLiteral("| A | B | C | D |\n| --- | --- | --- | --- |\n");
        for (int row = 0; row < 10; ++row)
            markdown += QStringLiteral("| bad%1 | wrong%1 | typo%1 | oops%1 |\n").arg(row);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(markdown, Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.platformBackend()->addHighlightExtension(
            makeSpellCheckExtension(std::make_shared<RejectAllEditorSpellCheckProvider>()),
            int(NoteHighlighter::SpellCheck));
        QSignalSpy highlighting(host.platformBackend(), &EditorPlatformBackend::highlightingChanged);

        host.resize(620, 520);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QList<QQuickItem *> cells;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 44;
        })());
        QTest::qWait(50);
        // Every registered document used to schedule a rehighlight of all
        // documents, each announced to every editor.
        QVERIFY2(highlighting.count() < 5, qPrintable(QString::number(highlighting.count())));
        for (QQuickItem *cell : std::as_const(cells))
            QVERIFY(cell->property("spellingRanges").toList().isEmpty());

        // Only the focused cell is checked.
        cells.at(5)->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(!cells.at(5)->property("spellingRanges").toList().isEmpty());
        for (int index = 0; index < cells.size(); ++index) {
            if (index != 5)
                QVERIFY(cells.at(index)->property("spellingRanges").toList().isEmpty());
        }
    }

    void tableCellWidthsMeasuredFromMarkdownMatchTheCells()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("title"));
        note.setText(QStringLiteral("| Name | Notes |\n| --- | --- |\n"
                                    "| **bold words** | a [link](https://example.org) and `code` |\n"
                                    "| first<br>second line | plain |\n"),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        // A fractional point size, as editor fonts often have.
        QFont font = QGuiApplication::font();
        font.setPointSizeF(10.6);
        host.platformBackend()->setEditorFont(font);
        host.resize(620, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QList<QQuickItem *> cells;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 6;
        })());

        // The widths decided before the cells existed are the ones the cells
        // report once they show their text, so editing does not shift columns.
        const auto measuredMatchesLive = [&]() {
            for (QQuickItem *cell : std::as_const(cells)) {
                auto *document = cell->property("textDocument").value<QQuickTextDocument *>();
                if (!document)
                    return false;
                const qreal padding = cell->property("leftPadding").toReal() + cell->property("rightPadding").toReal();
                const auto  live    = editor.textWidths(document);
                if (qAbs(live.value(QStringLiteral("natural")).toReal() + padding
                         - cell->property("comfortableWidth").toReal())
                        >= 0.5
                    || qAbs(live.value(QStringLiteral("word")).toReal() + padding
                            - cell->property("wordWidth").toReal())
                        >= 0.5)
                    return false;
            }
            return true;
        };
        QTRY_VERIFY(measuredMatchesLive());

        // Measuring must not disturb the editor font: cells keep following it.
        QFont larger = font;
        larger.setPointSizeF(13.2);
        host.platformBackend()->setEditorFont(larger);
        for (QQuickItem *cell : std::as_const(cells))
            QTRY_COMPARE(QQmlProperty(cell, QStringLiteral("font.pointSize")).read().toReal(), 13.2);
        // A new editor font measures the cells again.
        QTRY_VERIFY(measuredMatchesLive());

        // A font sized in pixels: cells use the application's point size.
        QFont pixels = font;
        pixels.setPixelSize(19);
        host.platformBackend()->setEditorFont(pixels);
        QTRY_VERIFY(qAbs(QQmlProperty(cells.first(), QStringLiteral("font.pointSize")).read().toReal() - 13.2) > 0.01);
        QTRY_VERIFY(measuredMatchesLive());
    }

    void tableWholeCellPasteIsVisibleWithoutFocusLoss()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("| Source | Destination |\n| --- | --- |\n| lower | other |"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);

        QList<QQuickItem *> cells;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 4;
        })());
        QQuickItem *source = cells.at(0);
        QQuickItem *target = cells.at(1);

        source->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(source->hasActiveFocus());
        QVERIFY(
            QMetaObject::invokeMethod(source, "select", Q_ARG(int, 0), Q_ARG(int, source->property("length").toInt())));
        QVariant copied;
        QVERIFY(QMetaObject::invokeMethod(root, "copyActiveSelection", Q_RETURN_ARG(QVariant, copied)));
        QVERIFY(copied.toBool());

        target->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(target->hasActiveFocus());
        QVERIFY(
            QMetaObject::invokeMethod(target, "select", Q_ARG(int, 0), Q_ARG(int, target->property("length").toInt())));
        QVariant pasted;
        QVERIFY(QMetaObject::invokeMethod(root, "pasteClipboard", Q_RETURN_ARG(QVariant, pasted)));
        QVERIFY(pasted.toBool());

        QTRY_COMPARE(target->property("text").toString(), QStringLiteral("Source"));
        QVERIFY(target->hasActiveFocus());
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::CellsRole).toStringList().at(1),
                 QStringLiteral("Source"));
    }

    void tableShiftUpSelectsTheRowAndDeleteClearsIt()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("| Left | Right |\n| --- | --- |\n| lower left | lower right |"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QList<QQuickItem *> cells;
        QTRY_VERIFY(([&]() {
            cells = tableCellEditors(root, 1);
            return cells.size() == 4;
        })());

        QQuickItem *lowerRight = cells.at(3);
        lowerRight->forceActiveFocus(Qt::MouseFocusReason);
        lowerRight->setProperty("cursorPosition", lowerRight->property("length"));
        QTRY_VERIFY(lowerRight->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Up, Qt::ShiftModifier);

        QTRY_COMPARE(cells.at(2)->property("selectionStart").toInt(), 0);
        QCOMPARE(cells.at(2)->property("selectionEnd").toInt(), cells.at(2)->property("length").toInt());
        QCOMPARE(cells.at(3)->property("selectionStart").toInt(), 0);
        QCOMPARE(cells.at(3)->property("selectionEnd").toInt(), cells.at(3)->property("length").toInt());
        QTRY_VERIFY(cells.at(1)->hasActiveFocus());
        QCOMPARE(cells.at(1)->property("cursorPosition").toInt(), cells.at(1)->property("length").toInt());

        QTest::keyClick(host.quickView(), Qt::Key_Delete);
        QTRY_VERIFY(([&]() {
            const QStringList values = editor.model()
                                           ->data(editor.model()->index(1), NoteBlockModel::CellsRole)
                                           .toMap()
                                           .value(QStringLiteral("values"))
                                           .toStringList();
            return values.size() == 4 && values.at(2).isEmpty() && values.at(3).isEmpty();
        })());
        QTRY_VERIFY(cells.at(1)->hasActiveFocus());
    }

    void lineSelectionHelperSelectsOnlyTheClickedLine()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("first line\nsecond line\nthird line"), Note::PlainText);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));

        QVariant ignored;
        QVERIFY(QMetaObject::invokeMethod(body, "selectLineAt", Q_RETURN_ARG(QVariant, ignored), Q_ARG(QVariant, 15)));
        QCOMPARE(body->property("selectedText").toString(), QStringLiteral("second line"));
        QCOMPARE(body->property("selectionStart").toInt(), 11);
        QCOMPARE(body->property("selectionEnd").toInt(), 22);
    }

    void enterAfterLinkLeavesLinkFormatting()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("[example](https://example.org)"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(520, 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));

        body->forceActiveFocus(Qt::MouseFocusReason);
        body->setProperty("cursorPosition", body->property("length"));
        QTRY_VERIFY(body->hasActiveFocus());
        QTest::keyClick(host.quickView(), Qt::Key_Return);
        typeKeys(host.quickView(), QStringLiteral("plain"));

        QTRY_VERIFY(editor.model()->contents().contains(QStringLiteral("plain")));
        const QString markdown = editor.model()->contents();
        QVERIFY2(markdown.contains(QStringLiteral("[example](https://example.org)")), qPrintable(markdown));
        QVERIFY2(!markdown.contains(QStringLiteral("[plain](")), qPrintable(markdown));
        QVERIFY2(!markdown.contains(QStringLiteral("example\nplain](")), qPrintable(markdown));
    }

    void enterAfterTypedTagPromotesTagLineAndFocusesFollowingText(bool complete = false)
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("placeholder"), Note::Markdown);
        auto store = std::make_unique<MemoryDraftStore>();
        if (complete) {
            DraftRecord known;
            known.id   = QUuid::createUuid();
            known.tags = { QStringLiteral("work"), QStringLiteral("weekend") };
            QVERIFY(!store->write(known));
        }
        DraftManager          drafts(std::move(store));
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(520, 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));

        body->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY(body->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 0), Q_ARG(int, body->property("length").toInt())));
        typeKeys(host.quickView(), complete ? QStringLiteral("*wo") : QStringLiteral("#work"));
        if (complete) {
            auto *popup = root->findChild<QObject *>(QStringLiteral("tagCompletionPopup"));
            QVERIFY(popup);
            QTRY_VERIFY(popup->property("opened").toBool());
            QTest::keyClick(host.quickView(), Qt::Key_Down);
            QTest::keyClick(host.quickView(), Qt::Key_Return);
            QTRY_COMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::TagLine));
            QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TagsRole).toStringList(),
                     QStringList({ QStringLiteral("work") }));
            QTRY_VERIFY(!popup->property("opened").toBool());
            return;
        }
        QTest::keyClick(host.quickView(), Qt::Key_Return);

        QTRY_COMPARE(editor.model()->rowCount(), 3);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::TagLine));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TagsRole).toStringList(),
                 QStringList({ QStringLiteral("work") }));
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Text));
        QQuickItem *following = nullptr;
        QTRY_VERIFY((following = textEditorForBlock(root, 2)));
        QTRY_VERIFY(following->hasActiveFocus());
        QCOMPARE(following->property("cursorPosition").toInt(), 0);
    }

    void plainTextDropKeepsLiteralNewlines()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("alpha omega"), Note::PlainText);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(520, 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QTRY_VERIFY(!textEditors(root).isEmpty());
        QQuickItem *target = textEditors(root).constFirst();

        QMimeData mimeData;
        mimeData.setText(QStringLiteral("plain one\nplain two"));
        const QPointF   point = target->mapToItem(root, QPointF(target->width() / 2, target->height() / 2));
        QDragEnterEvent enterEvent(point.toPoint(), Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &enterEvent);
        QVERIFY(enterEvent.isAccepted());
        QDropEvent dropEvent(point, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());

        QTRY_VERIFY(editor.model()->contents().contains(QStringLiteral("plain one\nplain two")));
    }

    void plainTextPasteIntoEmptyNoteStripsLeadingNoise()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QString());
        note.setText(QString(), Note::PlainText);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(520, 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        title->forceActiveFocus();
        QTRY_VERIFY(title->hasActiveFocus());

        auto *mime = new QMimeData;
        mime->setText(QStringLiteral("\n\t\u200B\n  Pasted title\nbody"));
        QGuiApplication::clipboard()->setMimeData(mime);
        QTest::keyClick(host.quickView(), Qt::Key_V, Qt::ControlModifier);

        QTRY_COMPARE(editor.model()->data(editor.model()->index(0), NoteBlockModel::TextRole).toString(),
                     QStringLiteral("Pasted title"));
        QVERIFY(editor.model()->contents().contains(QStringLiteral("body")));
    }

    void multilineDropIntoEmptyNoteSplitsTitleAndBody()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QString());
        note.setText(QString(), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(520, 360);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));

        QMimeData mimeData;
        mimeData.setText(QStringLiteral("Dropped title\nbody line one\nbody line two"));
        const QPointF   point = title->mapToItem(root, QPointF(title->width() / 2, title->height() / 2));
        QDragEnterEvent enterEvent(point.toPoint(), Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &enterEvent);
        QVERIFY(enterEvent.isAccepted());
        QDropEvent dropEvent(point, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());

        QTRY_COMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->data(editor.model()->index(0), NoteBlockModel::TextRole).toString(),
                 QStringLiteral("Dropped title"));
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        QVERIFY(!title->property("text").toString().contains(QStringLiteral("body line")));
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY(body->hasActiveFocus());
        QVERIFY(body->property("text").toString().contains(QStringLiteral("body line one")));
        QVERIFY(body->property("text").toString().contains(QStringLiteral("body line two")));
    }

    void codeMimeCreatesCodeBlockButCodeTargetKeepsItsBlock()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("alpha omega"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(560, 400);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));

        QMimeData mimeData;
        mimeData.setText(QStringLiteral("int main() {\n    return 0;\n}"));
        mimeData.setData(QStringLiteral("text/x-c++src"), QByteArrayLiteral("code metadata"));
        const QPointF   point = body->mapToItem(root, QPointF(body->width() / 2, body->height() / 2));
        QDragEnterEvent enterEvent(point.toPoint(), Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &enterEvent);
        QVERIFY(enterEvent.isAccepted());
        QDropEvent dropEvent(point, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());

        int codeRow = -1;
        QTRY_VERIFY(([&]() {
            for (int row = 0; row < editor.model()->rowCount(); ++row) {
                if (editor.model()->blockTypeAt(row) == NoteBlockModel::CodeBlock) {
                    codeRow = row;
                    return true;
                }
            }
            return false;
        })());
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("cpp"));
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::TextRole).toString(),
                 QStringLiteral("int main() {\n    return 0;\n}"));

        QQuickItem *codeEditor = nullptr;
        QTRY_VERIFY(([&]() {
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == codeRow
                    && candidate->property("codeDocument").toBool()) {
                    codeEditor = candidate;
                    return true;
                }
            }
            return false;
        })());
        QMimeData nestedMime;
        nestedMime.setText(QStringLiteral("first\nsecond"));
        nestedMime.setData(QStringLiteral("text/x-python"), QByteArrayLiteral("python metadata"));
        const QPointF nestedPoint
            = codeEditor->mapToItem(root, QPointF(codeEditor->width() / 2, codeEditor->height() / 2));
        QDragEnterEvent nestedEnter(nestedPoint.toPoint(), Qt::CopyAction, &nestedMime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &nestedEnter);
        QVERIFY(nestedEnter.isAccepted());
        QDropEvent nestedDrop(nestedPoint, Qt::CopyAction, &nestedMime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &nestedDrop);
        QVERIFY(nestedDrop.isAccepted());

        int codeBlocks = 0;
        for (int row = 0; row < editor.model()->rowCount(); ++row)
            codeBlocks += editor.model()->blockTypeAt(row) == NoteBlockModel::CodeBlock;
        QCOMPARE(codeBlocks, 1);
        QTRY_VERIFY(editor.model()
                        ->data(editor.model()->index(codeRow), NoteBlockModel::TextRole)
                        .toString()
                        .contains(QStringLiteral("first\nsecond")));
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("cpp"));
    }

    void genericCodeSignalsCreatePlainCodeBlocksForDropAndPaste()
    {
        const QString source = QStringLiteral("if(CMAKE_GENERATOR_TOOLSET)\n"
                                              "  list(APPEND _generator_args -T \"${CMAKE_GENERATOR_TOOLSET}\")\n"
                                              "endif()\n\n"
                                              "if(ANYKEEP_SOURCE_DIR)\n"
                                              "  message(FATAL_ERROR \"${ANYKEEP_SOURCE_DIR}\")\n"
                                              "endif()");
        QVERIFY(TextDropUtils::looksLikeCode(source));
        QVERIFY(
            !TextDropUtils::looksLikeCode(QStringLiteral("A short introduction to the topic.\n"
                                                         "If (you need more detail), read the following paragraph.\n"
                                                         "It remains ordinary prose.")));
        QVERIFY(!TextDropUtils::looksLikeCode(
            QStringLiteral("- first item\n  - nested item\n  - another nested item\n- final item")));

        const auto verifyCodeBlock = [&](NoteEditor &editor) {
            int codeRow = -1;
            QTRY_VERIFY(([&]() {
                for (int row = 0; row < editor.model()->rowCount(); ++row) {
                    if (editor.model()->blockTypeAt(row) == NoteBlockModel::CodeBlock) {
                        codeRow = row;
                        return true;
                    }
                }
                return false;
            })());
            QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::LanguageRole).toString(),
                     QString());
            QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::TextRole).toString(), source);
        };

        {
            Note note(new NoteData(nullptr));
            note.setTitle(QStringLiteral("Title"));
            note.setText(QStringLiteral("alpha omega"), Note::Markdown);
            DraftManager          drafts(std::make_unique<MemoryDraftStore>());
            NoteEditor            editor(note, drafts);
            DesktopNoteEditorHost host(&editor);
            host.resize(560, 400);
            host.show();
            auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
            QVERIFY(root);
            QQuickItem *body = nullptr;
            QTRY_VERIFY((body = textEditorForBlock(root, 1)));

            QMimeData mimeData;
            mimeData.setText(source);
            const QPointF   point = body->mapToItem(root, QPointF(body->width() / 2, body->height() / 2));
            QDragEnterEvent enterEvent(point.toPoint(), Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(host.quickView(), &enterEvent);
            QVERIFY(enterEvent.isAccepted());
            QDropEvent dropEvent(point, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(host.quickView(), &dropEvent);
            QVERIFY(dropEvent.isAccepted());
            verifyCodeBlock(editor);
        }

        {
            Note note(new NoteData(nullptr));
            note.setTitle(QStringLiteral("Title"));
            note.setText(QStringLiteral("alpha omega"), Note::Markdown);
            DraftManager          drafts(std::make_unique<MemoryDraftStore>());
            NoteEditor            editor(note, drafts);
            DesktopNoteEditorHost host(&editor);
            host.resize(560, 400);
            host.show();
            auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
            QVERIFY(root);
            QQuickItem *body = nullptr;
            QTRY_VERIFY((body = textEditorForBlock(root, 1)));
            body->forceActiveFocus(Qt::OtherFocusReason);
            QTRY_VERIFY(body->hasActiveFocus());
            QGuiApplication::clipboard()->setText(source);
            QVariant pasted;
            QVERIFY(QMetaObject::invokeMethod(root, "pasteClipboard", Q_RETURN_ARG(QVariant, pasted)));
            QVERIFY(pasted.toBool());
            verifyCodeBlock(editor);
        }
    }

    void qtCreatorPlainTextCodeSurvivesFocusFlushAndFormatChanges()
    {
        const QString source
            = QStringLiteral("std::vector<std::string> visibleLabels(const std::vector<Record> &records)\n"
                             "{\n"
                             "    std::vector<std::string> labels;\n"
                             "    for (const auto &record : records) {\n"
                             "        if (!record.hidden)\n"
                             "            labels.push_back(record.label);\n"
                             "    }\n"
                             "    return labels;\n"
                             "}");
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("alpha omega"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));

        // Qt Creator may advertise a source selection as text/plain only.
        QMimeData mimeData;
        mimeData.setText(source);
        const QPointF   point = body->mapToItem(root, QPointF(body->width() / 2, body->height() / 2));
        QDragEnterEvent enterEvent(point.toPoint(), Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &enterEvent);
        QVERIFY(enterEvent.isAccepted());
        QDropEvent dropEvent(point, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(host.quickView(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());

        int codeRow = -1;
        QTRY_VERIFY(([&]() {
            for (int row = 0; row < editor.model()->rowCount(); ++row) {
                if (editor.model()->blockTypeAt(row) == NoteBlockModel::CodeBlock) {
                    codeRow = row;
                    return true;
                }
            }
            return false;
        })());
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("cpp"));
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::TextRole).toString(), source);

        // Window deactivation follows this same flush path. It must not apply
        // a stale rendered source and roll the newly inserted block back.
        QVERIFY(QMetaObject::invokeMethod(root, "flushPendingEditorChanges"));
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::TextRole).toString(), source);
        QVERIFY(!editor.text().contains(QStringLiteral("ANYKEEPHARDLINEBREAK")));

        editor.setMarkdown(false);
        QTRY_VERIFY(!editor.isMarkdown());
        const QString fencedSource = QStringLiteral("```cpp\n") + source + QStringLiteral("\n```");
        QVERIFY2(editor.text().contains(fencedSource), qPrintable(editor.text()));
        QVERIFY(!editor.text().contains(QStringLiteral("ANYKEEP")));

        editor.setMarkdown(true);
        QTRY_VERIFY(editor.isMarkdown());
        int restoredCodeRow = -1;
        for (int row = 0; row < editor.model()->rowCount(); ++row) {
            if (editor.model()->blockTypeAt(row) == NoteBlockModel::CodeBlock) {
                restoredCodeRow = row;
                break;
            }
        }
        QVERIFY(restoredCodeRow >= 0);
        QCOMPARE(editor.model()->data(editor.model()->index(restoredCodeRow), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("cpp"));
        QCOMPARE(editor.model()->data(editor.model()->index(restoredCodeRow), NoteBlockModel::TextRole).toString(),
                 source);
        QVERIFY(!editor.text().contains(QStringLiteral("ANYKEEP")));
    }

    void pythonClipboardUsesExactPlainTextInsteadOfRichHtmlFragments()
    {
        const QString source
            = QStringLiteral("def test_cache_refresh_preserves_active_session(workspace: Workspace):\n"
                             "    cache = workspace.create_cache()\n"
                             "    session = workspace.open_session()\n"
                             "    cache.store(\"theme\", \"midnight\")\n"
                             "\n"
                             "    monitor: EventMonitor = workspace.event_monitor()\n"
                             "    client = workspace.client(event_sink=monitor)\n"
                             "    clock: TestClock = workspace.test_clock\n"
                             "\n"
                             "    SessionAssertions.check_connected(client, session)\n"
                             "    monitor.expect(\"CacheRefreshStarted\").wait(10)\n"
                             "\n"
                             "    with client.refresh_cache(force=True, namespace=\"settings\"):\n"
                             "        monitor.expect(\"CacheRefreshFinished\", cache_id=cache.id).wait()");
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("paste here"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        body->forceActiveFocus(Qt::MouseFocusReason);
        body->setProperty("cursorPosition", body->property("length"));
        QTRY_VERIFY(body->hasActiveFocus());

        auto *mimeData = new QMimeData;
        mimeData->setText(source);
        // Source editors commonly add presentation HTML. It must not outrank
        // the exact text/plain representation once the payload is code.
        mimeData->setHtml(QStringLiteral(
            "<pre><span>def test_cache_refresh_preserves_active_session(workspace: Workspace):</span><br><br>"
            "    cache = workspace.create_cache()<br><br>    session = workspace.open_session()<br><br>"
            "    cache.store(&quot;theme&quot;, &quot;midnight&quot;)<br><br>"
            "    monitor: EventMonitor = workspace.event_monitor()<br><br>"
            "    with client.refresh_cache(force=True, namespace=&quot;settings&quot;):"
            "</pre>"));
        QGuiApplication::clipboard()->setMimeData(mimeData);

        QVariant pasted;
        QVERIFY(QMetaObject::invokeMethod(root, "pasteClipboard", Q_RETURN_ARG(QVariant, pasted)));
        QVERIFY(pasted.toBool());

        int codeRow    = -1;
        int codeBlocks = 0;
        QTRY_VERIFY(([&]() {
            codeBlocks = 0;
            codeRow    = -1;
            for (int row = 0; row < editor.model()->rowCount(); ++row) {
                if (editor.model()->blockTypeAt(row) != NoteBlockModel::CodeBlock)
                    continue;
                ++codeBlocks;
                codeRow = row;
            }
            return codeBlocks > 0;
        })());
        QCOMPARE(codeBlocks, 1);
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("python"));
        QCOMPARE(editor.model()->data(editor.model()->index(codeRow), NoteBlockModel::TextRole).toString(), source);
        const QString fencedSource = QStringLiteral("```python\n") + source + QStringLiteral("\n```");
        QVERIFY2(editor.text().contains(fencedSource), qPrintable(editor.text()));
    }

    void pastedWebColorsAreRemovedImmediately()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("- item"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *itemEditor = nullptr;
        QTRY_VERIFY(([&] {
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("listItemIndex").toInt() == 0) {
                    itemEditor = candidate;
                    return true;
                }
            }
            return false;
        })());
        itemEditor->forceActiveFocus(Qt::MouseFocusReason);
        QVERIFY(QMetaObject::invokeMethod(itemEditor, "select", Q_ARG(int, 0),
                                          Q_ARG(int, itemEditor->property("length").toInt())));
        QTRY_VERIFY(itemEditor->hasActiveFocus());

        auto *mimeData = new QMimeData;
        mimeData->setText(QStringLiteral("colored"));
        mimeData->setHtml(
            QStringLiteral("<span style=\"color:#ff0000;background-color:#0000ff\"><b>colored</b></span>"));
        QGuiApplication::clipboard()->setMimeData(mimeData);

        QVariant pasted;
        QVERIFY(QMetaObject::invokeMethod(root, "pasteClipboard", Q_RETURN_ARG(QVariant, pasted)));
        QVERIFY(pasted.toBool());

        const QVariant documentProperty = QQmlProperty(itemEditor, QStringLiteral("textDocument")).read();
        auto          *quickDocument    = qobject_cast<QQuickTextDocument *>(documentProperty.value<QObject *>());
        QVERIFY(quickDocument);
        QTextDocument *document = quickDocument->textDocument();
        QTextCursor    cursor(document);
        cursor = document->find(QStringLiteral("colored"));
        QVERIFY(!cursor.isNull());
        const QTextCharFormat format = cursor.charFormat();
        QCOMPARE(format.foreground().style(), Qt::NoBrush);
        QCOMPARE(format.background().style(), Qt::NoBrush);
        QVERIFY(!format.hasProperty(QTextFormat::TextOutline));
        QVERIFY(!format.hasProperty(QTextFormat::TextUnderlineColor));
        QVERIFY(format.fontWeight() >= QFont::Bold);
        QVERIFY(QMetaObject::invokeMethod(root, "flushPendingEditorChanges"));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                 QStringList({ QStringLiteral("**colored**") }));
    }

    void plainTextXmlPasteSurvivesFormatRoundTrip()
    {
        const QString source = QStringLiteral("<svg width=\"24px\" height=\"24px\" viewBox=\"0 0 24 24\" role=\"img\" "
                                              "xmlns=\"http://www.w3.org/2000/svg\"><title>OpenAI icon</title>"
                                              "<path d=\"M22.2819 9.8211a5.9847 5.9847 0 0 0-.5157-4.9108\"");
        Note          note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("replace me"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);

        host.resize(620, 440);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        body->forceActiveFocus(Qt::MouseFocusReason);
        QVERIFY(QMetaObject::invokeMethod(body, "select", Q_ARG(int, 0), Q_ARG(int, body->property("length").toInt())));
        QTRY_VERIFY(body->hasActiveFocus());

        auto *mimeData = new QMimeData;
        mimeData->setText(source);
        QGuiApplication::clipboard()->setMimeData(mimeData);
        QVariant pasted;
        QVERIFY(QMetaObject::invokeMethod(root, "pasteClipboard", Q_RETURN_ARG(QVariant, pasted)));
        QVERIFY(pasted.toBool());

        QTRY_COMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::CodeBlock));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("xml"));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString(), source);

        editor.setMarkdown(false);
        QTRY_VERIFY(!editor.isMarkdown());
        QVERIFY(editor.text().contains(QStringLiteral("```xml\n") + source + QStringLiteral("\n```")));
        editor.setMarkdown(true);
        QTRY_VERIFY(editor.isMarkdown());
        QCOMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::CodeBlock));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TextRole).toString(), source);
    }

private slots:
    void wholeListDragUsesItemLevelStructuralBoundaries()
    {
        const QString  document = QStringLiteral("title\n\n"
                                                 "- sdfsdf\n"
                                                 "- 4354\n"
                                                 "- fdsf\n\n"
                                                 "Another list\n\n"
                                                 "1. 1111\n"
                                                 "2. 2222\n\n"
                                                 "### Later\n\n"
                                                 "- [ ] review backlog\n"
                                                 "- [ ] update documentation\n\n"
                                                 "### Long term\n\n"
                                                 "- recurring review\n"
                                                 "- metrics review\n\n"
                                                 "Reference work\n\n"
                                                 "- add adapter\n"
                                                 "- stream logs");
        NoteBlockModel model;
        model.load(document, true);
        QCOMPARE(model.rowCount(), 10);
        QCOMPARE(model.blockTypeAt(1), int(NoteBlockModel::BulletList));
        QCOMPARE(model.blockTypeAt(2), int(NoteBlockModel::Text));
        QCOMPARE(model.blockTypeAt(3), int(NoteBlockModel::NumberedList));

        QQuickView quick;
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(520, 420);
        quick.rootContext()->setContextProperty(QStringLiteral("noteBlockModel"), &model);
        QQmlComponent component(quick.engine());
        component.setData(R"QML(
            import QtQuick
            import "qrc:/qml/editor" as Editor

            Item {
                QtObject {
                    id: backend
                    property bool markdown: true
                    property string undoText: ""
                    property string redoText: ""
                    property bool canUndo: false
                    property bool canRedo: false
                    function beginHistoryTransaction(kind, state) {}
                    function endHistoryTransaction(state) {}
                }

                Editor.NoteBlockEditorImpl {
                    anchors.fill: parent
                    blockModel: noteBlockModel
                    editorBackend: backend
                }
            }
        )QML",
                          QUrl(QStringLiteral("qrc:/qml/WholeListDragHarness.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QObject *harness = component.create();
        QVERIFY2(harness, qPrintable(component.errorString()));
        quick.setContent(QUrl(QStringLiteral("qrc:/qml/WholeListDragHarness.qml")), &component, harness);
        quick.show();

        auto *root = qobject_cast<QQuickItem *>(quick.rootObject());
        QVERIFY(root);

        QQuickItem *sourceHandle    = nullptr;
        QQuickItem *followingHandle = nullptr;
        QQuickItem *lastHandle      = nullptr;
        QTRY_VERIFY((sourceHandle = quickItemByName(root, QStringLiteral("listLevelReorderHandle-1-0-0"))));
        QTRY_VERIFY((followingHandle = quickItemByName(root, QStringLiteral("blockReorderHandle-2"))));
        QTRY_VERIFY((lastHandle = quickItemByName(root, QStringLiteral("listLevelReorderHandle-3-0-0"))));

        auto *source    = ancestorWithProperty(sourceHandle, "reorderSourceActive");
        auto *following = ancestorWithProperty(followingHandle, "reorderSourceActive");
        auto *last      = ancestorWithProperty(lastHandle, "reorderSourceActive");
        QVERIFY(source);
        QVERIFY(following);
        QVERIFY(last);

        const qreal   sourceHeightBefore = source->height();
        const qreal   followingYBefore   = following->mapToItem(root, QPointF()).y();
        const qreal   lastYBefore        = last->mapToItem(root, QPointF()).y();
        const QPointF from
            = sourceHandle->mapToItem(root, QPointF(sourceHandle->width() / 2, sourceHandle->height() / 2));
        const QPointF to = from + QPointF(80, 0);

        auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
        QVERIFY(controller);
        auto *interBlockLayer = root->findChild<QQuickItem *>(QStringLiteral("interBlockHitLayer"));
        QVERIFY(interBlockLayer);
        QVERIFY(interBlockLayer->isVisible());

        QTest::mousePress(&quick, Qt::LeftButton, Qt::NoModifier, from.toPoint());
        moveMouseAlong(&quick, from, to, 6);

        QTRY_VERIFY(controller->property("dragging").toBool());
        QTRY_VERIFY(!interBlockLayer->isVisible());
        QVERIFY(controller->property("wholeListBlockDrag").toBool());
        QTest::qWait(220);

        QVERIFY2(qAbs(source->height() - sourceHeightBefore) < 1,
                 "Whole-list drag must not collapse both the block and its internal rows");
        QVERIFY2(qAbs(following->mapToItem(root, QPointF()).y() - followingYBefore) < 1,
                 "The paragraph below a horizontal list drag moved vertically");
        QVERIFY2(qAbs(last->mapToItem(root, QPointF()).y() - lastYBefore) < 1,
                 "The following list moved vertically during a horizontal list drag");

        QTest::mouseRelease(&quick, Qt::LeftButton, Qt::NoModifier, to.toPoint());
        QTRY_VERIFY(!controller->property("dragging").toBool());
        QTRY_VERIFY(interBlockLayer->isVisible());
        QCOMPARE(model.contents(), document);

        auto *destinationFirst       = quickItemByName(root, QStringLiteral("listRow-3-0"));
        auto *destinationSecond      = quickItemByName(root, QStringLiteral("listRow-3-1"));
        auto *destinationFirstMarker = quickItemByName(root, QStringLiteral("listMarker-3-0"));
        auto *destinationMarker      = quickItemByName(root, QStringLiteral("listMarker-3-1"));
        QVERIFY(destinationFirst);
        QVERIFY(destinationSecond);
        QVERIFY(destinationFirstMarker);
        QVERIFY(destinationMarker);
        const qreal firstMarkerYBefore   = destinationFirstMarker->mapToItem(root, QPointF()).y();
        const qreal markerDistanceBefore = destinationMarker->mapToItem(root, QPointF()).y()
            - destinationFirstMarker->mapToItem(root, QPointF()).y();
        const QPointF attachFrom
            = sourceHandle->mapToItem(root, QPointF(sourceHandle->width() / 2, sourceHandle->height() / 2));
        auto *editorView = qobject_cast<QQuickItem *>(controller->property("editorView").value<QObject *>());
        QVERIFY(editorView);
        const qreal contentHeightBeforeAttachment = editorView->property("contentHeight").toReal();
        const qreal structuralExtent              = source->height() + editorView->property("spacing").toReal();
        const qreal pointerLeadingOffset          = attachFrom.y() - source->mapToItem(root, QPointF()).y();
        const auto  pointerYForBoundary           = [structuralExtent, pointerLeadingOffset](qreal naturalBoundaryY) {
            return naturalBoundaryY - structuralExtent + pointerLeadingOffset;
        };
        const qreal destinationFirstBoundaryY = destinationFirst->mapToItem(root, QPointF()).y();
        const qreal destinationBoundaryY      = destinationSecond->mapToItem(root, QPointF()).y();
        const qreal destinationEndBoundaryY
            = destinationSecond->mapToItem(root, QPointF(0, destinationSecond->property("naturalHeight").toReal())).y();
        const QPointF attachTo(attachFrom.x(), pointerYForBoundary(destinationBoundaryY));
        const qreal   paragraphBoundaryY = following->mapToItem(root, QPointF()).y();
        // Start safely on the paragraph/block side of the interval. The exact mouse
        // coordinate of the structural midpoint is intentionally discovered below from
        // the controller transition rather than inferred from visual delegate geometry.
        const qreal beforeParagraphBoundaryY = paragraphBoundaryY * 0.75 + destinationFirstBoundaryY * 0.25;

        QTest::mousePress(&quick, Qt::LeftButton, Qt::NoModifier, attachFrom.toPoint());
        const QPointF beforeParagraphSwitch(attachFrom.x(), pointerYForBoundary(beforeParagraphBoundaryY));
        moveMouseAlong(&quick, attachFrom, beforeParagraphSwitch, 8, 15, 50);
        QVERIFY2(qAbs(following->property("reorderOffset").toReal()) < 1,
                 "The paragraph moved before the dragged list reached the item-level list target");

        // The controller chooses a target in the post-removal structural geometry, while
        // QTest drives an integer mouse position through a QQuickView.  Font metrics and
        // layout rounding can therefore put the visual midpoint at a different pointer
        // coordinate on a headless runner.  Find the first real block -> list transition
        // instead of assuming a fixed visual probe is on the list side of that transition.
        QPointF   afterParagraphSwitch;
        bool      reachedFirstListTarget = false;
        const int switchProbeSteps       = qMax(1, int(qAbs(attachTo.y() - beforeParagraphSwitch.y())) + 1);
        for (int step = 1; step <= switchProbeSteps; ++step) {
            const QPointF probe
                = beforeParagraphSwitch + (attachTo - beforeParagraphSwitch) * (qreal(step) / switchProbeSteps);
            QTest::mouseMove(&quick, probe.toPoint(), 1);
            QCoreApplication::processEvents();
            if (controller->property("targetKind").toString() == QStringLiteral("list")
                && controller->property("targetItem").toInt() == 0) {
                afterParagraphSwitch   = probe;
                reachedFirstListTarget = true;
                break;
            }
        }
        QVERIFY2(reachedFirstListTarget,
                 "The downward whole-list drag never reached the first item-level list boundary");
        QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
        QTRY_COMPARE(controller->property("targetItem").toInt(), 0);
        QTRY_VERIFY(controller->property("blockAnimationActive").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(following->property("reorderOffset").toReal() < -1
                                     && following->property("reorderOffset").toReal() >= -structuralExtent - 1,
                                 200);

        QTest::qWait(220);
        QVERIFY2(qAbs(destinationFirstMarker->mapToItem(root, QPointF()).y() - firstMarkerYBefore) < 1,
                 "The destination list moved after the preceding paragraph crossed upward");
        QTest::mouseMove(&quick, beforeParagraphSwitch.toPoint(), 15);
        QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("block"));
        QTest::qWait(30);
        const qreal paragraphOffsetDuringReverse = following->property("reorderOffset").toReal();
        QVERIFY2(paragraphOffsetDuringReverse <= 1 && paragraphOffsetDuringReverse >= -structuralExtent - 1,
                 qPrintable(QStringLiteral("The reverse displacement left its valid range: offset=%1 extent=%2")
                                .arg(paragraphOffsetDuringReverse)
                                .arg(structuralExtent)));
        QVERIFY2(qAbs(destinationFirstMarker->mapToItem(root, QPointF()).y() - firstMarkerYBefore) < 1,
                 "The destination list moved with the preceding paragraph during the reverse animation");
        QTest::qWait(220);
        QVERIFY2(qAbs(following->property("reorderOffset").toReal()) < 1,
                 "The paragraph did not return after the reverse animation");
        QVERIFY2(qAbs(destinationFirstMarker->mapToItem(root, QPointF()).y() - firstMarkerYBefore) < 1,
                 "The destination list did not remain stationary after the reverse animation");
        QTest::mouseMove(&quick, afterParagraphSwitch.toPoint(), 15);
        QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
        QTRY_COMPARE(controller->property("targetItem").toInt(), 0);

        bool      targetAnimatedAsWholeBlock = false;
        bool      targetRetreated            = false;
        bool      firstMarkerReversed        = false;
        int       previousTargetItem         = 0;
        qreal     previousFirstMarkerY       = destinationFirstMarker->mapToItem(root, QPointF()).y();
        const int slowSteps                  = qMax(1, int(qAbs(attachTo.y() - afterParagraphSwitch.y())));
        for (int step = 1; step <= slowSteps; ++step) {
            QTest::mouseMove(
                &quick,
                (afterParagraphSwitch + (attachTo - afterParagraphSwitch) * (qreal(step) / slowSteps)).toPoint(), 15);
            QTest::qWait(40);
            if (controller->property("targetKind").toString() == QStringLiteral("list")) {
                const int currentTargetItem = controller->property("targetItem").toInt();
                if (currentTargetItem < previousTargetItem)
                    targetRetreated = true;
                previousTargetItem = currentTargetItem;
            } else if (qAbs(last->property("reorderOffset").toReal()) > 1) {
                targetAnimatedAsWholeBlock = true;
            }
            const qreal currentFirstMarkerY = destinationFirstMarker->mapToItem(root, QPointF()).y();
            if (currentFirstMarkerY > previousFirstMarkerY + 0.5)
                firstMarkerReversed = true;
            previousFirstMarkerY = currentFirstMarkerY;
        }

        QTRY_VERIFY(controller->property("dragging").toBool());
        QVERIFY2(!targetAnimatedAsWholeBlock, "The destination list animated as a whole before item-level attachment");
        QVERIFY2(!targetRetreated, "The item-level target moved backwards during a downward drag");
        QVERIFY2(!firstMarkerReversed, "The first destination item reversed direction during a slow downward drag");
        QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
        QTRY_COMPARE(controller->property("targetItem").toInt(), 1);
        QTRY_VERIFY(destinationSecond->property("dropSpace").toReal() > 1);
        QTRY_VERIFY(destinationMarker->mapToItem(root, QPointF()).y()
                        - destinationFirstMarker->mapToItem(root, QPointF()).y()
                    > markerDistanceBefore + 1);
        QTest::qWait(220);
        QVERIFY2(qAbs(editorView->property("contentHeight").toReal() - contentHeightBeforeAttachment) < 1,
                 "Attaching a whole list must not duplicate its extent in the document layout");

        const qreal firstMarkerBeforeReverse = destinationFirstMarker->mapToItem(root, QPointF()).y();
        QTest::mouseMove(&quick, QPointF(attachFrom.x(), pointerYForBoundary(destinationFirstBoundaryY)).toPoint(), 15);
        QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
        QTRY_COMPARE(controller->property("targetItem").toInt(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(destinationFirstMarker->mapToItem(root, QPointF()).y() > firstMarkerBeforeReverse + 1,
                                 200);
        QTRY_VERIFY(qAbs(destinationFirstMarker->mapToItem(root, QPointF()).y() - firstMarkerYBefore) < 1);
        QTest::mouseMove(&quick, QPointF(attachFrom.x(), pointerYForBoundary(destinationEndBoundaryY)).toPoint(), 15);
        QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
        QTRY_COMPARE(controller->property("targetItem").toInt(), 2);
        QTest::mouseMove(&quick, attachTo.toPoint(), 15);
        QTRY_COMPARE(controller->property("targetKind").toString(), QStringLiteral("list"));
        QTRY_COMPARE(controller->property("targetItem").toInt(), 1);

        QTest::mouseRelease(&quick, Qt::LeftButton, Qt::NoModifier, attachTo.toPoint());
        QTRY_VERIFY(!controller->property("dragging").toBool());
        QCOMPARE(model.rowCount(), 9);
        QCOMPARE(model.data(model.index(2), NoteBlockModel::ItemsRole).toStringList(),
                 QStringList({ QStringLiteral("1111"), QStringLiteral("sdfsdf"), QStringLiteral("4354"),
                               QStringLiteral("fdsf"), QStringLiteral("2222") }));
    }

    void nestedListItemDragKeepsExactGapAndAnimatesParagraph()
    {
        const QString  document = QStringLiteral("list\n\n"
                                                 "test\n\n"
                                                 "- 1\n"
                                                 "    - 2\n"
                                                 "    - 3\n"
                                                 "    - 4\n"
                                                 "    - 5");
        NoteBlockModel model;
        model.load(document, true);
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.blockTypeAt(2), int(NoteBlockModel::BulletList));

        QQuickView quick;
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(520, 420);
        quick.rootContext()->setContextProperty(QStringLiteral("noteBlockModel"), &model);
        QQmlComponent component(quick.engine());
        component.setData(R"QML(
            import QtQuick
            import "qrc:/qml/editor" as Editor

            Item {
                QtObject {
                    id: backend
                    property bool markdown: true
                    property string undoText: ""
                    property string redoText: ""
                    property bool canUndo: false
                    property bool canRedo: false
                    function beginHistoryTransaction(kind, state) {}
                    function endHistoryTransaction(state) {}
                }

                Editor.NoteBlockEditorImpl {
                    anchors.fill: parent
                    blockModel: noteBlockModel
                    editorBackend: backend
                }
            }
        )QML",
                          QUrl(QStringLiteral("qrc:/qml/NestedListDragHarness.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QObject *harness = component.create();
        QVERIFY2(harness, qPrintable(component.errorString()));
        quick.setContent(QUrl(QStringLiteral("qrc:/qml/NestedListDragHarness.qml")), &component, harness);
        quick.show();

        auto *root = qobject_cast<QQuickItem *>(quick.rootObject());
        QVERIFY(root);

        QQuickItem *firstRow     = nullptr;
        QQuickItem *firstMarker  = nullptr;
        QQuickItem *sourceRow    = nullptr;
        QQuickItem *sourceHandle = nullptr;
        QQuickItem *textHandle   = nullptr;
        QTRY_VERIFY((firstRow = quickItemByName(root, QStringLiteral("listRow-2-0"))));
        QTRY_VERIFY((firstMarker = quickItemByName(root, QStringLiteral("listMarker-2-0"))));
        QTRY_VERIFY((sourceRow = quickItemByName(root, QStringLiteral("listRow-2-1"))));
        QTRY_VERIFY((sourceHandle = quickItemByName(root, QStringLiteral("listReorderHandle-2-1"))));
        QTRY_VERIFY((textHandle = quickItemByName(root, QStringLiteral("blockReorderHandle-1"))));

        auto *listBlock = ancestorWithProperty(sourceHandle, "itemSpacing");
        auto *textBlock = ancestorWithProperty(textHandle, "reorderSourceActive");
        QVERIFY(listBlock);
        QVERIFY(textBlock);

        auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
        QVERIFY(controller);
        QVERIFY(QMetaObject::invokeMethod(controller, "startListDrag", Q_ARG(QVariant, QVariant::fromValue(listBlock)),
                                          Q_ARG(QVariant, QVariant::fromValue(sourceRow))));
        QTRY_VERIFY(controller->property("dragging").toBool());
        QVERIFY(!controller->property("wholeListBlockDrag").toBool());
        QVERIFY(controller->property("blockAnimationActive").toBool());

        // Probe destination transitions after the initial source collapse;
        // otherwise the animated source geometry can move the target mid-step.
        QTRY_VERIFY(sourceRow->height() < 0.5);

        const qreal expectedListGap = sourceRow->property("naturalHeight").toReal()
            + (sourceRow->property("trailingSpace").toReal() <= 0 ? listBlock->property("itemSpacing").toReal() : 0);
        QVERIFY2(qAbs(controller->property("listDraggedHeight").toReal() - expectedListGap) < 1,
                 "A last list item must gain exactly one adjacency spacing at a list insertion target");

        const auto moveDrag = [controller](qreal dy) {
            return QMetaObject::invokeMethod(controller, "moveListDrag", Q_ARG(QVariant, 0.0), Q_ARG(QVariant, dy));
        };
        const qreal sourceTop = sourceRow->mapToItem(root, QPointF()).y();
        const qreal textTop   = textBlock->mapToItem(root, QPointF()).y();
        const int   finalDy   = qFloor(textTop - sourceTop - 100);

        int listTargetDy = 0;
        for (int dy = -1; dy >= finalDy; --dy) {
            QVERIFY(moveDrag(dy));
            QCoreApplication::processEvents();
            if (controller->property("targetKind").toString() == QStringLiteral("list")
                && controller->property("targetItem").toInt() == 0) {
                listTargetDy = dy;
                break;
            }
        }
        QVERIFY2(listTargetDy < 0, "The slow upward drag never reached the gap before the first list item");
        QTRY_VERIFY(qAbs(firstRow->property("dropSpace").toReal() - expectedListGap) < 1);
        const qreal firstMarkerYAtListTarget = firstMarker->mapToItem(root, QPointF()).y();

        const qreal structuralExtent = controller->property("structuralDraggedHeight").toReal();
        QVERIFY2(qAbs(structuralExtent - expectedListGap) < 1,
                 "A partial list range must keep one structural extent across list and block targets");
        bool  sawAnimatedFrame             = false;
        bool  firstRowMovedBeforeParagraph = false;
        qreal maximumFirstMarkerDeviation  = 0;
        for (int dy = listTargetDy - 1; dy >= finalDy; --dy) {
            QVERIFY(moveDrag(dy));
            QCoreApplication::processEvents();
            QTest::qWait(25);
            const qreal paragraphOffset = textBlock->property("reorderOffset").toReal();
            maximumFirstMarkerDeviation
                = qMax(maximumFirstMarkerDeviation,
                       qAbs(firstMarker->mapToItem(root, QPointF()).y() - firstMarkerYAtListTarget));
            if (paragraphOffset <= 0.5
                && qAbs(firstMarker->mapToItem(root, QPointF()).y() - firstMarkerYAtListTarget) > 1) {
                firstRowMovedBeforeParagraph = true;
                break;
            }
            if (paragraphOffset > 0.5) {
                sawAnimatedFrame = paragraphOffset < structuralExtent - 0.5;
                break;
            }
        }
        QVERIFY2(!firstRowMovedBeforeParagraph,
                 "The remaining list started a second animation before the paragraph moved");
        QVERIFY2(sawAnimatedFrame, "The paragraph jumped directly to its final position instead of animating there");
        for (int frame = 0; frame < 20; ++frame) {
            QTest::qWait(10);
            maximumFirstMarkerDeviation
                = qMax(maximumFirstMarkerDeviation,
                       qAbs(firstMarker->mapToItem(root, QPointF()).y() - firstMarkerYAtListTarget));
        }
        QTRY_VERIFY(qAbs(textBlock->property("reorderOffset").toReal() - structuralExtent) < 1);
        QTRY_VERIFY(qAbs(firstMarker->mapToItem(root, QPointF()).y() - firstMarkerYAtListTarget) < 1);
        QVERIFY2(maximumFirstMarkerDeviation < 1,
                 "The visible remaining list item moved during the list-to-block transition");

        QVERIFY(QMetaObject::invokeMethod(controller, "cancelDrag"));
        QTRY_VERIFY(!controller->property("dragging").toBool());
        QTRY_VERIFY(qAbs(firstRow->property("dropSpace").toReal()) < 1);
        QTRY_VERIFY(qAbs(sourceRow->property("collapseSpace").toReal()) < 1);
        QTRY_VERIFY(qAbs(textBlock->property("reorderOffset").toReal()) < 1);

        QQuickItem *levelHandle = nullptr;
        QQuickItem *thirdRow    = nullptr;
        QTRY_VERIFY((levelHandle = quickItemByName(root, QStringLiteral("listLevelReorderHandle-2-1-1"))));
        QTRY_VERIFY((thirdRow = quickItemByName(root, QStringLiteral("listRow-2-2"))));
        auto *editorView = qobject_cast<QQuickItem *>(controller->property("editorView").value<QObject *>());
        QVERIFY(editorView);
        auto *contentItem = qobject_cast<QQuickItem *>(editorView->property("contentItem").value<QObject *>());
        QVERIFY(contentItem);
        auto *thirdContent = qobject_cast<QQuickItem *>(thirdRow->property("dragContent").value<QObject *>());
        QVERIFY(thirdContent);
        auto *sourceContent = qobject_cast<QQuickItem *>(sourceRow->property("dragContent").value<QObject *>());
        QVERIFY(sourceContent);
        QTRY_VERIFY(thirdContent->mapToItem(contentItem, QPointF()).y()
                    > sourceContent->mapToItem(contentItem, QPointF()).y() + 1);
        const qreal sourceTopBeforeDrag = sourceContent->mapToItem(contentItem, QPointF()).y();
        const qreal thirdTopBeforeDrag  = thirdContent->mapToItem(contentItem, QPointF()).y();

        const qreal   handleHeightBeforeDrag = levelHandle->height();
        const qreal   handleTopBeforeDrag    = levelHandle->mapToItem(root, QPointF()).y();
        const QPointF handleFrom
            = levelHandle->mapToItem(root, QPointF(levelHandle->width() / 2, levelHandle->height() / 2));
        const QPointF handleTo = handleFrom + QPointF(0, -24);
        QTest::mousePress(&quick, Qt::LeftButton, Qt::NoModifier, handleFrom.toPoint());
        moveMouseAlong(&quick, handleFrom, handleTo, 4);
        QTRY_VERIFY(controller->property("dragging").toBool());
        QTest::qWait(220);
        QVERIFY2(qAbs(levelHandle->height() - handleHeightBeforeDrag) < 1,
                 "The active level handle collapsed with its source rows");
        QQuickItem *handlePreview = nullptr;
        QTRY_VERIFY((handlePreview = quickItemByName(root, QStringLiteral("editorDragPreview-4"))));
        QVERIFY2(qAbs(handlePreview->height() - handleHeightBeforeDrag) < 1,
                 "The level-handle preview did not preserve its captured height");
        const qreal expectedHandlePreviewTop = handleTopBeforeDrag + handleTo.y() - handleFrom.y();
        QVERIFY2(qAbs(handlePreview->mapToItem(root, QPointF()).y() - expectedHandlePreviewTop) < 2,
                 "The level-handle preview did not follow the drag translation");
        QVERIFY(QMetaObject::invokeMethod(controller, "cancelDrag"));
        QTRY_VERIFY(!controller->property("dragging").toBool());
        QTest::mouseRelease(&quick, Qt::LeftButton, Qt::NoModifier, handleTo.toPoint());
        QTRY_VERIFY(!levelHandle->property("dragging").toBool());
        QTRY_VERIFY(qAbs(levelHandle->height() - handleHeightBeforeDrag) < 1);

        QVariant markerCenterX;
        QVERIFY(QMetaObject::invokeMethod(listBlock, "markerCenterXForIndent", Q_RETURN_ARG(QVariant, markerCenterX),
                                          Q_ARG(QVariant, 1)));
        QVERIFY(QMetaObject::invokeMethod(
            controller, "startListRangeDrag", Q_ARG(QVariant, QVariant::fromValue(listBlock)), Q_ARG(QVariant, 1),
            Q_ARG(QVariant, 5), Q_ARG(QVariant, QVariant::fromValue(levelHandle)), Q_ARG(QVariant, markerCenterX)));
        QTRY_VERIFY(controller->property("dragging").toBool());

        const qreal textBoundary = textBlock->mapToItem(contentItem, QPointF()).y();
        const qreal listBoundary = firstRow->mapToItem(contentItem, QPointF()).y();
        const qreal switchProbe  = (textBoundary + listBoundary) / 2 - 2;
        const qreal rangeDy      = switchProbe - controller->property("startDraggedTopY").toReal();
        QVERIFY(rangeDy < 0);
        QVERIFY(moveDrag(rangeDy));
        QCoreApplication::processEvents();

        QCOMPARE(controller->property("targetKind").toString(), QStringLiteral("block"));
        const qreal thirdTopAfterMove = thirdTopBeforeDrag + rangeDy;
        const qreal textBottom        = textBoundary + textBlock->height();
        QVERIFY2(thirdTopAfterMove > textBottom,
                 qPrintable(QStringLiteral("The fixture must reach the paragraph boundary before the second "
                                           "dragged row overlaps it: third=%1 textBottom=%2 dy=%3")
                                .arg(thirdTopAfterMove)
                                .arg(textBottom)
                                .arg(rangeDy)));
        QTRY_VERIFY(textBlock->property("reorderOffset").toReal() > 0.5);

        QVERIFY(QMetaObject::invokeMethod(controller, "cancelDrag"));
        QTRY_VERIFY(!controller->property("dragging").toBool());
        QCOMPARE(model.contents(), document);
    }

    void blockQuoteDoubleEnterExitsButShiftEnterDoesNot()
    {
        const auto makeHost = [](Note &note, std::unique_ptr<DraftManager> &drafts, std::unique_ptr<NoteEditor> &editor,
                                 std::unique_ptr<DesktopNoteEditorHost> &host) {
            note = Note(new NoteData(nullptr));
            note.setTitle(QStringLiteral("title"));
            note.setText(QStringLiteral("> quote"), Note::Markdown);
            drafts = std::make_unique<DraftManager>(std::make_unique<MemoryDraftStore>());
            editor = std::make_unique<NoteEditor>(note, *drafts);
            host   = std::make_unique<DesktopNoteEditorHost>(editor.get());
            host->resize(520, 360);
            host->show();
        };

        Note                                   note;
        std::unique_ptr<DraftManager>          drafts;
        std::unique_ptr<NoteEditor>            editor;
        std::unique_ptr<DesktopNoteEditorHost> host;
        makeHost(note, drafts, editor, host);
        auto *root = qobject_cast<QQuickItem *>(host->quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *quote = nullptr;
        QTRY_VERIFY((quote = textEditorForBlock(root, 1)));
        quote->forceActiveFocus();
        quote->setProperty("cursorPosition", quote->property("length"));
        QTest::keyClick(host->quickView(), Qt::Key_Return);
        QTRY_COMPARE(editor->model()->blockTypeAt(1), int(NoteBlockModel::BlockQuote));
        QTest::keyClick(host->quickView(), Qt::Key_Return);
        QTRY_VERIFY(editor->model()->rowCount() >= 3);
        QCOMPARE(editor->model()->blockTypeAt(2), int(NoteBlockModel::Text));

        host.reset();
        editor.reset();
        drafts.reset();
        makeHost(note, drafts, editor, host);
        root = qobject_cast<QQuickItem *>(host->quickView()->rootObject());
        QVERIFY(root);
        quote = nullptr;
        QTRY_VERIFY((quote = textEditorForBlock(root, 1)));
        quote->forceActiveFocus();
        quote->setProperty("cursorPosition", quote->property("length"));
        QTest::keyClick(host->quickView(), Qt::Key_Return);
        QTest::keyClick(host->quickView(), Qt::Key_Return, Qt::ShiftModifier);
        QTRY_COMPARE(editor->model()->blockTypeAt(1), int(NoteBlockModel::BlockQuote));
    }

    void predictiveImeCommitDoesNotDuplicateMarkdownBody()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Android"));
        note.setText(QStringLiteral("Test"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        // On desktop, the historical text-commit path must remain the default.
        QCOMPARE(body->property("androidImeWorkaround").toBool(), false);
        // Simulate the Android branch in this shared-editor QML regression.
        QVERIFY(body->setProperty("androidImeWorkaround", true));
        body->forceActiveFocus();
        QTRY_VERIFY(body->hasActiveFocus());
        body->setProperty("cursorPosition", body->property("length"));

        // Android predictive keyboards repeatedly replace their preedit.
        // Until commit, the shared model must retain the last confirmed text.
        QInputMethodEvent preedit(QStringLiteral("Xx"), {});
        QCoreApplication::sendEvent(body, &preedit);
        QCOMPARE(editor.model()->blockTextAt(1), QStringLiteral("Test"));
        QInputMethodEvent replacement(QStringLiteral("Xxx"), {});
        QCoreApplication::sendEvent(body, &replacement);
        QCOMPARE(editor.model()->blockTextAt(1), QStringLiteral("Test"));

        QInputMethodEvent committed;
        committed.setCommitString(QStringLiteral("Xxx"));
        QCoreApplication::sendEvent(body, &committed);
        QTRY_COMPARE(editor.model()->blockTextAt(1), QStringLiteral("TestXxx"));

        QInputMethodEvent nextPreedit(QStringLiteral(" Gg"), {});
        QCoreApplication::sendEvent(body, &nextPreedit);
        QCOMPARE(editor.model()->blockTextAt(1), QStringLiteral("TestXxx"));
        QInputMethodEvent nextCommit;
        nextCommit.setCommitString(QStringLiteral(" Ggdsf"));
        QCoreApplication::sendEvent(body, &nextCommit);
        QTRY_COMPARE(editor.model()->blockTextAt(1), QStringLiteral("TestXxx Ggdsf"));
        QCOMPARE(editor.model()->rowCount(), 2);
    }

    void enterAtEndOfTitleCreatesEditableBodyBlock()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QString(), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        title->forceActiveFocus();
        QTRY_VERIFY(title->hasActiveFocus());
        title->setProperty("cursorPosition", title->property("length"));
        QTest::keyClick(host.quickView(), Qt::Key_Return);

        QTRY_COMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->blockTypeAt(0), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTextAt(0), QStringLiteral("Title"));
        QCOMPARE(editor.model()->blockTextAt(1), QString());
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY2(body->hasActiveFocus(), "Enter at the end of the title must focus the new body block");

        clickQuickItem(host.quickView(), title);
        QTRY_VERIFY2(title->hasActiveFocus(), "The title must remain clickable after splitting it");
        const QPoint below = body->mapToScene(QPointF(body->width() / 2.0, body->height() + 80)).toPoint();
        QTest::mouseClick(host.quickView(), Qt::LeftButton, Qt::NoModifier, below);
        QTest::qWait(50);
        QCOMPARE(editor.model()->rowCount(), 2);
        QTRY_VERIFY(body->hasActiveFocus());
    }

    void touchEnterAtEndOfTitleCreatesEditableBodyWithoutPhantomBlocks()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QString(), Note::Markdown);
        DraftManager                 drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor                   editor(note, drafts);
        DesktopEditorPlatformBackend platform(&editor);
        QQuickView                   view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(480, 420);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/NoteBlockEditor.qml")),
                                  { { QStringLiteral("blockModel"), QVariant::fromValue(editor.model()) },
                                    { QStringLiteral("editorBackend"), QVariant::fromValue(&editor) },
                                    { QStringLiteral("platformBackend"), QVariant::fromValue(&platform) },
                                    { QStringLiteral("touchMode"), true } },
                                  &error),
                 qPrintable(error));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *root = view.rootObject();
        QVERIFY(root);
        auto      *device   = QTest::createTouchDevice();
        const auto tapPoint = [&view, device](const QPoint &point) {
            QTest::touchEvent(&view, device).press(0, point);
            QTest::touchEvent(&view, device).release(0, point);
        };
        const auto tapCenter = [&](QQuickItem *item) {
            tapPoint(item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0)).toPoint());
        };

        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        QTRY_COMPARE(editor.model()->rowCount(), 1);
        QVERIFY(title->setProperty("androidImeWorkaround", true));
        title->forceActiveFocus();
        QTRY_VERIFY(title->hasActiveFocus());
        title->setProperty("cursorPosition", title->property("length"));
        QInputMethodEvent softReturn;
        softReturn.setCommitString(QStringLiteral("\n"));
        QCoreApplication::sendEvent(title, &softReturn);

        QTRY_COMPARE(editor.model()->rowCount(), 2);
        QCOMPARE(editor.model()->blockTypeAt(0), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->blockTextAt(0), QStringLiteral("Title"));
        QCOMPARE(editor.model()->blockTextAt(1), QString());
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QVERIFY2(body->isVisible(), "The body block must be visible below the title");
        QVERIFY2(body->height() > 0, "The body block must have an interactable height");
        QVERIFY2(body->mapToItem(root, QPointF(0, 0)).y()
                     >= title->mapToItem(root, QPointF(0, title->height())).y() - 1,
                 "The body block must sit directly below the title");
        QTRY_VERIFY2(body->hasActiveFocus(), "Enter at the end of the title must focus the new body block");

        tapCenter(title);
        QTRY_VERIFY2(title->hasActiveFocus(), "The title must remain clickable after the split");
        tapCenter(body);
        QTRY_VERIFY2(body->hasActiveFocus(), "The empty body block must accept a cursor");

        // Tapping the blank area below the last block must not create more
        // empty paragraphs.
        const QPointF below = body->mapToItem(root, QPointF(body->width() / 2.0, body->height() + 80));
        tapPoint(below.toPoint());
        QTest::qWait(100);
        QCOMPARE(editor.model()->rowCount(), 2);
        QTRY_VERIFY(body->hasActiveFocus());

        // The newly created empty body block is removable again.
        QTest::keyClick(&view, Qt::Key_Backspace);
        QTRY_COMPARE(editor.model()->rowCount(), 1);
        QCOMPARE(editor.model()->blockTextAt(0), QStringLiteral("Title"));
    }

    void softKeyboardReturnSplitsTitleWithoutDuplicatingBody()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Android"));
        note.setText(QString(), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        QCOMPARE(title->property("androidImeWorkaround").toBool(), false);
        QVERIFY(title->setProperty("androidImeWorkaround", true));
        title->forceActiveFocus();
        QTRY_VERIFY(title->hasActiveFocus());
        title->setProperty("cursorPosition", title->property("length"));
        // Android may commit the newline and the first body text directly from
        // the keyboard, never generating a Qt.Key_Return keypress.
        QInputMethodEvent softReturn;
        softReturn.setCommitString(QStringLiteral("\nTest"));
        QCoreApplication::sendEvent(title, &softReturn);
        QTRY_COMPARE(editor.model()->blockTextAt(0), QStringLiteral("Android"));
        QTRY_COMPARE(editor.model()->blockTextAt(1), QStringLiteral("Test"));
        QCOMPARE(editor.model()->contents().count(QStringLiteral("Test")), 1);
        QQuickItem *body = nullptr;
        QTRY_VERIFY((body = textEditorForBlock(root, 1)));
        QTRY_VERIFY(body->hasActiveFocus());
    }

    void softKeyboardReturnSplitsChecklistWithoutDuplicatingItems()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Android"));
        note.setText(QStringLiteral("- [ ] Task 1"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);

        const auto listEditor = [root](int item) -> QQuickItem * {
            for (QQuickItem *candidate : textEditors(root)) {
                if (candidate->property("blockIndex").toInt() == 1
                    && candidate->property("listItemIndex").toInt() == item)
                    return candidate;
            }
            return nullptr;
        };
        QQuickItem *first = nullptr;
        QTRY_VERIFY((first = listEditor(0)));
        QVERIFY(first->setProperty("androidImeWorkaround", true));
        first->forceActiveFocus();
        QTRY_VERIFY(first->hasActiveFocus());
        first->setProperty("cursorPosition", first->property("length"));
        const qreal firstHeight   = first->implicitHeight();
        auto       *firstDocument = first->property("textDocument").value<QQuickTextDocument *>()->textDocument();
        const QPointer<QQuickItem> originalFirst(first);

        // A soft keyboard may commit only '\n': no Key_Return is dispatched.
        QInputMethodEvent nextItem;
        nextItem.setCommitString(QStringLiteral("\n"));
        QCoreApplication::sendEvent(first, &nextItem);
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("Task 1"), QString() }));
        QQuickItem *second = nullptr;
        QTRY_VERIFY((second = listEditor(1)));
        QTRY_VERIFY(second->hasActiveFocus());
        // The IME's separator belongs to the structural split, not to the old
        // item's QTextDocument: a leftover paragraph adds a visible blank line.
        QTRY_COMPARE(firstDocument->toPlainText(), QStringLiteral("Task 1"));
        QTRY_COMPARE(first->implicitHeight(), firstHeight);
        QVERIFY(second->setProperty("androidImeWorkaround", true));
        second->setProperty("cursorPosition", second->property("length"));

        QInputMethodEvent exitList;
        exitList.setCommitString(QStringLiteral("\n"));
        QCoreApplication::sendEvent(second, &exitList);
        QTRY_COMPARE(editor.model()->rowCount(), 3);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::CheckList));
        QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                 QStringList({ QStringLiteral("Task 1") }));
        QCOMPARE(editor.model()->contents().count(QStringLiteral("Task 1")), 1);
        QTRY_COMPARE(listEditor(0), originalFirst.data());
        QVERIFY(originalFirst);
    }

    void backspaceInEmptyListItemKeepsPrecedingMedia_data()
    {
        QTest::addColumn<QString>("mediaType");
        QTest::addColumn<int>("itemCount");
        QTest::addColumn<int>("emptyItem");
        for (const auto &type : { QStringLiteral("application/pdf"), QStringLiteral("image/png"),
                                  QStringLiteral("audio/wav"), QStringLiteral("video/mp4") }) {
            QTest::newRow(qPrintable(type + QStringLiteral("-only-item"))) << type << 1 << 0;
            QTest::newRow(qPrintable(type + QStringLiteral("-first-item"))) << type << 2 << 0;
            QTest::newRow(qPrintable(type + QStringLiteral("-last-item"))) << type << 2 << 1;
        }
    }

    void backspaceInEmptyListItemKeepsPrecedingMedia()
    {
        QFETCH(QString, mediaType);
        QFETCH(int, itemCount);
        QFETCH(int, emptyItem);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        note.setText(QStringLiteral("- [ ] First"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        if (itemCount > 1)
            editor.model()->insertListItem(1, 1, QStringLiteral("Last"));
        editor.model()->setListItem(1, emptyItem, QString());
        const bool    attachment = mediaType.startsWith(QLatin1String("application/"));
        const QString uri        = mediaType.startsWith(QLatin1String("image/"))
            ? QStringLiteral("qrc:/svg/video-x-generic-symbolic.svg")
            : QStringLiteral("anykeep-media:/missing/backspace-boundary");
        if (attachment)
            editor.model()->insertAttachment(1, uri, QStringLiteral("File"), mediaType, 0);
        else
            editor.model()->insertMedia(1, uri, QStringLiteral("Media"), mediaType, 0, 64, 48);
        const int   mediaBlockType = attachment ? int(NoteBlockModel::Attachment) : int(NoteBlockModel::Media);
        QStringList remaining
            = editor.model()->data(editor.model()->index(2), NoteBlockModel::ItemsRole).toStringList();
        remaining.removeAt(emptyItem);
        const QString         original = editor.model()->contents();
        DesktopNoteEditorHost host(&editor);
        host.resize(650, 600);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *cell  = nullptr;
        QQuickItem *media = nullptr;
        QTRY_VERIFY(
            (cell = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", emptyItem)));
        QTRY_VERIFY(
            (media = quickItemByName(
                 root, attachment ? QStringLiteral("attachmentBlockEditor-1") : QStringLiteral("mediaBlockEditor-1"))));
        const QPointer<QQuickItem> originalMedia(media);
        QVERIFY(cell->setProperty("androidImeWorkaround", true));
        cell->forceActiveFocus();
        QTRY_VERIFY(cell->hasActiveFocus());
        QCOMPARE(cell->property("blockIndex").toInt(), 2);
        QCOMPARE(cell->property("length").toInt(), 0);
        QTest::keyClick(host.quickView(), Qt::Key_Backspace);
        QCOMPARE(editor.model()->rowCount(), 3);
        QCOMPARE(editor.model()->blockTypeAt(1), mediaBlockType);
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::UrlRole).toString(), uri);
        QVERIFY(originalMedia);
        if (itemCount == 1) {
            QCOMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Text));
            QQuickItem *paragraph = nullptr;
            QTRY_VERIFY((paragraph = textEditorForBlock(root, 2)) && paragraph->hasActiveFocus());
        } else {
            QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::ItemsRole).toStringList(),
                     remaining);
            QQuickItem *previous = nullptr;
            QTRY_VERIFY(
                (previous = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "listItemIndex", 0))
                && previous->hasActiveFocus());
        }
        const QString after = editor.model()->contents();
        QVERIFY(editor.undo());
        QTRY_COMPARE(editor.model()->contents(), original);
        QCOMPARE(editor.model()->blockTypeAt(1), mediaBlockType);
        QVERIFY(editor.redo());
        QTRY_COMPARE(editor.model()->contents(), after);
        QCOMPARE(editor.model()->blockTypeAt(1), mediaBlockType);
    }

    void deletingInTableCellKeepsAdjacentAttachment_data()
    {
        QTest::addColumn<bool>("backwards");
        QTest::newRow("backspace") << true;
        QTest::newRow("delete") << false;
    }

    void deletingInTableCellKeepsAdjacentAttachment()
    {
        QFETCH(bool, backwards);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Table"));
        note.setText(QStringLiteral("| A | B |\n| --- | --- |\n| One | Two |"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->setTableCell(1, 0, QString());
        const int     attachmentRow = backwards ? 1 : 2;
        const int     tableRow      = backwards ? 2 : 1;
        const QString uri           = QStringLiteral("anykeep-media:/missing/table-boundary");
        editor.model()->insertAttachment(attachmentRow, uri, QStringLiteral("File"), QStringLiteral("application/pdf"),
                                         0);
        const QString         original = editor.model()->contents();
        DesktopNoteEditorHost host(&editor);
        host.resize(650, 600);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *cell = nullptr;
        QTRY_VERIFY(
            (cell = quickItemByNameAndProperty(root, QStringLiteral("noteBlockTextArea"), "tableCellIndex", 0)));
        QVERIFY(cell->setProperty("androidImeWorkaround", true));
        cell->forceActiveFocus();
        QTRY_VERIFY(cell->hasActiveFocus());
        QCOMPARE(cell->property("length").toInt(), 0);
        QTest::keyClick(host.quickView(), backwards ? Qt::Key_Backspace : Qt::Key_Delete);
        QCOMPARE(editor.model()->rowCount(), 3);
        QCOMPARE(editor.model()->blockTypeAt(attachmentRow), int(NoteBlockModel::Attachment));
        QCOMPARE(editor.model()->data(editor.model()->index(attachmentRow), NoteBlockModel::UrlRole).toString(), uri);
        QCOMPARE(editor.model()->blockTypeAt(tableRow), int(NoteBlockModel::Table));
        QCOMPARE(editor.model()->contents(), original);
    }

    void softKeyboardReturnKeepsPreviousTextAlignedWithMarker_data()
    {
        QTest::addColumn<QString>("body");
        QTest::addColumn<int>("padding");
        QTest::newRow("single-line") << QStringLiteral("- [ ] First") << 0;
        QTest::newRow("single-line-touch-padding") << QStringLiteral("- [ ] First") << 4;
        QTest::newRow("wrapped-touch-padding")
            << QStringLiteral("- [ ] %1").arg(QStringLiteral("Wrapped list text ").repeated(8)) << 4;
        QTest::newRow("bullet-touch-padding") << QStringLiteral("- First") << 4;
        QTest::newRow("numbered-touch-padding") << QStringLiteral("1. First") << 4;
    }

    void softKeyboardReturnKeepsPreviousTextAlignedWithMarker()
    {
        QFETCH(QString, body);
        QFETCH(int, padding);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        note.setText(body, Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *row    = nullptr;
        QQuickItem *marker = nullptr;
        QTRY_VERIFY((row = quickItemByName(root, QStringLiteral("listRow-1-0"))));
        QTRY_VERIFY((marker = quickItemByName(root, QStringLiteral("listMarker-1-0"))));
        auto *cell   = qobject_cast<QQuickItem *>(row->property("listEditor").value<QObject *>());
        auto *layout = qobject_cast<QQuickItem *>(row->property("dragContent").value<QObject *>());
        QVERIFY(cell && layout);
        QVERIFY(cell->setProperty("topPadding", padding));
        QVERIFY(cell->setProperty("bottomPadding", padding));
        // Match the Android touch target in the desktop harness. The marker
        // stays taller than one text line while the IME commits its newline.
        QVERIFY(QQmlProperty(marker, QStringLiteral("Layout.preferredHeight"), QQmlEngine::contextForObject(marker))
                    .write(44));
        QTRY_COMPARE(marker->height(), 44);
        const bool checklist = editor.model()->blockTypeAt(1) == int(NoteBlockModel::CheckList);
        auto      *paintedMarker
            = quickItemByName(root, checklist ? QStringLiteral("taskMarker-1-0") : QStringLiteral("listGlyph-1-0"));
        QVERIFY(paintedMarker);
        if (checklist)
            QVERIFY(paintedMarker->setProperty("height", 44));
        layout->ensurePolished();
        QVERIFY(cell->setProperty("androidImeWorkaround", true));
        cell->forceActiveFocus();
        QTRY_VERIFY(cell->hasActiveFocus());
        cell->setProperty("cursorPosition", cell->property("length"));
        const qreal textTop    = cell->mapToItem(row, QPointF()).y();
        const qreal markerTop  = paintedMarker->mapToItem(row, QPointF()).y();
        const qreal textHeight = cell->implicitHeight();
        QRectF      firstLine;
        QVERIFY(QMetaObject::invokeMethod(cell, "positionToRectangle", Q_RETURN_ARG(QRectF, firstLine), Q_ARG(int, 0)));
        QVERIFY(qAbs(textTop + firstLine.center().y() - markerTop - paintedMarker->height() / 2) <= 1);

        QInputMethodEvent nextItem;
        nextItem.setCommitString(QStringLiteral("\n"));
        QCoreApplication::sendEvent(cell, &nextItem);
        QCOMPARE(editor.model()->listItemCountAt(1), 1);
        // Lay out the IME's intermediate document before the deferred split
        // removes the separator. Inspecting only the final frame misses the hop.
        layout->ensurePolished();
        QVERIFY(cell->implicitHeight() > textHeight);
        QCOMPARE(paintedMarker->mapToItem(row, QPointF()).y(), markerTop);
        QCOMPARE(cell->mapToItem(row, QPointF()).y(), textTop);
        QTRY_COMPARE(editor.model()->listItemCountAt(1), 2);
        layout->ensurePolished();
        QCOMPARE(cell->mapToItem(row, QPointF()).y(), textTop);
        QCOMPARE(paintedMarker->mapToItem(row, QPointF()).y(), markerTop);
        QCOMPARE(cell->implicitHeight(), textHeight);
    }

    void listReturnPreservesExistingTextDocument_data()
    {
        QTest::addColumn<bool>("softKeyboard");
        QTest::addColumn<int>("splitPosition");
        QTest::addColumn<QString>("commit");
        QTest::newRow("ime-end") << true << -1 << QStringLiteral("\n");
        QTest::newRow("ime-middle") << true << 4 << QStringLiteral("\n");
        QTest::newRow("ime-with-next-text") << true << -1 << QStringLiteral("\nNext");
        QTest::newRow("physical-end") << false << -1 << QString();
        QTest::newRow("physical-middle") << false << 4 << QString();
    }

    void listReturnPreservesExistingTextDocument()
    {
        QFETCH(bool, softKeyboard);
        QFETCH(int, splitPosition);
        QFETCH(QString, commit);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        note.setText(QStringLiteral("- [ ] **Keep** [link](https://example.org)"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *row = nullptr;
        QTRY_VERIFY((row = quickItemByName(root, QStringLiteral("listRow-1-0"))));
        auto *cell = qobject_cast<QQuickItem *>(row->property("listEditor").value<QObject *>());
        QVERIFY(cell);
        QVERIFY(cell->setProperty("androidImeWorkaround", true));
        cell->forceActiveFocus();
        QTRY_VERIFY(cell->hasActiveFocus());
        auto         *document = cell->property("textDocument").value<QQuickTextDocument *>()->textDocument();
        const QString original = document->toPlainText();
        const int     position = splitPosition < 0 ? original.size() : splitPosition;
        cell->setProperty("cursorPosition", position);
        QSignalSpy changes(document, &QTextDocument::contentsChange);
        QVERIFY(changes.isValid());
        if (softKeyboard) {
            QInputMethodEvent nextItem;
            nextItem.setCommitString(commit);
            QCoreApplication::sendEvent(cell, &nextItem);
            // Qt also reports preedit-format invalidation over the original
            // paragraph during dispatch. Observe our deferred structural split.
            changes.clear();
        } else {
            QTest::keyClick(host.quickView(), Qt::Key_Return);
        }
        QTRY_COMPARE(editor.model()->listItemCountAt(1), 2);
        QQuickItem *nextRow = nullptr;
        QTRY_VERIFY((nextRow = quickItemByName(root, QStringLiteral("listRow-1-1"))));
        auto *nextCell = qobject_cast<QQuickItem *>(nextRow->property("listEditor").value<QObject *>());
        QVERIFY(nextCell);
        QTRY_VERIFY(nextCell->hasActiveFocus());
        QTRY_COMPARE(document->toPlainText(), original.left(position));
        QCOMPARE(cell->property("sourceTextPending").toBool(), false);
        auto *nextDocument = nextCell->property("textDocument").value<QQuickTextDocument *>()->textDocument();
        QCOMPARE(nextDocument->toPlainText(),
                 ((softKeyboard ? commit.mid(1) : QString()) + original.mid(position)).trimmed());
        QVERIFY(document->find(QStringLiteral("Keep")).charFormat().fontWeight() >= QFont::Bold);
        if (position == original.size())
            QCOMPARE(document->find(QStringLiteral("link")).charFormat().anchorHref(),
                     QStringLiteral("https://example.org"));
        // Replacing TextArea.text clears the prefix and rebuilds its layout.
        // Only the separator and the suffix moving to the next item may change.
        for (const auto &change : changes) {
            QVERIFY2(change.at(1).toInt() == 0 || change.at(0).toInt() >= position,
                     qPrintable(QStringLiteral("Return replaced retained text: from=%1 removed=%2 added=%3")
                                    .arg(change.at(0).toInt())
                                    .arg(change.at(1).toInt())
                                    .arg(change.at(2).toInt())));
        }
    }

    void checklistItemRemovalKeepsUnchangedDelegates_data()
    {
        QTest::addColumn<bool>("duplicateItems");
        QTest::newRow("distinct") << false;
        QTest::newRow("duplicate") << true;
    }

    void checklistItemRemovalKeepsUnchangedDelegates()
    {
        QFETCH(bool, duplicateItems);
        const QString lastText = duplicateItems ? QStringLiteral("Remove middle") : QStringLiteral("Keep last");
        Note          note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        note.setText(QStringLiteral("- [ ] Keep first\n- [x] Remove middle\n- [ ] %1\n- [x] Keep tail").arg(lastText),
                     Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 500);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *first  = nullptr;
        QQuickItem *middle = nullptr;
        QQuickItem *last   = nullptr;
        QQuickItem *tail   = nullptr;
        QTRY_VERIFY((first = quickItemByName(root, QStringLiteral("listRow-1-0"))));
        QTRY_VERIFY((middle = quickItemByName(root, QStringLiteral("listRow-1-1"))));
        QTRY_VERIFY((last = quickItemByName(root, QStringLiteral("listRow-1-2"))));
        QTRY_VERIFY((tail = quickItemByName(root, QStringLiteral("listRow-1-3"))));
        const QPointer<QQuickItem> originalFirst(first), originalLast(last), originalTail(tail);
        QSignalSpy                 reset(editor.model(), &QAbstractItemModel::modelReset);
        QSignalSpy                 removed(editor.model(), &QAbstractItemModel::rowsRemoved);

        middle->setProperty("swipeOffset", -middle->width());
        QVERIFY(QMetaObject::invokeMethod(middle, "removeBySwipe"));
        QTRY_COMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::ItemsRole).toStringList(),
                     QStringList({ QStringLiteral("Keep first"), lastText, QStringLiteral("Keep tail") }));
        QCOMPARE(reset.count(), 0);
        QCOMPARE(removed.count(), 0);
        QVERIFY(originalFirst && originalLast && originalTail);
        QTRY_COMPARE(quickItemByName(root, QStringLiteral("listRow-1-0")), originalFirst.data());
        QTRY_COMPARE(quickItemByName(root, QStringLiteral("listRow-1-1")), originalLast.data());
        QTRY_COMPARE(quickItemByName(root, QStringLiteral("listRow-1-2")), originalTail.data());
        QCOMPARE(originalLast->property("itemText").toString(), lastText);
        QCOMPARE(originalLast->property("swipeOffset").toReal(), 0);
        QCOMPARE(originalTail->property("itemChecked").toBool(), true);
        auto *focused = qobject_cast<QQuickItem *>(originalLast->property("listEditor").value<QObject *>());
        QVERIFY(focused);
        QTRY_VERIFY(focused->hasActiveFocus());
    }

    void softKeyboardReturnKeepsFollowingEmptyItemEditor()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        note.setText(QStringLiteral("- [ ] First\n- [ ] Placeholder\n- [x] Tail"), Note::Markdown);
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(note, drafts);
        editor.model()->setListItem(1, 1, QString());
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *first     = nullptr;
        QQuickItem *following = nullptr;
        QTRY_VERIFY((first = quickItemByName(root, QStringLiteral("listRow-1-0"))));
        QTRY_VERIFY((following = quickItemByName(root, QStringLiteral("listRow-1-1"))));
        const QPointer<QQuickItem> originalFollowing(following);
        auto                      *cell = qobject_cast<QQuickItem *>(first->property("listEditor").value<QObject *>());
        QVERIFY(cell);
        QVERIFY(cell->setProperty("androidImeWorkaround", true));
        cell->forceActiveFocus();
        QTRY_VERIFY(cell->hasActiveFocus());
        cell->setProperty("cursorPosition", cell->property("length"));
        QInputMethodEvent nextItem;
        nextItem.setCommitString(QStringLiteral("\n"));
        QCoreApplication::sendEvent(cell, &nextItem);
        QTRY_COMPARE(editor.model()->listItemCountAt(1), 4);
        QVERIFY(originalFollowing);
        QTRY_COMPARE(quickItemByName(root, QStringLiteral("listRow-1-2")), originalFollowing.data());
        auto *newRow = quickItemByName(root, QStringLiteral("listRow-1-1"));
        QVERIFY(newRow && newRow != originalFollowing);
        auto *newCell = qobject_cast<QQuickItem *>(newRow->property("listEditor").value<QObject *>());
        QVERIFY(newCell);
        QTRY_VERIFY(newCell->hasActiveFocus());
    }

    void unlistingChecklistItemKeepsSurvivingEditors_data()
    {
        QTest::addColumn<int>("item");
        QTest::newRow("first") << 0;
        QTest::newRow("middle") << 1;
        QTest::newRow("last") << 2;
    }

    void unlistingChecklistItemKeepsSurvivingEditors()
    {
        QFETCH(int, item);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        note.setText(QStringLiteral("- [ ] First\n- [x] Second\n- [ ] Last"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        const int   keptItem  = item == 0 ? 1 : 0;
        const int   keptBlock = item == 0 ? 2 : 1;
        QQuickItem *kept      = nullptr;
        QQuickItem *target    = nullptr;
        QTRY_VERIFY((kept = quickItemByName(root, QStringLiteral("listRow-1-%1").arg(keptItem))));
        QTRY_VERIFY((target = quickItemByName(root, QStringLiteral("listRow-1-%1").arg(item))));
        const QPointer<QQuickItem> originalKept(kept);
        auto *targetEditor = qobject_cast<QQuickItem *>(target->property("listEditor").value<QObject *>());
        QVERIFY(targetEditor);
        const QString paragraphText = target->property("itemText").toString();
        targetEditor->forceActiveFocus();
        targetEditor->setProperty("cursorPosition", 0);
        QTRY_VERIFY(targetEditor->hasActiveFocus());
        QSignalSpy reset(editor.model(), &QAbstractItemModel::modelReset);
        QSignalSpy removed(editor.model(), &QAbstractItemModel::rowsRemoved);
        QTest::keyClick(host.quickView(), Qt::Key_Backspace);
        QTRY_COMPARE(editor.model()->rowCount(), item == 1 ? 4 : 3);
        const int paragraphRow = item == 0 ? 1 : 2;
        QCOMPARE(editor.model()->blockTextAt(paragraphRow), paragraphText);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(removed.count(), 0);
        QVERIFY(originalKept);
        QTRY_COMPARE(quickItemByName(root, QStringLiteral("listRow-%1-0").arg(keptBlock)), originalKept.data());
        QQuickItem *paragraph = nullptr;
        QTRY_VERIFY((paragraph = textEditorForBlock(root, paragraphRow)));
        QTRY_VERIFY(paragraph->hasActiveFocus());
    }

    void removingOnlyChecklistItemKeepsOtherBlocks_data()
    {
        QTest::addColumn<bool>("dragOutside");
        QTest::newRow("swipe") << false;
        QTest::newRow("drag-outside") << true;
    }

    void removingOnlyChecklistItemKeepsOtherBlocks()
    {
        QFETCH(bool, dragOutside);
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Checklist"));
        note.setText(QStringLiteral("Before\n\n- [ ] Only item\n\nAfter"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 500);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *before = nullptr;
        QQuickItem *after  = nullptr;
        QQuickItem *row    = nullptr;
        QTRY_VERIFY((before = textEditorForBlock(root, 1)));
        QTRY_VERIFY((after = textEditorForBlock(root, 3)));
        QTRY_VERIFY((row = quickItemByName(root, QStringLiteral("listRow-2-0"))));
        const QPointer<QQuickItem> originalBefore(before), originalAfter(after);
        QSignalSpy                 reset(editor.model(), &QAbstractItemModel::modelReset);
        QSignalSpy                 removed(editor.model(), &QAbstractItemModel::rowsRemoved);
        if (dragOutside) {
            auto *controller = root->findChild<QObject *>(QStringLiteral("editorReorderController"));
            auto *list       = ancestorWithProperty(row, "itemData");
            auto *view       = ancestorWithProperty(row, "currentFindText");
            QVERIFY(controller && list && view);
            QVERIFY(QMetaObject::invokeMethod(controller, "startListDrag", Q_ARG(QVariant, QVariant::fromValue(list)),
                                              Q_ARG(QVariant, QVariant::fromValue(row))));
            QTRY_VERIFY(controller->property("dragging").toBool());
            QTest::qWait(180);
            QVERIFY(QMetaObject::invokeMethod(controller, "moveListDrag", Q_ARG(QVariant, view->width() + 100),
                                              Q_ARG(QVariant, 0.0)));
            QVERIFY(QMetaObject::invokeMethod(controller, "finishListDrag"));
            QTRY_VERIFY(!controller->property("dragging").toBool());
        } else {
            QVERIFY(QMetaObject::invokeMethod(row, "removeBySwipe"));
        }
        QTRY_COMPARE(editor.model()->blockTypeAt(2), int(NoteBlockModel::Text));
        QCOMPARE(editor.model()->rowCount(), 4);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(removed.count(), 0);
        QVERIFY(originalBefore && originalAfter);
        QCOMPARE(textEditorForBlock(root, 1), originalBefore.data());
        QCOMPARE(textEditorForBlock(root, 3), originalAfter.data());
        QQuickItem *paragraph = nullptr;
        QTRY_VERIFY((paragraph = textEditorForBlock(root, 2)));
        QTRY_VERIFY(paragraph->hasActiveFocus());
    }

    void softKeyboardReturnPreservesExistingBody()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Android"));
        note.setText(QStringLiteral("Original body"), Note::Markdown);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 420);
        host.show();
        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        QVERIFY(title->setProperty("androidImeWorkaround", true));
        title->forceActiveFocus();
        QTRY_VERIFY(title->hasActiveFocus());
        title->setProperty("cursorPosition", title->property("length"));
        QInputMethodEvent softReturn;
        softReturn.setCommitString(QStringLiteral("\nTest"));
        QCoreApplication::sendEvent(title, &softReturn);
        QTRY_COMPARE(editor.model()->blockTextAt(0), QStringLiteral("Android"));
        QTRY_COMPARE(editor.model()->blockTextAt(1), QStringLiteral("Test"));
        QTRY_COMPARE(editor.model()->blockTextAt(2), QStringLiteral("Original body"));
        QCOMPARE(editor.model()->contents().count(QStringLiteral("Test")), 1);
    }

    void focusedPlainTextEditsUpdateDisplayTitleImmediately()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QString());
        note.setText(QString(), Note::PlainText);
        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(note, drafts);
        DesktopNoteEditorHost host(&editor);
        host.resize(520, 360);
        host.show();

        auto *root = qobject_cast<QQuickItem *>(host.quickView()->rootObject());
        QVERIFY(root);
        QQuickItem *title = nullptr;
        QTRY_VERIFY((title = textEditorForBlock(root, 0)));
        title->forceActiveFocus();
        typeKeys(host.quickView(), QStringLiteral("Live title"));
        QTRY_COMPARE(editor.displayTitle(), QStringLiteral("Live title"));
        QCOMPARE(editor.note().title(), QStringLiteral("Live title"));
    }

    void regressionPendingSourceSyncPreservesToolbarSelection() { pendingSourceSyncPreservesToolbarSelection(); }

    void regressionCodeActionConvertsMultilineTextSelectionWithoutBlankParagraphs()
    {
        codeActionConvertsMultilineTextSelectionWithoutBlankParagraphs();
    }

    void regressionCodeBlockTabAndShiftTabAdjustSelectedLineIndentation()
    {
        codeBlockTabAndShiftTabAdjustSelectedLineIndentation();
    }

    void regressionListToolbarConvertsMultilineTextSelection() { listToolbarConvertsMultilineTextSelection(); }

    void regressionTypingAndPasteCollapseSelectionAcrossListItems()
    {
        typingAndPasteCollapseSelectionAcrossListItems();
    }

    void regressionUnlistingAtItemStartKeepsCursorAtFormerItemStart()
    {
        unlistingAtItemStartKeepsCursorAtFormerItemStart();
    }

    void regressionUpFromFirstCodeLineInsertsTemporaryTitleParagraph()
    {
        upFromFirstCodeLineInsertsTemporaryTitleParagraph();
    }

    void regressionDeletingAcrossAdjacentCodeBlocksKeepsLiteralLineBreaks()
    {
        deletingAcrossAdjacentCodeBlocksKeepsLiteralLineBreaks();
    }

    void regressionDraggingTextSelectionAcrossTrailingAudioHighlightsPlayer()
    {
        draggingTextSelectionAcrossTrailingAudioHighlightsPlayer();
    }

    void regressionDraggingUpFromTrailingAreaKeepsTemporarySelectionAnchor()
    {
        draggingUpFromTrailingAreaKeepsTemporarySelectionAnchor();
    }

    void regressionDraggingUpFromTrailingAreaVisuallySelectsFinalImage()
    {
        draggingUpFromTrailingAreaVisuallySelectsFinalImage();
    }

    void regressionExternalTextInsertionUsesDropPosition() { externalTextInsertionUsesDropPosition(); }

    void regressionFindRunsWhileTheQueryIsTyped() { findRunsWhileTheQueryIsTyped(); }

    void regressionTableShiftUpSelectsTheRowAndDeleteClearsIt() { tableShiftUpSelectsTheRowAndDeleteClearsIt(); }
    void regressionTableNoteOpensWithoutRehighlightingEveryCellPerCell()
    {
        tableNoteOpensWithoutRehighlightingEveryCellPerCell();
    }
    void regressionTableCellWidthsMeasuredFromMarkdownMatchTheCells()
    {
        tableCellWidthsMeasuredFromMarkdownMatchTheCells();
    }

    void regressionLineSelectionHelperSelectsOnlyTheClickedLine() { lineSelectionHelperSelectsOnlyTheClickedLine(); }

    void regressionEnterAfterLinkLeavesLinkFormatting() { enterAfterLinkLeavesLinkFormatting(); }

    void regressionEnterAfterTypedTagPromotesTagLineAndFocusesFollowingText()
    {
        enterAfterTypedTagPromotesTagLineAndFocusesFollowingText();
        enterAfterTypedTagPromotesTagLineAndFocusesFollowingText(true);
    }

    void regressionPlainTextDropKeepsLiteralNewlines() { plainTextDropKeepsLiteralNewlines(); }

    void regressionMultilineDropIntoEmptyNoteSplitsTitleAndBody() { multilineDropIntoEmptyNoteSplitsTitleAndBody(); }

    void regressionCodeMimeCreatesCodeBlockButCodeTargetKeepsItsBlock()
    {
        codeMimeCreatesCodeBlockButCodeTargetKeepsItsBlock();
    }

    void regressionGenericCodeSignalsCreatePlainCodeBlocksForDropAndPaste()
    {
        genericCodeSignalsCreatePlainCodeBlocksForDropAndPaste();
    }

    void regressionQtCreatorPlainTextCodeSurvivesFocusFlushAndFormatChanges()
    {
        qtCreatorPlainTextCodeSurvivesFocusFlushAndFormatChanges();
    }

    void regressionPythonClipboardUsesExactPlainTextInsteadOfRichHtmlFragments()
    {
        pythonClipboardUsesExactPlainTextInsteadOfRichHtmlFragments();
    }

    void regressionPastedWebColorsAreRemovedImmediately() { pastedWebColorsAreRemovedImmediately(); }

    void regressionPlainTextXmlPasteSurvivesFormatRoundTrip() { plainTextXmlPasteSurvivesFormatRoundTrip(); }
};

QTEST_MAIN(EditorQmlTest)

#include "editorqml_test.moc"
