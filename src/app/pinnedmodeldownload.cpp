#include "pinnedmodeldownload.h"
#include <gloriosus/ieventsource.h>

#include <exception>
#include <utility>

namespace gloriosus {
namespace {

using State = ModelDownloadStatus::State;

bool active(State state)
{
    return state == State::Queued || state == State::Downloading ||
        state == State::Verifying || state == State::Installing;
}

} // namespace

PinnedModelDownload::PinnedModelDownload(IModelHub *hub, IEventSource *events) : hub_{hub}
{
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (!task_ || task_->isReady())
            task_.emplace(refresh());
    });
    if (events) {
        connect(events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
            if (std::holds_alternative<BackendEvent::ModelDownloadChanged>(event.payload))
                invalidate();
        });
    }
}

PinnedModelDownload::~PinnedModelDownload()
{
    if (task_ && !task_->isReady())
        QCoro::waitFor(shutdown());
}

void PinnedModelDownload::watch(ModelPackageId package)
{
    if (package_ == package)
        return;
    package_ = std::move(package);
    status_.reset();
    error_.clear();
    invalidate();
}

bool PinnedModelDownload::active() const
{
    return enqueue_pending_ || starting_ || (status_ && gloriosus::active(status_->state));
}

void PinnedModelDownload::start()
{
    if (!hub_ || closing_ || active() || !package_.model.repository.isValid())
        return;
    starting_ = enqueue_pending_ = true;
    error_.clear();
    invalidate();
    emit changed();
}

void PinnedModelDownload::cancel()
{
    if (active() && !closing_) {
        cancel_pending_ = true;
        invalidate();
    }
}

void PinnedModelDownload::invalidate()
{
    if (hub_ && !closing_) {
        pending_ = true;
        timer_.start();
    }
}

QCoro::Task<void> PinnedModelDownload::refresh()
{
    while (!closing_ && std::exchange(pending_, false)) {
        const auto package = package_;
        auto follow = status_ ? status_->id : ModelDownloadId{};
        try {
            if (std::exchange(enqueue_pending_, false))
                follow = co_await hub_->enqueueDownload(package);
            if (closing_)
                co_return;
            if (std::exchange(cancel_pending_, false) && follow.isValid())
                co_await hub_->cancelDownload(follow);
            const auto snapshots = co_await hub_->downloads();
            if (closing_)
                co_return;
            if (package_ != package)
                continue;
            const ModelDownloadStatus *selected = nullptr;
            for (const auto &status : snapshots) {
                if (status.package != package)
                    continue;
                if (status.id == follow && (gloriosus::active(status.state) ||
                        !selected || !gloriosus::active(selected->state))) {
                    selected = &status;
                    break;
                }
                if (!selected || (gloriosus::active(status.state) && !gloriosus::active(selected->state)) ||
                    (status.runtime_model && !gloriosus::active(selected->state) && !selected->runtime_model))
                    selected = &status;
            }
            if (selected) {
                status_ = *selected;
                error_ = selected->error.isEmpty() ? selected->binding_error : selected->error;
            } else {
                status_.reset();
            }
        } catch (const std::exception &) {
            if (closing_)
                co_return;
            error_ = tr("Could not access the profile’s model downloads.");
        }
        starting_ = false;
        emit changed();
    }
}

QCoro::Task<void> PinnedModelDownload::shutdown()
{
    closing_ = true;
    timer_.stop();
    if (task_)
        co_await *task_;
}

} // namespace gloriosus
