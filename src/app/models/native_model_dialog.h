#pragma once

#include <QCoroTask>
#include <QStringList>
#include <stop_token>

namespace gloriosus {

// Returns the portal's original local references. An empty list means cancellation.
QCoro::Task<QStringList> select_model_files(bool directory, std::stop_token stop);

} // namespace gloriosus
