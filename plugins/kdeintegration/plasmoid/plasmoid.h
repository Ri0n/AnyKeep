#ifndef ANYKEEP_PLASMOID_H
#define ANYKEEP_PLASMOID_H

#include <QAbstractListModel>
#include <QString>
#include <QVariantList>
#include <QWindow>
#include <qqmlintegration.h>

class QDBusInterface;
class QDBusServiceWatcher;
class QTimer;

class NotesModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    Q_PROPERTY(int connectivityState READ connectivityState NOTIFY connectivityChanged)
    Q_PROPERTY(QString connectivityText READ connectivityText NOTIFY connectivityChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(bool loadingMore READ loadingMore NOTIFY loadingMoreChanged)
    Q_PROPERTY(bool hasMore READ hasMore NOTIFY hasMoreChanged)
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(bool searchInBody READ searchInBody WRITE setSearchInBody NOTIFY searchInBodyChanged)
    Q_PROPERTY(bool searchingBody READ searchingBody NOTIFY searchingBodyChanged)
    Q_PROPERTY(int visibleRows READ visibleRows NOTIFY visibleRowsChanged)
    Q_PROPERTY(bool inSystemTray READ inSystemTray WRITE setInSystemTray NOTIFY inSystemTrayChanged)

public:
    enum Role {
        NoteIdRole = Qt::UserRole + 1,
        StorageIdRole,
        TitleRole,
        ModifiedRole,
        PendingDraftRole,
    };
    Q_ENUM(Role)

    explicit NotesModel(QObject *parent = nullptr);
    ~NotesModel() override;

    int                    rowCount(const QModelIndex &parent = {}) const override;
    QVariant               data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool    available() const;
    int     connectivityState() const { return m_connectivityState; }
    QString connectivityText() const { return m_connectivityText; }
    bool    loading() const;
    bool    loadingMore() const;
    bool    hasMore() const;
    QString query() const;
    int     visibleRows() const { return m_visibleRows; }
    void    setQuery(const QString &query);
    bool    searchInBody() const { return m_searchInBody; }
    bool    searchingBody() const { return m_searchingBody; }
    void    setSearchInBody(bool enabled);
    Q_INVOKABLE void setBodySearchActive(bool active);

    bool inSystemTray() const { return m_inSystemTray; }

    void setInSystemTray(bool value)
    {
        if (m_inSystemTray == value) {
            return;
        }

        m_inSystemTray = value;
        emit inSystemTrayChanged();
    }

    Q_SLOT void refresh();
    // Invoked by the application's D-Bus storageConnectivityChanged signal.
    Q_SLOT void      refreshConnectivity();
    Q_INVOKABLE void loadMore();
    Q_INVOKABLE void activate();
    Q_INVOKABLE void openNote(int row, QWindow *activationWindow = nullptr);
    Q_INVOKABLE void createNote(QWindow *activationWindow = nullptr);
    Q_INVOKABLE void showNoteManager(QWindow *activationWindow = nullptr);
    Q_INVOKABLE void showOptions(QWindow *activationWindow = nullptr);
    Q_INVOKABLE void showAbout(QWindow *activationWindow = nullptr);
    Q_INVOKABLE void quit();

signals:
    void countChanged();
    void availableChanged();
    void connectivityChanged();
    void loadingChanged();
    void loadingMoreChanged();
    void hasMoreChanged();
    void queryChanged();
    void searchInBodyChanged();
    void searchingBodyChanged();
    void visibleRowsChanged();
    void inSystemTrayChanged();

private slots:
    void bodySearchCompleted(const QString &searchId);
    void serviceRegistered();
    void serviceUnregistered();

private:
    struct Item {
        QString id;
        QString storageId;
        QString title;
        QString modified;
        bool    pendingDraft { false };
    };

    void setAvailable(bool available);
    void setConnectivity(int state, const QString &text);
    void setLoading(bool loading);
    void setLoadingMore(bool loadingMore);
    void setHasMore(bool hasMore);
    void setSearchingBody(bool searching);
    void restartQuery();
    void cancelBodySearch();
    bool wantsBodySearch() const;
    bool parseNotesResponse(const QString &response, QList<Item> *items, bool *hasMore,
                            QString *revision, int *visibleRows, bool *searchingBody) const;
    void reconcileFirstPage(const QList<Item> &items);
    void requestPage(int offset, bool append);
    void call(const QString &method);
    void callWithActivationToken(const QString &method, const QVariantList &arguments, QWindow *activationWindow);
    void createInterface();
    bool requestBackend();
    void callOrStart(const QString &method);
    void runPendingCall();

    QList<Item>          m_items;
    QDBusInterface      *m_interface         = nullptr;
    QDBusServiceWatcher *m_serviceWatcher    = nullptr;
    QTimer              *m_queryRefreshTimer = nullptr;
    QString              m_pendingCall;
    QString              m_query;
    QString              m_bodySearchId;
    bool                 m_searchInBody = false;
    bool                 m_searchingBody = false;
    bool                 m_bodySearchActive = true;
    QString              m_pageRevision;
    bool                 m_available          = false;
    bool                 m_loading            = false;
    bool                 m_loadingMore        = false;
    bool                 m_hasMore            = false;
    bool                 m_starting           = false;
    quint64              m_requestSerial      = 0;
    quint64              m_connectivitySerial = 0;
    int                  m_connectivityState  = 0;
    QString              m_connectivityText;
    int                  m_pageSize    = 50;
    int                  m_visibleRows = 15;

    bool m_inSystemTray = false;
};

class StickyNoteModel : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString presentationId READ presentationId WRITE setPresentationId NOTIFY presentationIdChanged)
    Q_PROPERTY(QString stickyId READ stickyId NOTIFY noteChanged)
    Q_PROPERTY(QString title READ title NOTIFY noteChanged)
    Q_PROPERTY(QString body READ body NOTIFY noteChanged)
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)

public:
    explicit StickyNoteModel(QObject *parent = nullptr);

    QString presentationId() const { return m_presentationId; }
    void    setPresentationId(const QString &presentationId);
    QString stickyId() const { return m_stickyId; }
    QString title() const { return m_title; }
    QString body() const { return m_body; }
    bool    available() const { return m_available; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void open();
    Q_INVOKABLE void unpin();

signals:
    void presentationIdChanged();
    void noteChanged();
    void availableChanged();

private slots:
    void serviceRegistered();
    void serviceUnregistered();

private:
    void createInterface();
    void clear();
    void setAvailable(bool available);
    bool requestBackend();

    QDBusInterface      *m_interface      = nullptr;
    QDBusServiceWatcher *m_serviceWatcher = nullptr;
    QString              m_presentationId;
    QString              m_stickyId;
    QString              m_title;
    QString              m_body;
    bool                 m_available         = false;
    bool                 m_starting          = false;
    bool                 m_openWhenAvailable = false;
    quint64              m_requestSerial     = 0;
};

#endif
