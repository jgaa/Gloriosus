#pragma once

#include "../inference/session_log.h"

#include <gloriosus/tools.h>

namespace gloriosus::tools {

/** Log one terminal record to the explicitly opted-in private trace file. */
void traceCall(const inference::SessionLog &log, ExecutionId execution, InferenceId inference,
               const ToolCallContent &call, ToolResult::Status status, const QString &detail,
               const std::optional<ToolId> &tool = {});

} // namespace gloriosus::tools
