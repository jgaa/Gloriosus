#pragma once

#include <gloriosus/inference.h>
#include <QCoroTask>

#include <QMap>
#include <deque>

#include "../execution/execution_registry.h"

namespace gloriosus::inference {

struct Attempt {
    InferenceId id;
    ExecutionId execution;
    ModelId model;
    execution::Purpose purpose;
    std::optional<ConversationId> conversation;
    qint64 started_at;
    Outcome outcome = Outcome::Failed;
    InferenceStatistics statistics{};
};

/** @brief Merge normalized cumulative fields, leaving absent measurements unchanged. */
void merge_statistics(InferenceStatistics &current, const InferenceStatistics &update);
bool valid_cost(const InferenceCost &cost);

struct CostCoverage {
    quint64 invocations = 0;
    quint64 reported = 0;
    QMap<QString, QString> totals; ///< Exact decimal totals by reported currency.
};

/** @brief Backend-local accounting. The instance is scoped to the open profile. */
class Accounting {
public:
    explicit Accounting(QString database_path);
    QCoro::Task<void> record(Attempt attempt, StoragePolicy storage);

    const std::deque<Attempt> &recentVolatile() const { return volatile_; }
    QCoro::Task<CostCoverage> persistentCostCoverage() const;

private:
    QString database_path_;
    std::deque<Attempt> volatile_;
};

} // namespace gloriosus::inference
