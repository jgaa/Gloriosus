#pragma once

#include <gloriosus/provider.h>
#include <QCoroTask>
#include <stop_token>

namespace gloriosus::inference::openai {

QUrl model_list_url(const ProviderConfig &provider);
QCoro::Task<std::vector<ModelDescriptor>> discover_openai(ProviderConfig provider, QString secret,
                                                          std::stop_token cancellation);

} // namespace gloriosus::inference::openai
