#pragma once

#include <gloriosus/inference.h>
#include <stop_token>

namespace gloriosus::inference::openai {

/** @brief Validate and encode the supported native Chat Completions input. */
QJsonObject encode_chat(const InferenceRequest &request, qsizetype max_bytes, std::stop_token stop = {});

} // namespace gloriosus::inference::openai
