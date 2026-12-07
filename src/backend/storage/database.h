#pragma once

#include <QCoroTask>
#include <QString>

namespace gloriosus::storage {

/** @brief Initialize or upgrade the profile database on a worker.
 *  Returns false on failure. The SQLite connection is closed before the task completes.
 */
[[nodiscard]] QCoro::Task<bool> initialize_database(QString database_path);

} // namespace gloriosus::storage
