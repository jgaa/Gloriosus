#pragma once

#include <gloriosus/provider.h>
#include <QCoroTask>
#include <stop_token>
#include <chrono>

namespace gloriosus::inference::openai {

QUrl model_list_url(const ProviderConfig &provider);
QCoro::Task<std::vector<ModelDescriptor>> discover_openai(ProviderConfig provider, QString secret,
                                                          std::stop_token cancellation,
    std::optional<std::chrono::steady_clock::time_point> deadline = {});

/** Load the exact router model for an explicitly requested inference feature. */
QCoro::Task<void> load_for_inference(ProviderConfig provider, QString secret, ModelId model,
    std::stop_token cancellation);

} // namespace gloriosus::inference::openai
