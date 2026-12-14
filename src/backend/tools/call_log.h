#pragma once

#include <gloriosus/iapprovalservice.h>
#include <gloriosus/logging.h>

#include <functional>

namespace gloriosus::tools {

/** Remove recognized credentials from untrusted text, URLs and structured tool data. */
QJsonValue redactSecrets(const QJsonValue &value);

/** Sensitive, opt-in diagnostics to the configured viewer and file. */
struct CallLog {
    logfault::Handler *viewer = nullptr;
    logfault::Handler *file = nullptr;
    std::function<bool()> enabled;
    std::function<bool()> private_file;

    void call(ExecutionId execution, const ToolInvocation &invocation, const ToolResult &result,
              ContentRetention input_retention, bool persistent) const;
    void approval(const ToolApproval &request, const QString &event, const QString &scope = {}) const;
    void dispatch(ExecutionId execution, const ToolInvocation &invocation, const ToolId &tool,
                  quint32 effects, const QString &reason, ContentRetention input_retention, bool persistent) const;

private:
    bool toViewer() const;
    bool toFile(bool persistent) const;
    void write(const QString &label, QJsonObject entry, bool persistent) const;
};

} // namespace gloriosus::tools
