#pragma once

#include "modelfit.h"
#include "modelpackage.h"

#include <QCoroTask>
#include <stop_token>

namespace gloriosus {

/** @brief Passive runtime compatibility and fit. The runtime adapter owns the
 *  format rules and consumes stable machine budgets supplied by the backend.
 *  Discovery must never load weights, consult residency or run inference.
 */
class ILocalModelRuntime {
public:
    virtual ~ILocalModelRuntime() = default;

    virtual ModelFitRuntime info() const = 0;
    virtual QCoro::Task<ModelFitEstimate> estimateFit(ModelPackageLayout layout,
        ModelFitRequest request, std::stop_token cancellation) = 0;
};

} // namespace gloriosus
