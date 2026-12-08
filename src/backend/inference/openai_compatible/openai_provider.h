#pragma once

#include <gloriosus/imodelprovider.h>

#include <functional>

namespace gloriosus::inference::openai {

struct Dispatch {
    std::vector<QUrl> external_endpoints;
    qsizetype max_request_bytes;
    qsizetype max_response_bytes;
    std::chrono::milliseconds inactivity;
    std::function<void(const QByteArray &)> before_post;
};

class Provider final : public IModelProvider {
public:
    Provider(ProviderConfig config, QString secret, std::optional<Dispatch> dispatch = {});
    QCoro::Task<std::optional<std::vector<ModelDescriptor>>> discover(ExecutionContext context) override;
    QCoro::Task<InferenceResult> infer(InferenceRequest request, IInferenceEventSink &events,
                                       ExecutionContext context) override;

private:
    ProviderConfig config_;
    QString secret_;
    std::optional<Dispatch> dispatch_;
};

} // namespace gloriosus::inference::openai
