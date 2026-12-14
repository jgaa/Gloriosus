#pragma once

namespace gloriosus::local_llama {

// Install the shared logger without initializing any inference backends.
void initialize_logging();

// Call before the first llama.cpp context. The shared runtime outlives
// every context and worker, and its log callback is never changed after setup.
void initialize_runtime();

} // namespace gloriosus::local_llama
