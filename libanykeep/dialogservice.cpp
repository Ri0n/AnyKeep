#include "dialogservice.h"

#include <utility>

namespace AnyKeep {

DialogService::DialogService(QObject *parent) : QObject(parent) {}

quint64 DialogService::requestId() const { return active_ ? current_.id : 0; }
QString DialogService::title() const { return active_ ? current_.title : QString(); }
QString DialogService::message() const { return active_ ? current_.message : QString(); }
QString DialogService::acceptText() const { return active_ ? current_.acceptText : QString(); }
QString DialogService::rejectText() const { return active_ ? current_.rejectText : QString(); }
QString DialogService::alternativeText() const { return active_ ? current_.alternativeText : QString(); }
bool DialogService::destructive() const { return active_ && current_.destructive; }

quint64 DialogService::confirm(const QString &title, const QString &message, const QString &acceptText,
                               const QString &rejectText, bool destructive)
{
    Request request;
    request.title       = title;
    request.message     = message;
    request.acceptText  = acceptText.isEmpty() ? tr("OK") : acceptText;
    request.rejectText  = rejectText.isEmpty() ? tr("Cancel") : rejectText;
    request.destructive = destructive;
    return enqueue(std::move(request));
}

quint64 DialogService::inform(const QString &title, const QString &message, const QString &acceptText)
{
    Request request;
    request.title      = title;
    request.message    = message;
    request.acceptText = acceptText.isEmpty() ? tr("OK") : acceptText;
    return enqueue(std::move(request));
}

quint64 DialogService::choose(const QString &title, const QString &message, const QString &acceptText,
                               const QString &alternativeText, const QString &rejectText)
{
    Request request;
    request.title = title;
    request.message = message;
    request.acceptText = acceptText;
    request.alternativeText = alternativeText;
    request.rejectText = rejectText;
    return enqueue(std::move(request));
}

void DialogService::cancel(quint64 requestId)
{
    if (active_ && current_.id == requestId) {
        finish(0);
        return;
    }
    for (auto it = pending_.begin(); it != pending_.end(); ++it) {
        if (it->id == requestId) {
            pending_.erase(it);
            emit completed(requestId, false);
            emit choiceCompleted(requestId, 0);
            return;
        }
    }
}

void DialogService::accept() { finish(1); }
void DialogService::reject() { finish(0); }
void DialogService::chooseAlternative()
{
    if (active_ && !current_.alternativeText.isEmpty())
        finish(2);
}

quint64 DialogService::enqueue(Request request)
{
    request.id = nextId_++;
    if (!request.id)
        request.id = nextId_++;
    const auto id = request.id;
    pending_.enqueue(std::move(request));
    showNext();
    return id;
}

void DialogService::finish(int choice)
{
    if (!active_)
        return;
    const auto id = current_.id;
    current_      = {};
    active_       = false;
    emit activeChanged();
    emit completed(id, choice == 1);
    emit choiceCompleted(id, choice);
    showNext();
}

void DialogService::showNext()
{
    if (active_ || pending_.isEmpty())
        return;
    current_ = pending_.dequeue();
    active_  = true;
    emit activeChanged();
}

} // namespace AnyKeep
