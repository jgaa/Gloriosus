#pragma once

#include <gloriosus/executioncontext.h>
#include "local_profile.h"

#include <QCoroTask>
#include <QByteArray>

#include <functional>
#include <memory>

namespace gloriosus::local_llama {

using ChatChunk = std::function<QCoro::Task<void>(QByteArray)>;

class LoadedModel;
struct ResidentModel;

class ChatLease {
public:
    ChatLease(std::shared_ptr<ResidentModel> model, ExecutionId execution);
    ~ChatLease();
    ChatLease(const ChatLease &) = delete;
    ChatLease &operator=(const ChatLease &) = delete;

    QCoro::Task<void> run(QByteArray body, qsizetype reply_limit, ExecutionContext context,
                          const ChatChunk &consume);

private:
    std::shared_ptr<ResidentModel> model_;
    ExecutionId execution_;
    bool used_ = false;
};

// All admission operations run on the backend's owning event thread.
class ResidencyManager {
public:
    ResidencyManager();
    ~ResidencyManager();

    QCoro::Task<std::unique_ptr<ChatLease>> acquire(LocalModelConfig model, ResidencyGroup group,
        LoadOptions options, ExecutionContext context);
    QCoro::Task<bool> unload(const ModelId &id);
    void updateGroup(const ResidencyGroup &group);
    QCoro::Task<void> shutdown();
    QString state(const ModelId &id) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace gloriosus::local_llama
