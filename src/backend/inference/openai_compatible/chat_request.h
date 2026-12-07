#pragma once

#include <gloriosus/inference.h>

namespace gloriosus::inference::openai {

/** @brief Validate and encode the supported native Chat Completions input. */
QJsonObject encode_chat(const InferenceRequest &request, qsizetype max_bytes);

} // namespace gloriosus::inference::openai
