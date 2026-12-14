#pragma once

#include <gloriosus/itoolprovider.h>

#include "controlled_http.h"

#include <functional>
#include <memory>

namespace gloriosus::execution { class Registry; }

namespace gloriosus::tools {

class Approvals;
class SearchSources;
std::shared_ptr<IToolProvider> searchWeb(SearchSources &sources, ProxySettings &proxies,
    Approvals &approvals, execution::Registry &executions, std::function<bool()> fetch_enabled,
    QString database_path);

} // namespace gloriosus::tools
