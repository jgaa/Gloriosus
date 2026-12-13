#pragma once

#include "../http/sse_parser.h"

#include <gloriosus/iinferenceeventsink.h>

#include <QSet>

#include <map>

namespace gloriosus::inference::openai {

class ChatResponse {
public:
    ChatResponse(const InferenceRequest &request, IInferenceEventSink &sink, std::stop_token cancellation);
    QCoro::Task<void> consume(QByteArray payload);
    QCoro::Task<InferenceResult> finish();

private:
    struct Text {
        std::optional<quint64> part;
        QString value;
    };
    struct Call {
        quint64 part;
        QString id;
        QString name;
        QString arguments;
    };

    QCoro::Task<void> json(QByteArrayView payload);
    QCoro::Task<void> choice(QJsonObject value);
    QCoro::Task<void> tool(QJsonObject value, int position);
    QCoro::Task<void> publish(quint64 part, InferenceEvent::Payload payload);

    QString model_;
    QSet<QString> tools_;
    bool streaming_;
    IInferenceEventSink &sink_;
    std::stop_token cancellation_;

    http::SseParser parser_;
    QByteArray json_;
    bool terminal_ = false;
    Text reasoning_;
    Text answer_;
    std::map<int, Call> calls_;
    quint64 next_part_ = 0;
    InferenceResult result_;
};

} // namespace gloriosus::inference::openai
