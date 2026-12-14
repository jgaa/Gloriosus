#pragma once

#include <gloriosus/itoolprovider.h>

#include <functional>
#include <memory>

namespace gloriosus::tools {

/** Returns an unavailable provider if the packaged worker cannot establish isolation. */
QCoro::Task<bool> verifyLuauWorker(QString absolute_worker_path);
std::shared_ptr<IToolProvider> restrictedLuau(QString absolute_worker_path, bool verified,
                                             std::function<bool()> enabled = {});

} // namespace gloriosus::tools
