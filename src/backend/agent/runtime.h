#pragma once

#include <gloriosus/executioncontext.h>

#include <gloriosus/itoolservice.h>

#include <functional>

namespace gloriosus::agent {

using Infer = std::function<QCoro::Task<InferenceResult>(InferenceId, InferenceRequest)>;
using Checkpoint = std::function<QCoro::Task<void>()>;
using RejectedCall = std::function<void(const ToolInvocation &, ToolResult::Status, const QString &, const ExecutionContext &)>;

constexpr unsigned inference_steps = 4;
constexpr unsigned max_tool_calls = 8;

/** Run one snapshotted user turn. The owner supplies the inference event sink and owns the task. */
QCoro::Task<InferenceResult> run(IToolService &tools, ExecutionContext context, InferenceRequest request, std::vector<AdvertisedTool> catalog, std::vector<ToolRound> &completed, const Infer &infer,
    Checkpoint checkpoint = {}, RejectedCall rejected_call = {});

/** Append a complete exchange. Readable reasoning stays scoped to an active execution. */
void appendRound(std::vector<Message> &messages, const ToolRound &round, bool active);

} // namespace gloriosus::agent
