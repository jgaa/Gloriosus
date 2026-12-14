#pragma once

#include "controlled_http.h"

#include <QJsonArray>
#include <QVariantMap>
#include <span>

namespace gloriosus::tools {

struct SearchType {
    const char *key;
    const char *name;
    const char *description;
    ContentRetention retention;
    bool metered = false;
};

struct SearchSource {
    QString id;
    const SearchType *type = nullptr;
    QString name;
    QString endpoint;
    QString account;
    QString upstream;
    QString gateway;
    QString edition;
    QByteArray credential;
    bool enabled = false;
    bool metered = false;
    bool local = false;

    bool configured() const;
    bool available() const { return enabled && configured(); }
};

class SearchSources {
public:
    SearchSources(const QString &settings_path, const QString &credentials_path);

    static std::span<const SearchType> types();
    QList<SearchSource> sources() const;
    SearchSource get(const QString &id) const;
    QString defaultId() const;
    QStringList fallbackIds() const;
    void setSelection(const QString &id, const QStringList &fallback);
    QString save(const QString &id, const QVariantMap &form, QByteArray credential, bool clear);
    void setEnabled(const QString &id, bool enabled);
    void remove(const QString &id);
    QString revision() const;
    QString plainHttpHost() const;
    void setPlainHttpHost(const QString &host);
    QJsonObject discovery(bool permit_metered) const;

private:
    mutable QSettings settings_;
    mutable QSettings credentials_;
};

struct SearchRequest {
    QUrl url;
    HttpOptions http;
    HttpPurpose purpose = HttpPurpose::ScopedService;
};

SearchRequest searchRequest(const SearchSource &source, const QString &query, int limit);
QJsonObject searchContent(const SearchSource &source, const HttpResponse &response, int limit, QString *hidden_evidence = nullptr);

} // namespace gloriosus::tools
