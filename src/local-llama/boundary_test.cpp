#include "server-context.h"

#include "llama_runtime.h"
#include <whisper.h>
#include <nlohmann/json.hpp>

#include "sse_parser.h"

#include <barrier>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <semaphore>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {

using namespace std::literals;
using Json = nlohmann::ordered_json;
using gloriosus::inference::http::SseParser;

void require(bool condition, std::string_view message)
{
    if (!condition)
        throw std::runtime_error(std::string(message));
}

void quiet_whisper(ggml_log_level, const char *, void *) {}

common_params model_params(const char *path, const std::string &alias)
{
    common_params params;
    params.model.path = path;
    params.model_alias = {alias};
    params.cpuparams.n_threads = 2;
    params.cpuparams_batch.n_threads = 2;
    params.n_gpu_layers = 0;
    params.n_ctx = 512;
    params.n_batch = 32;
    params.n_ubatch = 32;
    params.n_parallel = 1;
    params.fit_params = false;
    params.cache_prompt = false;
    params.cache_ram_mib = 0;
    return params;
}

class Model {
public:
    Model(const char *path, const std::string &alias)
        : params_{model_params(path, alias)}, routes_{params_, context_}
    {
        gloriosus::local_llama::initialize_runtime();
        require(context_.load_model(params_), "Could not load the llama.cpp fixture");
        routes_.update_meta(context_);
        worker_ = std::thread([this] { context_.start_loop(); });
    }

    ~Model()
    {
        context_.terminate();
        worker_.join();
    }

    server_http_res_ptr chat(const server_http_req &request)
    {
        return routes_.post_chat_completions(request);
    }

private:
    common_params params_;
    server_context context_;
    server_routes routes_;
    std::thread worker_;
};

class Chat {
public:
    Chat(Model &model, bool stream, std::string prompt, int budget = 32)
        : Chat(model, Json{{"messages", {{{"role", "user"}, {"content", std::move(prompt)}}}},
                           {"stream", stream}, {"max_tokens", budget}, {"temperature", 0},
                           {"ignore_eos", true}, {"cache_prompt", false}}.dump())
    {}

    Chat(Model &model, std::string body)
        : request_{.path = "/v1/chat/completions", .body = std::move(body), .should_stop = should_stop_},
          response_{model.chat(request_)}
    {}

    ~Chat() { response_->on_complete(); }

    Chat(const Chat &) = delete;
    Chat &operator=(const Chat &) = delete;

    server_http_res &response() const { return *response_; }
    void cancel() { cancelled_ = true; }

private:
    bool cancelled_ = false;
    std::function<bool()> should_stop_ = [this] { return cancelled_; };
    server_http_req request_;
    server_http_res_ptr response_;
};

std::string plain(Model &model, std::string_view alias, const std::string &prompt)
{
    Chat chat{model, false, prompt};
    const auto &response = chat.response();
    require(response.status == 200 && !response.is_stream(), "Expected an ordinary JSON response");
    const auto body = Json::parse(response.data);
    require(body.at("model") == alias, "JSON response came from a different context");
    const auto &choice = body.at("choices").at(0);
    require(choice.at("finish_reason") == "length", "JSON response lost its finish reason");
    require(body.at("usage").at("completion_tokens") == 32, "JSON response lost its usage");
    auto content = choice.at("message").at("content").get<std::string>();
    require(!content.empty(), "JSON response contained no generated text");
    return content;
}

class Stream {
public:
    explicit Stream(Chat &chat) : response_{chat.response()}
    {
        require(response_.status == 200 && response_.is_stream() && response_.content_type == "text/event-stream",
                "Expected an SSE response");
    }

    bool next(std::string_view alias)
    {
        std::string chunk;
        const bool more = response_.next(chunk);
        const auto batch = parser_.feed(QByteArrayView(chunk.data(), static_cast<qsizetype>(chunk.size())));
        require(!batch.failed, "Upstream fixture stream exceeded SSE parser limits");
        for (const auto &event : batch.events) {
            require(!done_, "Received a frame after [DONE]");
            if (event.data == "[DONE]") {
                require(!more, "Expected [DONE] in the final chunk");
                done_ = true;
                continue;
            }
            const auto body = Json::parse(event.data.cbegin(), event.data.cend());
            require(body.at("model") == alias, "Stream received a different context's data");
            for (const auto &choice : body.at("choices")) {
                const auto &delta = choice.at("delta");
                if (const auto text = delta.find("content"); text != delta.end() && text->is_string())
                    content_ += text->get<std::string>();
                if (!choice.at("finish_reason").is_null())
                    finished_ = true;
            }
        }
        return more;
    }

    std::string read_to_end(std::string_view alias)
    {
        while (next(alias)) {}
        require(parser_.finish() && done_ && finished_ && !content_.empty(), "Incomplete stream");
        return content_;
    }

private:
    server_http_res &response_;
    SseParser parser_;
    std::string content_;
    bool done_ = false;
    bool finished_ = false;
};

using Whisper = std::unique_ptr<whisper_context, decltype(&whisper_free)>;

Whisper load_whisper(const char *path)
{
    auto params = whisper_context_default_params();
    params.use_gpu = false;
    Whisper context{whisper_init_from_file_with_params(path, params), whisper_free};
    require(context != nullptr, "Could not load the Whisper fixture");
    return context;
}

struct EncoderGate {
    std::binary_semaphore entered{0};
    std::binary_semaphore proceed{0};
    bool resumed = false;
};

void transcribe(whisper_context *context, EncoderGate *gate = nullptr)
{
    auto params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.language = "en";
    params.n_threads = 2;
    params.max_tokens = 1;
    params.audio_ctx = 128;
    params.print_progress = false;
    params.print_realtime = false;
    params.print_timestamps = false;
    if (gate) {
        params.encoder_begin_callback_user_data = gate;
        params.encoder_begin_callback = [](whisper_context *, whisper_state *, void *data) {
            auto &gate = *static_cast<EncoderGate *>(data);
            if (gate.resumed)
                return true;
            gate.entered.release();
            gate.resumed = gate.proceed.try_acquire_for(5s);
            return gate.resumed;
        };
    }
    std::vector<float> silence(2 * WHISPER_SAMPLE_RATE);
    require(whisper_full(context, params, silence.data(), static_cast<int>(silence.size())) == 0,
            "Whisper inference failed with llama.cpp active");
    require(!gate || gate->resumed, "Whisper encoder did not overlap the llama.cpp streams");
}

constexpr auto prompt_a = "Tell a story about a dragon.";
constexpr auto prompt_b = "Tell a story about a cat.";

void exercise_routes(const char *path, whisper_context *whisper)
{
    auto a = std::make_unique<Model>(path, "boundary-a");
    Model b{path, "boundary-b"};
    const auto expected_a = plain(*a, "boundary-a", prompt_a);
    const auto expected_b = plain(b, "boundary-b", prompt_b);
    require(expected_a != expected_b, "Fixture prompts did not produce distinguishable responses");

    EncoderGate encoder;
    auto transcription = std::async(std::launch::async, transcribe, whisper, &encoder);
    require(encoder.entered.try_acquire_for(5s), "Whisper never entered its encoder");
    {
        std::barrier start{2};
        Chat chat_a{*a, true, prompt_a};
        Chat chat_b{b, true, prompt_b};
        auto first = std::async(std::launch::async, [&] {
            start.arrive_and_wait();
            return Stream{chat_a}.read_to_end("boundary-a");
        });
        encoder.proceed.release();
        start.arrive_and_wait();
        require(Stream{chat_b}.read_to_end("boundary-b") == expected_b, "Concurrent stream B changed its output");
        require(first.get() == expected_a, "Concurrent stream A changed its output");
    }

    {
        Chat chat{*a, true, prompt_a, 384};
        Stream stream{chat};
        require(stream.next("boundary-a"), "No stream to cancel");
        chat.cancel();
        std::string last;
        require(!chat.response().next(last) && last.empty(), "Cancelled stream continued delivering chunks");
    }
    require(plain(*a, "boundary-a", prompt_a) == expected_a, "Cancelled request left the slot unusable");
    {
        std::string oversized_prompt;
        for (int i = 0; i < 768; ++i)
            oversized_prompt += " apple";
        Chat invalid{*a, false, std::move(oversized_prompt)};
        require(invalid.response().status >= 400 && !invalid.response().is_stream() &&
                    Json::parse(invalid.response().data).contains("error"),
                "Route did not propagate a generation error");
    }
    {
        bool threw = false;
        try {
            Chat invalid{*a, "{"s};
        } catch (const common_json_error &) {
            threw = true;
        }
        require(threw, "Invalid JSON did not propagate to the in-memory caller");
    }
    {
        Chat survivor{b, true, prompt_b};
        Stream stream{survivor};
        require(stream.next("boundary-b"), "No stream to keep alive during unload");
        a.reset();
        require(stream.read_to_end("boundary-b") == expected_b, "Unloading A disrupted stream B");
    }
    {
        Model reloaded{path, "boundary-a"};
        require(plain(reloaded, "boundary-a", prompt_a) == expected_a, "Reload changed the model output");
    }
    transcription.get();
    transcribe(whisper);
}

void exercise_coexistence(const char *llama_path, const char *whisper_path, bool whisper_first, bool whisper_exits_first)
{
    std::unique_ptr<Model> initial;
    Whisper whisper{nullptr, whisper_free};
    if (whisper_first) {
        whisper = load_whisper(whisper_path);
        transcribe(whisper.get());
        initial = std::make_unique<Model>(llama_path, "boundary-initial");
    } else {
        initial = std::make_unique<Model>(llama_path, "boundary-initial");
        whisper = load_whisper(whisper_path);
    }
    exercise_routes(llama_path, whisper.get());
    if (whisper_exits_first) {
        whisper.reset();
        plain(*initial, "boundary-initial", prompt_a);
    } else {
        initial.reset();
        transcribe(whisper.get());
    }
}

void check_log_isolation(const char *llama_path, const char *whisper_path)
{
    ggml_log_callback shared_logger = nullptr;
    void *shared_log_data = nullptr;
    llama_log_get(&shared_logger, &shared_log_data);
    Model model{llama_path, "boundary-log"};
    Chat live{model, true, prompt_a};
    whisper_log_set(quiet_whisper, nullptr);
    auto whisper = load_whisper(whisper_path);
    Stream{live}.read_to_end("boundary-log");
    ggml_log_callback observed_logger = nullptr;
    void *observed_log_data = nullptr;
    llama_log_get(&observed_logger, &observed_log_data);
    require(observed_logger == shared_logger && observed_log_data == shared_log_data,
            "Whisper changed the shared GGML log callback");
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 4 || std::string_view{argv[2]}.empty()) {
        std::cout << "Set GLORIOSUS_LLAMA_TEST_GGUF to run the in-memory route probe.\n";
        return 77;
    }
    try {
        const std::string_view mode = argv[1];
        require(std::filesystem::is_regular_file(argv[2]), "The configured GGUF fixture is missing");
        require(std::filesystem::is_regular_file(argv[3]), "The repository Whisper fixture is missing");
        gloriosus::local_llama::initialize_logging();
        if (mode == "log-isolation") {
            check_log_isolation(argv[2], argv[3]);
        } else {
            require(mode == "whisper-first" || mode == "llama-first", "Unknown probe mode");
            whisper_log_set(quiet_whisper, nullptr);
            for (const bool whisper_exits_first : {false, true})
                exercise_coexistence(argv[2], argv[3], mode == "whisper-first", whisper_exits_first);
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
