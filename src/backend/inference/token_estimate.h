#pragma once

#include <gloriosus/content.h>

namespace gloriosus::inference {

/** Shared per-message estimate including role and framing. */
quint64 estimated_message_tokens(const Message &message);

} // namespace gloriosus::inference
