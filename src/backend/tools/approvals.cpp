#include "approvals.h"

#include "../storage/database_task.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/logging.h>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopedValueRollback>
#include <QCoroTimer>

#include <algorithm>

namespace gloriosus::tools {
namespace {

using namespace std::chrono_literals;
using namespace storage;

constexpr auto epoch_sql = "SELECT CAST(value AS INTEGER) FROM config WHERE key='tool_grant_epoch'";

QString digest(const QString &salt, const ToolApproval &approval, const QJsonObject &schema,
               ApprovalDecision decision, ApprovalScope scope)
{
    QJsonArray fields{"tool-grant-v1", salt, approval.tool.name_space, approval.tool.name, approval.revision, schema,
        qint64(approval.effects), int(decision), int(scope)};
    if (decision == ApprovalDecision::Chat)
        fields.append(approval.conversation->value.toString(QUuid::WithoutBraces));
    if (!approval.route_binding.isEmpty()) {
        // Routed web calls can only use exact grants. Give any tool-wide lookup
        // a distinct digest which cannot be issued by resolve().
        fields.append(approval.route_binding);
    }
    if (scope == ApprovalScope::Specific) {
        fields.append(approval.destination);
        const auto request = approval.payload_disclosure.isEmpty()
            ? QJsonValue(approval.arguments) : QJsonValue(approval.payload_disclosure);
        fields.append(request);
    }
    const auto json = QJsonDocument(fields).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex());
}

bool found_epoch(Database &db, qint64 epoch)
{
    auto row = db.prepare(epoch_sql);
    return row.next() && row.integer64(0) == epoch;
}

} // namespace

std::chrono::steady_clock::time_point Approvals::expiry(const ExecutionContext &context) const
{
    const auto configured = timeout_ ? timeout_() : default_timeout;
    const auto timeout = configured >= 1s && configured <= max_timeout ? configured : default_timeout;
    const auto expires = std::chrono::steady_clock::now() + timeout;
    return std::min(context.deadline.value_or(expires), expires);
}

bool Approvals::Request::active() const
{
    return !context.cancellation.stop_requested() && std::chrono::steady_clock::now() < expires;
}

QCoro::Task<Approvals::Authorization> Approvals::request(ToolApproval approval, QJsonObject schema,
                                                         ExecutionContext context)
{
    if (pending_.size() >= 32 || context.id != approval.execution || approval.content_review || resetting_) {
        LFLOG_TRACE << "Outbound approval could not be queued, queue full=" << (pending_.size() >= 32)
                    << ", reset active=" << resetting_;
        log_.approval(approval, QStringLiteral("Request unavailable"));
        co_return Authorization{};
    }
    approval.id = QUuid::createUuid();
    approval.can_remember = !approval.one_shot_only && approval.input_retention == ContentRetention::PersistentAllowed && approval.conversation.has_value() && (!approval.persistent_chat || !path_.isEmpty());
    Request request{std::move(approval), context, expiry(context), QTimer{}, {}};
    if (!request.active())
        co_return Authorization{};

    const auto generation = generation_;
    const auto &info = request.approval;
    qint64 epoch = -1;
    QString salt = session_salt_;
    if (info.can_remember) {
        if (info.persistent_chat) {
            struct StoredGrants { qint64 epoch; QString salt; bool matches; };
            auto state = co_await database_task(path_, "check tool grants", Access::Read, [info, schema](Database &db) {
                auto key = db.prepare("SELECT value FROM config WHERE key='tool_grant_salt'");
                if (!key.next())
                    throw std::runtime_error{"The tool grant store is unavailable."};
                const auto salt = key.text(0);
                auto row = db.prepare(R"sql(
                    SELECT value, EXISTS(SELECT 1 FROM tool_grants WHERE digest IN (?, ?, ?, ?))
                    FROM config WHERE key='tool_grant_epoch'
                )sql", digest(salt, info, schema, ApprovalDecision::Chat, ApprovalScope::Specific),
                       digest(salt, info, schema, ApprovalDecision::Chat, ApprovalScope::Tool),
                       digest(salt, info, schema, ApprovalDecision::Always, ApprovalScope::Specific),
                       digest(salt, info, schema, ApprovalDecision::Always, ApprovalScope::Tool));
                if (!row.next())
                    throw std::runtime_error{"The tool grant store is unavailable."};
                return StoredGrants{row.integer64(0), salt, row.integer(1) != 0};
            });
            epoch = state.epoch;
            salt = std::move(state.salt);
            if (state.matches && request.active() && generation == generation_ && !resetting_) {
                LFLOG_DEBUG << "Outbound approval matched a saved permission";
                log_.approval(info, QStringLiteral("Reused saved permission"));
                co_return Authorization{ApprovalDecision::Always, generation, epoch, {}, {}, true};
            }
        } else {
            const auto grants = private_grants_.constFind(info.conversation->value);
            const auto specific = digest(salt, info, schema, ApprovalDecision::Chat, ApprovalScope::Specific);
            const auto tool = digest(salt, info, schema, ApprovalDecision::Chat, ApprovalScope::Tool);
            if (grants != private_grants_.cend() && (grants->contains(specific) || grants->contains(tool))) {
                LFLOG_DEBUG << "Outbound approval matched an in-memory chat permission";
                log_.approval(info, QStringLiteral("Reused in-memory chat permission"));
                co_return Authorization{ApprovalDecision::Chat, generation, -1, {}, info.conversation, true};
            }
        }
    }

    if (!request.active() || generation != generation_ || resetting_ || pending_.size() >= 32)
        co_return Authorization{};
    co_await awaitDecision(request);
    if (!request.active() || !request.decision)
        co_return Authorization{};

    const auto [decision, scope] = *request.decision;
    if (decision == ApprovalDecision::Once)
        co_return Authorization{decision, generation_};
    const auto selected_generation = request.decision_generation;
    if (decision == ApprovalDecision::Deny || selected_generation != generation_ || resetting_)
        co_return Authorization{};
    if (info.persistent_chat && selected_generation != generation) {
        epoch = co_await database_task(path_, "check tool grant reset", Access::Read, [](Database &db) {
            auto row = db.prepare(epoch_sql);
            if (!row.next())
                throw std::runtime_error{"The tool grant store is unavailable."};
            return row.integer64(0);
        });
    }
    if (!request.active() || selected_generation != generation_ || resetting_)
        co_return Authorization{};
    co_return Authorization{decision, selected_generation, epoch, digest(salt, info, schema, decision, scope),
        decision == ApprovalDecision::Chat ? info.conversation : std::nullopt};
}

QCoro::Task<void> Approvals::awaitDecision(Request &request)
{
    request.approval.sequence = ++sequence_;
    request.wake.setSingleShot(true);
    request.wake.setTimerType(Qt::PreciseTimer);
    const std::stop_callback stop{request.context.cancellation, [&timer = request.wake] {
        QMetaObject::invokeMethod(&timer, [&timer] { timer.start(0ms); }, Qt::QueuedConnection);
    }};
    pending_.emplace(request.approval.id, &request);
    const auto remaining = std::max(0ms,
        std::chrono::ceil<std::chrono::milliseconds>(request.expires - std::chrono::steady_clock::now()));
    request.wake.start(remaining);
    LFLOG_DEBUG << "Approval #" << request.approval.sequence << " queued, kind="
                << (request.approval.content_review ? "inbound content" : "outbound tool")
                << ", deadline ms=" << remaining.count() << ", remembered permission available="
                << request.approval.can_remember;
    log_.approval(request.approval, QStringLiteral("Queued"));
    emit events_.eventReceived({BackendEvent::ApprovalsChanged{request.context.id}});
    co_await qCoro(request.wake).waitForTimeout();

    pending_.erase(request.approval.id);
    if (request.context.cancellation.stop_requested()) {
        LFLOG_DEBUG << "Approval #" << request.approval.sequence << " cancelled";
        log_.approval(request.approval, QStringLiteral("Cancelled"));
    } else if (!request.active()) {
        LFLOG_WARN << "Approval #" << request.approval.sequence << " timed out";
        log_.approval(request.approval, QStringLiteral("Timed out"));
    } else if (request.content_decision) {
        constexpr const char *actions[]{"abort execution", "fail tool", "remove sections", "allow exact content"};
        const auto *action = actions[int(*request.content_decision)];
        LFLOG_DEBUG << "Approval #" << request.approval.sequence << " resolved, action=" << action;
        log_.approval(request.approval, QString::fromLatin1(action));
    } else if (request.decision) {
        constexpr const char *actions[]{"deny", "allow once", "allow in chat", "allow in profile"};
        const auto [decision, scope] = *request.decision;
        const auto *action = actions[int(decision)];
        LFLOG_DEBUG << "Approval #" << request.approval.sequence << " resolved, action=" << action;
        log_.approval(request.approval, QString::fromLatin1(action),
            decision == ApprovalDecision::Chat || decision == ApprovalDecision::Always
                ? (scope == ApprovalScope::Specific ? QStringLiteral("specific request") : QStringLiteral("tool"))
                : QString());
    }
    emit events_.eventReceived({BackendEvent::ApprovalsChanged{request.context.id}});
}

QCoro::Task<ContentDecision> Approvals::requestContent(ToolApproval approval, ExecutionContext context)
{
    if (pending_.size() >= 32 || context.id != approval.execution || !approval.content_review ||
        approval.content_review->digest.size() != 32 || !approval.conversation || resetting_) {
        log_.approval(approval, QStringLiteral("Content review unavailable"));
        co_return ContentDecision::FailTool;
    }
    approval.id = QUuid::createUuid();
    approval.can_remember = false;
    Request request{std::move(approval), context, expiry(context), QTimer{}, {}};
    if (!request.active())
        co_return ContentDecision::FailTool;
    co_await awaitDecision(request);
    co_return request.active() ? request.content_decision.value_or(ContentDecision::FailTool)
                               : ContentDecision::FailTool;
}

QCoro::Task<void> Approvals::resolveContent(QUuid id, ContentDecision decision)
{
    const auto it = pending_.find(id);
    if (it == pending_.end() || !it->second->approval.content_review || !it->second->active() ||
        it->second->content_decision || decision < ContentDecision::AbortExecution ||
        decision > ContentDecision::AllowExact)
        co_return;
    it->second->content_decision = decision;
    it->second->wake.start(0ms);
}

bool Approvals::current(const Authorization &authorization) const
{
    return authorization.decision != ApprovalDecision::Deny &&
        (authorization.decision == ApprovalDecision::Once ||
         (!resetting_ && authorization.generation == generation_));
}

QCoro::Task<bool> Approvals::finalize(const Authorization &authorization)
{
    if (!current(authorization))
        co_return false;
    if (authorization.decision == ApprovalDecision::Once)
        co_return true;
    if (authorization.database_epoch < 0 && authorization.conversation) {
        if (!authorization.existing) {
            auto &grants = private_grants_[authorization.conversation->value];
            if (grants.size() >= 256 && !grants.contains(authorization.digest))
                co_return false;
            grants.insert(authorization.digest);
        }
        co_return true;
    }
    const auto stored = co_await database_task(path_, "authorize tool grant",
        authorization.existing ? Access::Read : Access::Write, [authorization](Database &db) {
            if (!found_epoch(db, authorization.database_epoch))
                return false;
            if (!authorization.existing) {
                const auto chat = authorization.conversation
                    ? std::optional{authorization.conversation->value.toString(QUuid::WithoutBraces)} : std::nullopt;
                db.write("INSERT OR IGNORE INTO tool_grants(digest, conversation_id) VALUES (?, ?)",
                         authorization.digest, chat);
            }
            return true;
        });
    co_return stored && current(authorization);
}

void Approvals::forgetConversation(ConversationId id)
{
    private_grants_.remove(id.value);
}

QCoro::Task<std::vector<ToolApproval>> Approvals::pending(ExecutionId execution)
{
    std::vector<ToolApproval> result;
    for (const auto &[id, request] : pending_)
        if ((execution.isValid() ? request->approval.execution == execution : request->approval.conversation.has_value()) &&
            !request->decision && !request->content_decision && request->active())
            result.push_back(request->approval);
    std::ranges::sort(result, std::greater{}, &ToolApproval::sequence);
    co_return result;
}

QCoro::Task<void> Approvals::resolve(QUuid id, ApprovalDecision decision, ApprovalScope scope)
{
    const auto it = pending_.find(id);
    if (it == pending_.end() || it->second->approval.content_review || it->second->decision || !it->second->active())
        co_return;
    const auto &approval = it->second->approval;
    if ((decision != ApprovalDecision::Deny && decision != ApprovalDecision::Once &&
         decision != ApprovalDecision::Chat && decision != ApprovalDecision::Always) ||
        (scope != ApprovalScope::Specific && scope != ApprovalScope::Tool) ||
        (scope == ApprovalScope::Tool && !approval.route_binding.isEmpty() &&
         (decision == ApprovalDecision::Chat || decision == ApprovalDecision::Always)) ||
        (decision == ApprovalDecision::Chat && !approval.can_remember) ||
        (decision == ApprovalDecision::Always && (!approval.can_remember || !approval.persistent_chat)))
        throw std::invalid_argument{"This approval choice is not available."};
    it->second->decision = {decision, scope};
    it->second->decision_generation = generation_;
    it->second->wake.start(0ms);
}

QCoro::Task<void> Approvals::resetGrants()
{
    if (resetting_)
        co_return;
    QScopedValueRollback resetting{resetting_, true};
    ++generation_;
    private_grants_.clear();
    if (!path_.isEmpty()) {
        co_await database_task(path_, "reset tool grants", Access::Write, [](Database &db) {
            db.write("UPDATE config SET value=value+1 WHERE key='tool_grant_epoch'");
            db.write("DELETE FROM tool_grants");
        });
    }
}

} // namespace gloriosus::tools
