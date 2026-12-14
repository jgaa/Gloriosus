#include "approvalmodel.h"

#include <gloriosus/logging.h>

#include <QJsonDocument>
#include <QTimer>

namespace gloriosus {

ApprovalModel::ApprovalModel(IApprovalService &approvals, IEventSource &events)
    : approvals_{approvals}
{
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        if (std::holds_alternative<BackendEvent::ApprovalsChanged>(event.payload))
            refreshSoon();
    });
    refreshSoon();
}

void ApprovalModel::refreshSoon()
{
    if (stopped_ || std::exchange(refresh_queued_, true))
        return;
    if (refresh_task_ && !refresh_task_->isReady())
        return;
    QTimer::singleShot(0, this, [this] {
        refresh_queued_ = false;
        if (!stopped_)
            refresh_task_ = refresh();
    });
}

QCoro::Task<void> ApprovalModel::refresh()
{
    try {
        QVariantList rows;
        QSet<QString> chats;
        for (const auto &approval : co_await approvals_.pending()) {
            if (!approval.conversation)
                continue;
            const auto chat = approval.conversation->value.toString(QUuid::WithoutBraces);
            chats.insert(chat);
            QStringList effects;
            const std::pair<ToolEffect, QString> labels[]{
                {ToolEffect::ReadMemory, tr("Read memory")}, {ToolEffect::WriteMemory, tr("Write memory")},
                {ToolEffect::ReadFilesystem, tr("Read files")}, {ToolEffect::WriteFilesystem, tr("Write files")},
                {ToolEffect::NetworkAccess, tr("Send data over the network")}, {ToolEffect::ExecuteCode, tr("Run code")},
                {ToolEffect::ExternalMutation, tr("Change an external system")}, {ToolEffect::FinancialCost, tr("May incur costs")},
                {ToolEffect::PersistentAction, tr("Persistent action")}, {ToolEffect::RestrictedComputation, tr("Restricted computation")},
                {ToolEffect::Unknown, tr("Unknown effect")}
            };
            for (const auto &[effect, label] : labels)
                if (approval.effects & static_cast<quint32>(effect))
                    effects.append(label);
            rows.append(QVariantMap{
                {"inbound", approval.content_review.has_value()},
                {"restricted", approval.content_review.has_value() ||
                    !contentMayPersist(approval.input_retention, StoragePolicy::Persistent)},
                {"source", approval.content_review ? approval.content_review->source : QString{}},
                {"findings", approval.content_review ? approval.content_review->findings : QString{}},
                {"id", approval.id.toString(QUuid::WithoutBraces)}, {"chat", chat},
                {"sequence", approval.sequence},
                {"tool", approval.tool.name_space + u'/' + approval.tool.name},
                {"destination", approval.destination}, {"effects", effects.join(u'\n')},
                {"route", approval.route_description}, {"specificOnly", !approval.route_binding.isEmpty()},
                {"arguments", approval.arguments.isEmpty() ? QString{} : QString::fromUtf8(QJsonDocument(approval.arguments).toJson(QJsonDocument::Indented)).trimmed()},
                {"payload", approval.payload_disclosure}, {"canRemember", approval.can_remember},
                {"canAlways", approval.can_remember && approval.persistent_chat}
            });
        }
        visited_.intersect(chats);
        if (rows != requests_) {
            requests_ = std::move(rows);
            emit requestsChanged();
        }
    } catch (const std::exception &) {
        setError(tr("Could not load pending approvals."));
    }
    if (std::exchange(refresh_queued_, false)) {
        // Queue the refresh after the current coroutine has returned to its owner.
        QTimer::singleShot(0, this, [this] { refreshSoon(); });
    }
}

void ApprovalModel::presented(int sequence) const
{
    LFLOG_DEBUG << "Approval #" << sequence << " displayed in the chat dialog";
}

QString ApprovalModel::nextChat()
{
    if (requests_.isEmpty())
        return {};
    for (const auto &row : requests_) {
        const auto chat = row.toMap().value("chat").toString();
        if (!visited_.contains(chat)) {
            visited_.insert(chat);
            return chat;
        }
    }
    const auto chat = requests_.first().toMap().value("chat").toString();
    visited_ = {chat};
    return chat;
}

void ApprovalModel::resolve(const QString &id, int decision, int scope)
{
    if (!stopped_ && !busy_)
        command_ = run(approvals_.resolve(QUuid{id}, static_cast<ApprovalDecision>(decision),
                                          static_cast<ApprovalScope>(scope)), false);
}

void ApprovalModel::resolveContent(const QString &id, int decision)
{
    if (!stopped_ && !busy_)
        command_ = run(approvals_.resolveContent(QUuid{id}, static_cast<ContentDecision>(decision)), false);
}

void ApprovalModel::resetGrants()
{
    if (!stopped_ && !busy_)
        command_ = run(approvals_.resetGrants(), true);
}

QCoro::Task<void> ApprovalModel::run(QCoro::Task<void> command, bool reset)
{
    busy_ = true;
    emit busyChanged();
    setError({});
    try {
        co_await command;
        if (reset)
            emit grantsReset();
    } catch (const std::exception &) {
        setError(reset ? tr("Could not reset granted tool permissions.") : tr("Could not record this approval decision."));
    }
    busy_ = false;
    emit busyChanged();
    refreshSoon();
}

void ApprovalModel::setError(QString error)
{
    if (error_ == error)
        return;
    error_ = std::move(error);
    emit errorChanged();
}

QCoro::Task<void> ApprovalModel::shutdown()
{
    stopped_ = true;
    if (command_)
        co_await *command_;
    if (refresh_task_)
        co_await *refresh_task_;
}

} // namespace gloriosus
