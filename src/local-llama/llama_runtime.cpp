#include "llama_runtime.h"

#include "llama.h"
#include "log.h"

namespace gloriosus::local_llama {
namespace {

class Runtime {
public:
    Runtime() { llama_backend_init(); }
    ~Runtime() { llama_backend_free(); }
};

} // namespace

void initialize_logging()
{
    static const bool configured = [] {
        common_log_set_verbosity_thold(-1);
        llama_log_set([](ggml_log_level, const char *, void *) {}, nullptr);
        return true;
    }();
    (void)configured;
}

void initialize_runtime()
{
    initialize_logging();
    static const Runtime runtime;
}

} // namespace gloriosus::local_llama
