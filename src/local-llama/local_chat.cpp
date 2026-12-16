#include "server-context.h"

#include "local_chat.h"
#include "llama_fit.h"
#include <gloriosus/logging.h>
#include "llama_load_parameters.h"
#include "llama_runtime.h"
#include <QCoroFuture>
#include <QCoroTimer>
#include <QScopeGuard>
#include <QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <QTimer>
#include <QHash>
#include <list>
#include <QFile>
#include <QFuture>
#include <QThreadPool>
#include <stdexcept>
#include <thread>

namespace gloriosus::local_llama {
namespace {

using namespace std::chrono_literals;
constexpr auto chunk_capacity = 8192;
std::timed_mutex load_memory;

struct Channel {
    std::mutex mutex;
    std::condition_variable_any wake;
    QByteArray chunk;
    std::atomic<bool> done = false;

    void send(std::string_view bytes, qsizetype &remaining, std::stop_token stop)
    {
        if (bytes.size() > static_cast<size_t>(remaining))
            throw std::runtime_error{"Embedded inference exceeded its response limit."};
        remaining -= static_cast<qsizetype>(bytes.size());
        while (!bytes.empty()) {
            std::unique_lock lock{mutex};
            if (!wake.wait(lock, stop, [&] { return chunk.isEmpty(); }) || stop.stop_requested())
                return;
            const auto length = std::min<size_t>(bytes.size(), chunk_capacity);
            chunk = QByteArray(bytes.data(), static_cast<qsizetype>(length));
            bytes.remove_prefix(length);
        }
    }
};

} // namespace

class LoadedModel {
public:
    LoadedModel(const LocalModelConfig &config, const LoadOptions &options, std::stop_token stop)
        : params_{parameters(config, options)}, routes_{params_, server_}
    {
        if (stop.stop_requested())
            throw std::runtime_error{"Embedded model loading was cancelled."};
        params_.load_progress_callback = [](float, void *token) {
            return !static_cast<const std::stop_token *>(token)->stop_requested();
        };
        params_.load_progress_callback_user_data = &stop;
        // A persisted registration may predate discovery checks or point to a replaced file.
        std::unique_lock load_lock(load_memory, std::defer_lock);
        while (!load_lock.try_lock_for(20ms))
            if (stop.stop_requested())
                throw std::runtime_error{"Embedded model loading was cancelled."};
        preflight_model_load(config, options, stop);
        if (stop.stop_requested())
            throw std::runtime_error{"Embedded model loading was cancelled."};
        if (!server_.load_model(params_) || stop.stop_requested())
            throw std::runtime_error{"Could not load the embedded GGUF model."};
        params_.load_progress_callback = nullptr;
        params_.load_progress_callback_user_data = nullptr;
        routes_.update_meta(server_);
        loop_ = std::thread([this] { server_.start_loop(); });
    }

    ~LoadedModel()
    {
        server_.terminate();
        loop_.join();
    }

    void generate(Channel &sink, const QByteArray &body, qsizetype limit, std::stop_token stop);

    void clear_slots()
    {
        for (int id = 0; id < params_.n_parallel; ++id) {
            auto reader = server_.get_response_reader();
            server_task task(SERVER_TASK_TYPE_SLOT_ERASE);
            task.id = reader.get_new_id();
            task.slot_action.id_slot = id;
            reader.post_task(std::move(task));
            const auto response = reader.next([] { return false; });
            if (!response || response->is_error())
                throw std::runtime_error{"Could not clear the embedded inference slot."};
        }
    }

private:
    static common_params parameters(const LocalModelConfig &config, const LoadOptions &options)
    {
        initialize_runtime();
        auto params = load_parameters(options);
        if (config.files.isEmpty())
            throw std::invalid_argument{"The embedded model has no registered files."};
        // Check every persisted reference before asking the loader to open or mmap it.
        for (const auto &path : config.files) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly))
                throw std::runtime_error{"A registered GGUF model file is inaccessible."};
        }
        params.model.path = config.files.front().toUtf8().toStdString();
        for (qsizetype i = 1; i < config.files.size(); ++i)
            params.model.shards.push_back(config.files[i].toUtf8().toStdString());
        if (config.projector)
            params.mmproj.path = config.projector->toUtf8().toStdString();
        params.model_alias = {config.id.model.toStdString()};
        const auto threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
        params.cpuparams.n_threads = options.threads.value_or(threads);
        params.cpuparams_batch.n_threads = params.cpuparams.n_threads;
        params.cache_prompt = false;
        params.cache_ram_mib = 0;
        params.slot_prompt_similarity = 0;
        return params;
    }

    common_params params_;
    server_context server_;
    server_routes routes_;
    std::thread loop_;
};

void LoadedModel::generate(Channel &sink, const QByteArray &body, qsizetype limit, std::stop_token stop)
{
    if (stop.stop_requested())
        return;
    const std::function<bool()> should_stop = [&] { return stop.stop_requested(); };
    const server_http_req request{.path = "/v1/chat/completions", .body = body.toStdString(), .should_stop = should_stop};
    auto reply = routes_.post_chat_completions(request);
    const auto complete = qScopeGuard([&] { reply->on_complete(); });
    if (stop.stop_requested())
        return;
    if (reply->status != 200)
        throw std::runtime_error{"The embedded model rejected the inference request."};
    if (!reply->is_stream()) {
        sink.send(reply->data, limit, stop);
        return;
    }
    bool more;
    do {
        std::string chunk;
        more = reply->next(chunk);
        sink.send(chunk, limit, stop);
    } while (more && !stop.stop_requested());
}

struct ResidentModel {
    LocalModelConfig config;
    ResidencyGroup group;
    LoadOptions options;
    QFuture<std::shared_ptr<LoadedModel>> loading;
    std::shared_ptr<LoadedModel> loaded;
    std::stop_source load_stop;
    std::stop_token shutdown;
    QFuture<bool> clearing;
    QFuture<void> unloading;
    QThreadPool *workers = nullptr;
    int pins = 0;
    int waiters = 0;
    bool retiring = false;
    bool failed = false;
    std::chrono::steady_clock::time_point idle_since = std::chrono::steady_clock::now();
};

ChatLease::ChatLease(std::shared_ptr<ResidentModel> model, ExecutionId execution)
    : model_{std::move(model)}, execution_{execution}
{
    ++model_->pins;
}

ChatLease::~ChatLease()
{
    if (--model_->pins != 0)
        return;
    model_->idle_since = std::chrono::steady_clock::now();
    model_->clearing = QtConcurrent::run(model_->workers, [loaded = model_->loaded] {
        try {
            loaded->clear_slots();
            return true;
        } catch (...) {
            return false;
        }
    });
}

QCoro::Task<void> ChatLease::run(QByteArray body, qsizetype reply_limit, ExecutionContext context,
                                 const ChatChunk &consume)
{
    if (used_ || execution_ != context.id)
        throw std::invalid_argument{"The embedded model lease is not valid for this invocation."};
    used_ = true;
    Channel channel;
    std::stop_source stop;
    const auto cancel = [&] { stop.request_stop(); };
    const std::stop_callback cancellation{context.cancellation, cancel};
    const std::stop_callback shutdown{model_->shutdown, cancel};
    auto future = QtConcurrent::run(model_->workers, [&](QPromise<void> &result) {
        const auto finish = qScopeGuard([&] { channel.done = true; });
        try {
            model_->loaded->generate(channel, body, reply_limit, stop.get_token());
        } catch (...) {
            result.setException(std::make_exception_ptr(std::runtime_error{"Embedded llama could not complete generation."}));
        }
    });
    std::exception_ptr failure;
    try {
        while (!stop.stop_requested()) {
            if (context.deadline && std::chrono::steady_clock::now() >= *context.deadline) {
                cancel();
                throw std::runtime_error{"Embedded inference exceeded its deadline."};
            }
            const auto done = channel.done.load();
            QByteArray chunk;
            {
                std::lock_guard lock{channel.mutex};
                chunk.swap(channel.chunk);
            }
            if (!chunk.isEmpty()) {
                channel.wake.notify_one();
                co_await consume(std::move(chunk));
            } else if (done) {
                break;
            } else {
                co_await QCoro::sleepFor(5ms);
            }
        }
    } catch (...) {
        failure = std::current_exception();
    }
    if (failure)
        cancel();
    try {
        co_await future;
    } catch (...) {
        if (!failure)
            failure = std::current_exception();
    }
    if (failure)
        std::rethrow_exception(failure);
    if (context.cancellation.stop_requested() || model_->shutdown.stop_requested())
        throw std::runtime_error{"Embedded inference was interrupted."};
}

struct ResidencyManager::State {
    struct Waiter {
        ModelId model;
        ResidencyGroupId group;
    };

    State()
    {
        workers.setMaxThreadCount(16);
        QObject::connect(&maintenance, &QTimer::timeout, &maintenance, [this] { reap(); });
        maintenance.start(250);
    }

    ~State()
    {
        maintenance.stop();
        for (auto &model : models)
            model->load_stop.request_stop();
        workers.waitForDone();
    }

    void retire(ResidentModel &model)
    {
        model.retiring = true;
        model.loading = {};
        model.clearing = {};
        model.unloading = QtConcurrent::run(&workers, [loaded = std::move(model.loaded)]() mutable {
            loaded.reset();
        });
    }

    void reap()
    {
        const auto now = std::chrono::steady_clock::now();
        for (auto &model : models) {
            if (model->loading.isValid() && model->loading.isFinished() && !model->waiters) {
                model->loaded = model->loading.result();
                model->failed = !model->loaded;
                model->loading = {};
            }
            if (model->retiring || model->loading.isValid() || model->pins || model->waiters ||
                (model->clearing.isValid() && !model->clearing.isFinished()))
                continue;
            const auto timeout = model->group.idle_timeout;
            if (model->failed || (timeout && now - model->idle_since >= *timeout))
                retire(*model);
        }
        for (const auto &policy : policies) {
            int occupied = 0;
            int retiring = 0;
            ResidentModel *victim = nullptr;
            for (const auto &model : models) {
                if (model->group.id != policy.id)
                    continue;
                ++occupied;
                if (model->retiring) {
                    ++retiring;
                } else if (!model->loading.isValid() && !model->pins && !model->waiters &&
                    (!model->clearing.isValid() || model->clearing.isFinished()) &&
                    (!victim || model->idle_since < victim->idle_since)) {
                    victim = model.get();
                }
            }
            if (victim && occupied - retiring > policy.max_loaded_models)
                retire(*victim);
        }
        models.remove_if([](const auto &model) { return model->retiring && model->unloading.isFinished(); });
    }

    QThreadPool workers;
    QTimer maintenance;
    std::list<std::shared_ptr<ResidentModel>> models;
    std::list<Waiter> queue;
    QHash<QUuid, ResidencyGroup> policies;
    std::stop_source shutdown;
    bool closed = false;
};

ResidencyManager::ResidencyManager() : state_{std::make_unique<State>()} {}
ResidencyManager::~ResidencyManager() = default;

QCoro::Task<std::unique_ptr<ChatLease>> ResidencyManager::acquire(LocalModelConfig config, ResidencyGroup group,
    LoadOptions options, ExecutionContext context)
{
    if (state_->closed || state_->queue.size() >= 128)
        throw std::runtime_error{"The embedded inference queue is full."};
    auto waiter = state_->queue.insert(state_->queue.end(), {config.id, group.id});
    std::shared_ptr<ResidentModel> joined;
    const auto release = qScopeGuard([&] {
        state_->queue.erase(waiter);
        if (joined && --joined->waiters == 0 && joined->loading.isValid() && !joined->loading.isFinished()) {
            const bool another_waiter = std::ranges::any_of(state_->queue, [&](const auto &pending) {
                return pending.model == config.id && pending.group == group.id;
            });
            if (!another_waiter)
                joined->load_stop.request_stop();
        }
    });
    for (;;) {
        if (state_->closed || context.cancellation.stop_requested() ||
            (context.deadline && std::chrono::steady_clock::now() >= *context.deadline))
            throw std::runtime_error{"Embedded model acquisition was interrupted."};

        state_->reap();
        if (const auto policy = state_->policies.constFind(group.id.value); policy != state_->policies.cend())
            group = *policy;
        const auto earlier = std::find_if(state_->queue.begin(), waiter, [&](const auto &prior) {
            return prior.group == group.id && prior.model != config.id;
        });
        if (earlier != waiter && !joined) {
            co_await QCoro::sleepFor(10ms);
            continue;
        }

        auto it = std::ranges::find_if(state_->models, [&](const auto &entry) { return entry->config.id == config.id; });
        if (it != state_->models.end()) {
            auto &entry = **it;
            if (entry.retiring) {
                co_await QCoro::sleepFor(10ms);
                continue;
            }
            const bool match = entry.group.id == group.id && entry.options == options &&
                entry.config.files == config.files && entry.config.projector == config.projector;
            if (entry.loading.isValid() && entry.loading.isFinished()) {
                entry.loaded = entry.loading.result();
                entry.failed = !entry.loaded;
                entry.loading = {};
            }
            if (!match || (entry.failed && !joined)) {
                if (!entry.pins && !entry.waiters && !entry.loading.isValid() &&
                    (!entry.clearing.isValid() || entry.clearing.isFinished()))
                    state_->retire(entry);
            } else {
                if (!joined) {
                    joined = *it;
                    ++entry.waiters;
                }
                if (entry.failed)
                    throw std::runtime_error{"Could not load the embedded GGUF model."};
                if (entry.loaded && (!entry.clearing.isValid() || entry.clearing.isFinished())) {
                    if (entry.clearing.isValid() && !entry.clearing.result()) {
                        entry.failed = true;
                        throw std::runtime_error{"Could not reset the embedded inference slots."};
                    }
                    entry.clearing = {};
                    entry.group = group;
                    const auto occupied = std::ranges::count_if(state_->models, [&group](const auto &model) {
                        return model->group.id == group.id;
                    });
                    if (occupied <= group.max_loaded_models && entry.pins < options.slot_count.value_or(1) + 2)
                        co_return std::make_unique<ChatLease>(*it, context.id);
                }
            }
        } else {
            int occupied = 0;
            ResidentModel *victim = nullptr;
            for (const auto &entry : state_->models) {
                if (entry->group.id != group.id)
                    continue;
                ++occupied;
                if (!entry->retiring && !entry->pins && !entry->waiters && !entry->loading.isValid() &&
                    (!entry->clearing.isValid() || entry->clearing.isFinished()) &&
                    (!victim || entry->idle_since < victim->idle_since))
                    victim = entry.get();
            }
            if (occupied < group.max_loaded_models) {
                joined = std::make_shared<ResidentModel>();
                joined->config = config;
                joined->group = group;
                joined->options = options;
                joined->workers = &state_->workers;
                joined->shutdown = state_->shutdown.get_token();
                joined->waiters = 1;
                joined->loading = QtConcurrent::run(&state_->workers,
                    [config, options, stop = joined->load_stop.get_token()]() -> std::shared_ptr<LoadedModel> {
                        try {
                            return std::make_shared<LoadedModel>(config, options, stop);
                        } catch (const std::exception &) {
                            LFLOG_DEBUG << "Embedded inference load worker ended before publishing a resident model";
                            return {};
                        }
                    });
                state_->models.push_back(joined);
            } else if (victim) {
                state_->retire(*victim);
            }
        }
        co_await QCoro::sleepFor(10ms);
    }
}

QCoro::Task<bool> ResidencyManager::unload(const ModelId &id)
{
    state_->reap();
    const auto it = std::ranges::find_if(state_->models, [&](const auto &entry) { return entry->config.id == id; });
    if (it == state_->models.end())
        co_return true;
    const auto entry = *it;
    if (entry->pins || entry->waiters || (entry->loading.isValid() && !entry->loading.isFinished()))
        co_return false;
    while (entry->clearing.isValid() && !entry->clearing.isFinished()) {
        co_await QCoro::sleepFor(10ms);
        if (entry->pins || entry->waiters)
            co_return false;
    }
    if (!entry->retiring)
        state_->retire(*entry);
    co_await entry->unloading;
    state_->reap();
    co_return true;
}

void ResidencyManager::updateGroup(const ResidencyGroup &group)
{
    state_->policies.insert(group.id.value, group);
    for (auto &model : state_->models) {
        if (model->group.id == group.id)
            model->group = group;
    }
    state_->reap();
}

QCoro::Task<void> ResidencyManager::shutdown()
{
    state_->closed = true;
    state_->shutdown.request_stop();
    for (const auto &model : state_->models)
        model->load_stop.request_stop();
    while (!state_->queue.empty() || !state_->models.empty()) {
        state_->reap();
        for (const auto &model : state_->models) {
            if (!model->retiring && !model->pins && !model->waiters && !model->loading.isValid() &&
                (!model->clearing.isValid() || model->clearing.isFinished()))
                state_->retire(*model);
        }
        if (!state_->models.empty() || !state_->queue.empty())
            co_await QCoro::sleepFor(10ms);
    }
    state_->maintenance.stop();
}

QString ResidencyManager::state(const ModelId &id) const
{
    const auto it = std::ranges::find_if(state_->models, [&](const auto &entry) { return entry->config.id == id; });
    if (it == state_->models.end()) {
        const auto queued = std::ranges::any_of(state_->queue, [&](const auto &waiter) { return waiter.model == id; });
        return queued ? QStringLiteral("queued") : QStringLiteral("unloaded");
    }
    const auto &entry = **it;
    if (entry.retiring)
        return QStringLiteral("unloading");
    if (entry.failed)
        return QStringLiteral("failed");
    if (entry.loading.isValid())
        return QStringLiteral("loading");
    return entry.pins ? QStringLiteral("active") : QStringLiteral("ready");
}

} // namespace gloriosus::local_llama
