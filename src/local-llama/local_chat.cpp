#include "server-context.h"

#include "local_chat.h"
#include "llama_runtime.h"
#include <QCoroFuture>
#include <QCoroTimer>
#include <QScopeGuard>
#include <QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <thread>

namespace gloriosus::local_llama {
namespace {

using namespace std::chrono_literals;
constexpr auto chunk_capacity = 8192;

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

void generate(Channel &sink, const QString &path, const QString &model, const QByteArray &body,
              qsizetype limit, std::stop_token stop)
{
    if (stop.stop_requested())
        return;
    initialize_runtime();
    common_params params;
    params.model.path = path.toUtf8().toStdString();
    params.model_alias = {model.toStdString()};
    // The CLI normally resolves its thread defaults before constructing the context.
    const auto threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
    params.cpuparams.n_threads = threads;
    params.cpuparams_batch.n_threads = threads;
    params.n_parallel = 1;
    params.cache_prompt = false;
    params.cache_ram_mib = 0;
    params.load_progress_callback = [](float, void *token) {
        return !static_cast<const std::stop_token *>(token)->stop_requested();
    };
    params.load_progress_callback_user_data = &stop;
    server_context server;
    server_routes routes{params, server};
    if (!server.load_model(params) || stop.stop_requested())
        throw std::runtime_error{"Could not load the embedded GGUF model."};
    routes.update_meta(server);
    std::thread loop{[&server] { server.start_loop(); }};
    const auto join = qScopeGuard([&] {
        server.terminate();
        loop.join();
    });
    const std::function<bool()> should_stop = [&] { return stop.stop_requested(); };
    const server_http_req request{.path = "/v1/chat/completions", .body = body.toStdString(), .should_stop = should_stop};
    auto reply = routes.post_chat_completions(request);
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

} // namespace

QCoro::Task<void> run_chat(QString path, QString model, QByteArray body, qsizetype reply_limit,
                          ExecutionContext context, const ChatChunk &consume)
{
    // Bound the provisional execution path while residency scheduling is pending.
    static std::binary_semaphore admission{1};
    while (!admission.try_acquire()) {
        if (context.cancellation.stop_requested())
            throw std::runtime_error{"Embedded inference was interrupted."};
        co_await QCoro::sleepFor(10ms);
    }
    const auto release = qScopeGuard([] { admission.release(); });
    Channel channel;
    std::stop_source stop;
    const auto cancel = [&] { stop.request_stop(); };
    const std::stop_callback cancellation{context.cancellation, cancel};
    auto future = QtConcurrent::run([&](QPromise<void> &result) {
        const auto finish = qScopeGuard([&] { channel.done = true; });
        try {
            generate(channel, path, model, body, reply_limit, stop.get_token());
        } catch (...) {
            result.setException(std::make_exception_ptr(std::runtime_error{"Embedded llama could not complete generation."}));
        }
    });
    std::exception_ptr failure;
    try {
        while (!stop.stop_requested()) {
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
    if (context.cancellation.stop_requested())
        throw std::runtime_error{"Embedded inference was interrupted."};
}

} // namespace gloriosus::local_llama
