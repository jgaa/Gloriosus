#pragma once

#include "modelfit.h"
#include "modelpackage.h"

#include <QCoroTask>
#include <QStringList>
#include <stop_token>
#include <functional>

namespace gloriosus {

/** @brief Backend-only input. Local paths are resolved by the package inventory,
 *  in layout order. An empty path list denotes a repository manifest.
 */
struct ModelFitPackage {
    ModelPackageLayout layout;
    std::optional<InstalledPackageId> installed;
    QStringList local_paths;
    std::function<QCoro::Task<QByteArray>(ModelPackageFile, qsizetype, std::stop_token)> read_prefix;
};

/** @brief Passive runtime compatibility and fit. The runtime adapter owns the
 *  format rules and consumes stable machine budgets supplied by the backend.
 *  Discovery must never load weights, consult residency or run inference.
 */
class ILocalModelRuntime {
public:
    virtual ~ILocalModelRuntime() = default;

    virtual QString key() const = 0;
    virtual std::vector<ModelDiscoveryPurpose> discoveryPurposes() const { return {}; }
    virtual QCoro::Task<ModelFitRuntime> info() const = 0;
    virtual QCoro::Task<ModelFitEstimate> estimateFit(ModelFitPackage package,
        ModelFitRequest request, std::stop_token cancellation) = 0;
};

} // namespace gloriosus
