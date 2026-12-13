#pragma once

#include <gloriosus/executioncontext.h>
#include <QCoroTask>
#include <QByteArray>
#include <functional>

namespace gloriosus::local_llama {

using ChatChunk = std::function<QCoro::Task<void>(QByteArray)>;

// The caller supplies an authorized and bounded Chat Completions document.
QCoro::Task<void> run_chat(QString path, QString model, QByteArray body, qsizetype reply_limit,
                          ExecutionContext context, const ChatChunk &consume);

} // namespace gloriosus::local_llama
