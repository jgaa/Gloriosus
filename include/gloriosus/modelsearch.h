#pragma once

#include "modelpackage.h"

#include <utility>

namespace gloriosus {

enum class ModelSearchSort { Relevance, Released, Created, Updated, Trending, Downloads, Likes };

enum class ModelSearchFilter { Operation, Modality, Feature, Architecture, Alignment, Downloads, Format, Name };

enum class ModelFilterMatch { Any, Require, Exclude };

struct ModelCapabilityFilter {
    Operation operation = Operation::Generate;
    std::optional<Modality> input;
    std::optional<Modality> output;
    std::optional<OperationDescriptor::Feature> feature;
    ModelFilterMatch match = ModelFilterMatch::Require;
    bool input_alone = false; ///< The specified input suffices without any other input.
    bool any_operation = false; ///< Match this row against any single operation.
    bool operator==(const ModelCapabilityFilter &) const = default;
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
    QString purpose; ///< Runtime integration purpose key.
    QStringList discovery_formats; ///< Backend-supplied scope.
    bool operator==(const ModelSearchQuery &) const = default;
};

struct ModelRepositoryInfo {
    ModelRepositoryId id;
    QString name;
    std::vector<ModelSearchSort> sort_orders;
    std::vector<ModelSearchFilter> remote_filters;
    std::vector<ModelSearchFilter> local_filters;
    QStringList formats; ///< Formats supported by the search filter.
    std::vector<ModelSearchSort> retrieved_result_sorts;
    std::vector<std::pair<ModelSearchSort, QString>> sort_labels; ///< Optional provider-specific meanings.
    QString web_host; ///< Approved HTTPS host for canonical model pages, or empty.
};

struct RepositoryModelPage {
    enum class Coverage { RepositoryQuery, RetrievedResults };
    std::vector<RepositoryModel> models;
    QString next_cursor; ///< Empty when the search is exhausted or stopped at its limit.
    Coverage coverage = Coverage::RepositoryQuery;
};

} // namespace gloriosus
