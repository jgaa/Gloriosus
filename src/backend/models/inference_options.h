#pragma once

#include <gloriosus/model.h>

namespace gloriosus::catalog {

std::vector<ParameterDescriptor> composer_parameters(const ModelDescriptor &model);
QJsonValue parameter_value(const InferenceOptions &values, const ParameterDescriptor &parameter);
void set_parameter(InferenceOptions &options, const ParameterDescriptor &parameter, const QJsonValue &value);
void merge_options(InferenceOptions &current, const InferenceOptions &next);

} // namespace gloriosus::catalog
