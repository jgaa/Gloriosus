#pragma once

#include "modelpackage.h"

namespace gloriosus {

enum class ModelSearchSort { Relevance, Released, Created, Updated, Trending, Downloads, Likes };

enum class ModelSearchFilter { Operation, Modality, Feature, Architecture, Alignment, Downloads, Format };

enum class ModelFilterMatch { Any, Require, Exclude };

struct ModelCapabilityFilter {
    Operation operation = Operation::Generate;
    std::optional<Modality> input;
    std::optional<Modality> output;
    std::optional<OperationDescriptor::Feature> feature;
    ModelFilterMatch match = ModelFilterMatch::Require;
};

struct ModelSearchQuery {
    QString text;
    QString format;
    ModelSearchSort sort = ModelSearchSort::Relevance;
    std::optional<ModelArchitecture> architecture;
    ModelFilterMatch uncensored = ModelFilterMatch::Any;
    ModelFilterMatch abliterated = ModelFilterMatch::Any;
    std::vector<ModelCapabilityFilter> capabilities;
    std::optional<quint64> minimum_downloads;
    QString cursor; ///< Opaque and scoped to the adapter and original query.
};

struct ModelRepositoryInfo {
    ModelRepositoryId id;
    QString name;
    std::vector<ModelSearchSort> sort_orders;
    std::vector<ModelSearchFilter> remote_filters;
};

struct RepositoryModelPage {
    enum class Coverage { RepositoryQuery, RetrievedResults };
    std::vector<RepositoryModel> models;
    QString next_cursor; ///< Empty when the search is exhausted or stopped at its limit.
    Coverage coverage = Coverage::RepositoryQuery;
};

} // namespace gloriosus
