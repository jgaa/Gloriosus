#include "service.h"

#include "../models/catalog_values.h"
#include "../prompts/expansion.h"
#include "../storage/database_task.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QException>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QtConcurrentRun>

#include <algorithm>
#include <map>

static void load_personality_resources()
{
    Q_INIT_RESOURCE(assistant_personalities);
}

namespace gloriosus::assistant {
namespace {

using storage::Access;
using storage::Database;
using storage::Statement;
using storage::database_task;

constexpr auto max_file = 512 * 1024;
constexpr auto max_instructions = 16384;

QString tr(const char *text)
{
    return QCoreApplication::translate("AssistantService", text);
}

[[noreturn]] void reject(const QString &message)
{
    throw std::invalid_argument{message.toStdString()};
}

template<class Tag>
QString key(Id<Tag> id) { return id.value.toString(QUuid::WithoutBraces); }

template<class ID>
ID read_id(const QString &value)
{
    const ID id{QUuid{value}};
    if (!id.isValid() || key(id) != value)
        reject(tr("Invalid definition identifier."));
    return id;
}

const std::vector<Personality> &packaged()
{
    static const auto values = [] {
        load_personality_resources();
        QFile file{QStringLiteral(":/assistants/personalities.json")};
        if (!file.open(QIODevice::ReadOnly))
            reject(tr("Could not load packaged personalities."));
        const auto entries = QJsonDocument::fromJson(file.readAll()).array();
        const std::pair<const char *, const char *> metadata[]{
            {QT_TRANSLATE_NOOP("AssistantService", "Neutral"), QT_TRANSLATE_NOOP("AssistantService", "No additional instructions")},
            {QT_TRANSLATE_NOOP("AssistantService", "Technical"), QT_TRANSLATE_NOOP("AssistantService", "Precise and concise")},
            {QT_TRANSLATE_NOOP("AssistantService", "Friendly"), QT_TRANSLATE_NOOP("AssistantService", "Approachable communication")},
            {QT_TRANSLATE_NOOP("AssistantService", "Skeptic"), QT_TRANSLATE_NOOP("AssistantService", "Evidence-led questioning")},
            {QT_TRANSLATE_NOOP("AssistantService", "Teacher"), QT_TRANSLATE_NOOP("AssistantService", "Patient explanations")},
            {QT_TRANSLATE_NOOP("AssistantService", "Witty"), QT_TRANSLATE_NOOP("AssistantService", "Occasional dry humor")}
        };
        if (entries.size() != std::size(metadata))
            reject(tr("Invalid packaged personality catalog."));
        std::vector<Personality> result;
        for (const auto &entry : entries) {
            const auto object = entry.toObject();
            const auto &[name, description] = metadata[result.size()];
            result.push_back({read_id<PersonalityId>(object.value("id").toString()), tr(name), tr(description),
                object.value("instructions").toString(), true});
        }
        return result;
    }();
    return values;
}

bool reserved(PersonalityId id)
{
    return std::ranges::find(packaged(), id, &Personality::id) != packaged().end();
}

void validate_text(const QString &value, qsizetype limit)
{
    if (value.size() > limit || value.contains(QChar::Null) || QString::fromUtf8(value.toUtf8()) != value)
        reject(tr("A definition field exceeds its limit or contains invalid text."));
}

void validate_root(const RootTemplate &root)
{
    if (root.mode != PromptMode::Inherit && root.mode != PromptMode::Extend && root.mode != PromptMode::Replace)
        reject(tr("Select a valid root prompt mode."));
    validate_text(root.text, max_instructions);
}

void validate_name(const QString &name, const QString &description)
{
    validate_text(name, 256);
    validate_text(description, 4096);
    if (name.trimmed().isEmpty())
        reject(tr("Enter a name."));
}

void validate(const Definition &definition)
{
    validate_name(definition.name, definition.description);
    validate_root(definition.root);
    if (!validContextMode(definition.default_context_mode))
        reject(tr("Invalid default context policy."));
    if (definition.preferred_model)
        gloriosus::catalog::validate(*definition.preferred_model);
    if (!definition.defaults.extensions.isEmpty())
        reject(tr("Assistant defaults must use portable inference options."));
    gloriosus::catalog::validate_inference_defaults(definition.defaults);
}

void validate(const Personality &value)
{
    validate_name(value.name, value.description);
    validate_text(value.instructions, max_instructions);
}

constexpr auto assistant_columns = "id,name,description,root_mode,root_template,personality_id,provider_id,model_id,defaults,created_at,updated_at,default_context_mode";

Definition read_definition(const Statement &row)
{
    Definition value{read_id<AssistantId>(row.text(0)), row.text(1), row.text(2),
        {static_cast<PromptMode>(row.integer(3)), row.text(4)}, read_id<PersonalityId>(row.text(5)),
        {}, gloriosus::catalog::decode_defaults(row.text(8)), row.integer64(9), row.integer64(10), static_cast<ContextMode>(row.integer(11))};
    if (!row.isNull(6))
        value.preferred_model = ModelId{read_id<ProviderId>(row.text(6)), row.text(7)};
    validate(value);
    return value;
}

Personality read_personality(const Statement &row)
{
    Personality value{read_id<PersonalityId>(row.text(0)), row.text(1), row.text(2), row.text(3),
        false, row.integer64(4), row.integer64(5)};
    if (reserved(value.id))
        reject(tr("A custom personality uses a reserved identifier."));
    validate(value);
    return value;
}

Personality lookup(Database &db, PersonalityId id)
{
    if (const auto entry = std::ranges::find(packaged(), id, &Personality::id); entry != packaged().end())
        return *entry;
    auto row = db.prepare("SELECT id,name,description,instructions,created_at,updated_at FROM personalities WHERE id=?", key(id));
    if (!row.next())
        reject(tr("The selected personality no longer exists."));
    return read_personality(row);
}

AssistantId default_id(Database &db)
{
    auto row = db.prepare("SELECT value FROM config WHERE key='default_assistant_id'");
    if (!row.next())
        reject(tr("The profile default assistant is unavailable."));
    return read_id<AssistantId>(row.text(0));
}

Resolved lookup(Database &db, AssistantId id)
{
    if (!id.isValid())
        id = default_id(db);
    const auto sql = QByteArray{"SELECT "} + assistant_columns + " FROM assistants WHERE id=?";
    auto row = db.prepare(sql.constData(), key(id));
    if (!row.next())
        reject(tr("The selected assistant no longer exists."));
    auto definition = read_definition(row);
    auto personality = lookup(db, definition.personality);
    return {std::move(definition), std::move(personality)};
}

void write(Database &db, const Definition &value, bool create)
{
    lookup(db, value.personality);
    constexpr auto insert = R"sql(
        INSERT INTO assistants(id,name,description,root_mode,root_template,personality_id,provider_id,model_id,defaults,created_at,updated_at,default_context_mode)
        SELECT ?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?10,?12 WHERE ?11=0
    )sql";
    constexpr auto update = R"sql(
        UPDATE assistants SET name=?2,description=?3,root_mode=?4,root_template=?5,personality_id=?6,
          provider_id=?7,model_id=?8,defaults=?9,updated_at=?10,default_context_mode=?12 WHERE id=?1 AND (?11=0 OR updated_at=?11)
    )sql";
    const auto &model = value.preferred_model;
    db.write(create ? insert : update, key(value.id), value.name.trimmed(), value.description,
        int(value.root.mode), value.root.text, key(value.personality),
        model ? std::optional{key(model->provider)} : std::nullopt,
        model ? std::optional{model->model} : std::nullopt, gloriosus::catalog::encode(value.defaults),
        std::max(QDateTime::currentMSecsSinceEpoch(), value.updated_at + 1), create ? qint64{0} : value.updated_at, int(value.default_context_mode));
    if (db.changes() != 1)
        reject(tr("The assistant changed or was deleted. Revert to load the latest version."));
}

void write(Database &db, const Personality &value, bool create)
{
    if (reserved(value.id))
        reject(tr("Duplicate a packaged personality before editing it."));
    db.write(create ? "INSERT INTO personalities SELECT ?1,?2,?3,?4,?5,?5 WHERE ?6=0" :
        "UPDATE personalities SET name=?2,description=?3,instructions=?4,updated_at=?5 WHERE id=?1 AND (?6=0 OR updated_at=?6)",
        key(value.id), value.name.trimmed(), value.description, value.instructions,
        std::max(QDateTime::currentMSecsSinceEpoch(), value.updated_at + 1), create ? qint64{0} : value.updated_at);
    if (db.changes() != 1)
        reject(tr("The selected personality no longer exists."));
}

QJsonObject portable(const Personality &value)
{
    return {{"id", key(value.id)}, {"name", value.name}, {"description", value.description},
        {"instructions", value.instructions}};
}

QJsonObject portable(const Resolved &value)
{
    const auto &definition = value.definition;
    QJsonValue model{QJsonValue::Null};
    if (definition.preferred_model)
        model = QJsonObject{{"provider", key(definition.preferred_model->provider)},
            {"native_id", definition.preferred_model->model}};
    return {{"version", 1}, {"kind", "assistant"}, {"id", key(definition.id)},
        {"name", definition.name}, {"description", definition.description},
        {"root_mode", int(definition.root.mode)}, {"root_template", definition.root.text},
        {"personality_id", key(definition.personality)}, {"personality", portable(value.personality)},
        {"model", model}, {"default_context_mode", int(definition.default_context_mode)}, {"defaults", QJsonDocument::fromJson(gloriosus::catalog::encode(definition.defaults).toUtf8()).object()}};
}

void require_fields(const QJsonObject &object, std::initializer_list<const char *> fields)
{
    if (object.size() != std::ssize(fields) ||
        std::ranges::any_of(fields, [&](auto field) { return !object.contains(QLatin1StringView{field}); }))
        reject(tr("The definition contains missing or unexpected fields."));
}

QString required_text(const QJsonObject &object, const char *field)
{
    const auto value = object.value(QLatin1String(field));
    if (!value.isString())
        reject(tr("A definition field has the wrong type or is missing."));
    return value.toString();
}

struct PortableDefinition {
    std::optional<Definition> assistant;
    Personality personality;
};

PortableDefinition read_file(const QString &path, bool assistant)
{
    QFile file{path};
    if (!QFileInfo{file}.isFile() || !file.open(QIODevice::ReadOnly))
        reject(tr("Could not open the definition file."));
    const auto bytes = file.read(max_file + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > max_file ||
            QString::fromUtf8(bytes).toUtf8() != bytes)
        reject(tr("The definition file must contain bounded UTF-8 text."));
    QJsonParseError error;
    const auto object = QJsonDocument::fromJson(bytes, &error).object();
    const auto kind = assistant ? QStringLiteral("assistant") : QStringLiteral("personality");
    if (error.error != QJsonParseError::NoError || object.value("version").toInt(-1) != 1 ||
            object.value("kind").toString() != kind)
        reject(tr("Select a valid version 1 definition of the current type."));
    if (assistant) {
        auto fields = object;
        fields.remove("default_context_mode");
        require_fields(fields, {"version", "kind", "id", "name", "description", "root_mode", "root_template",
            "personality_id", "personality", "model", "defaults"});
    } else {
        require_fields(object, {"version", "kind", "personality"});
    }
    const auto person = object.value("personality").toObject();
    require_fields(person, {"id", "name", "description", "instructions"});
    Personality personality{read_id<PersonalityId>(required_text(person, "id")), required_text(person, "name"),
        required_text(person, "description"), required_text(person, "instructions")};
    validate(personality);
    PortableDefinition result{{}, std::move(personality)};
    if (assistant) {
        Definition definition;
        definition.id = read_id<AssistantId>(required_text(object, "id"));
        definition.name = required_text(object, "name");
        definition.description = required_text(object, "description");
        if (object.contains("default_context_mode"))
            definition.default_context_mode = static_cast<ContextMode>(object.value("default_context_mode").toInt(-1));
        definition.root = {static_cast<PromptMode>(object.value("root_mode").toInt(-1)),
            required_text(object, "root_template")};
        definition.personality = read_id<PersonalityId>(required_text(object, "personality_id"));
        if (definition.personality != result.personality.id)
            reject(tr("The included personality does not match the assistant reference."));
        const auto model = object.value("model");
        if (!model.isNull()) {
            const auto pair = model.toObject();
            require_fields(pair, {"provider", "native_id"});
            definition.preferred_model = ModelId{read_id<ProviderId>(required_text(pair, "provider")),
                required_text(pair, "native_id")};
        }
        const auto defaults = object.value("defaults").toObject();
        require_fields(defaults, {"version", "data"});
        definition.defaults = gloriosus::catalog::decode_defaults(
            QString::fromUtf8(QJsonDocument(defaults).toJson(QJsonDocument::Compact)));
        validate(definition);
        result.assistant = std::move(definition);
    }
    return result;
}

QCoro::Task<void> write_file(QString path, QJsonObject object)
{
    const auto future = QtConcurrent::run([path, object] {
        QSaveFile file{path};
        const auto bytes = QJsonDocument(object).toJson();
        if (bytes.size() > max_file || !file.open(QIODevice::WriteOnly) ||
                file.write(bytes) != bytes.size() || !file.commit())
            reject(tr("Could not write the definition file."));
    });
    try {
        co_await future;
    } catch (const QUnhandledException &error) {
        std::rethrow_exception(error.exception());
    }
}

template<class T>
void sort_records(std::vector<T> &values, const auto &priority)
{
    std::ranges::sort(values, [&](const T &left, const T &right) {
        if (priority(left) != priority(right))
            return priority(left) > priority(right);
        const auto order = QString::localeAwareCompare(left.name, right.name);
        return order == 0 ? left.id.value < right.id.value : order < 0;
    });
}

struct References {
    std::map<QUuid, int> counts;
    QSet<QUuid> deleting;
};

class ProfileService final : public Service {
public:
    ProfileService(QString path, IEventSource &events, IModelService *models,
        std::function<RootTemplate()> profile, IInferenceService *inference)
        : path_{std::move(path)}, events_{events}, models_{models}, profile_{std::move(profile)}, inference_{inference}
    {
        packaged();
    }

    QCoro::Task<Catalog> catalog() override
    {
        const auto parent = prompts::compose(factory_root_prompt, profile_ ? profile_() : RootTemplate{});
        co_return co_await database_task(path_, "list assistant definitions", Access::Read, [parent](Database &db) {
            db.execute("BEGIN", "begin catalog snapshot");
            Catalog result{default_id(db), {}, packaged(), parent};
            const auto sql = QByteArray{"SELECT "} + assistant_columns + " FROM assistants";
            auto assistants = db.prepare(sql.constData());
            while (assistants.next())
                result.assistants.push_back(read_definition(assistants));
            auto personalities = db.prepare("SELECT id,name,description,instructions,created_at,updated_at FROM personalities");
            while (personalities.next())
                result.personalities.push_back(read_personality(personalities));
            sort_records(result.assistants, [&](const Definition &value) { return value.id == result.default_id; });
            sort_records(result.personalities, [](const Personality &value) { return value.packaged; });
            return result;
        });
    }

    QCoro::Task<Resolved> resolve(AssistantId id) override
    {
        Resolved result;
        quint64 revision;
        do {
            revision = deletion_revision_;
            result = co_await database_task(path_, "resolve assistant definition", Access::Read, [id](Database &db) {
                db.execute("BEGIN", "begin assistant snapshot");
                return lookup(db, id);
            });
        } while (revision != deletion_revision_);
        if (assistants_->deleting.contains(result.definition.id.value) ||
                personalities_->deleting.contains(result.personality.id.value))
            reject(tr("The selected definition is being deleted."));
        co_return result;
    }

    QCoro::Task<AssistantId> save(Definition definition) override
    {
        validate(definition);
        const bool create = !definition.id.isValid();
        if (create)
            definition.id = {QUuid::createUuid()};
        const auto id = definition.id;
        co_await database_task(path_, "save assistant", Access::Write,
            [definition, create](Database &db) { write(db, definition, create); });
        emit events_.eventReceived({BackendEvent::AssistantChanged{id}});
        co_return id;
    }

    QCoro::Task<PersonalityId> save(Personality personality) override
    {
        validate(personality);
        const bool create = !personality.id.isValid();
        if (create)
            personality.id = {QUuid::createUuid()};
        const auto id = personality.id;
        co_await database_task(path_, "save personality", Access::Write,
            [personality, create](Database &db) { write(db, personality, create); });
        emit events_.eventReceived({BackendEvent::PersonalityChanged{id}});
        co_return id;
    }

    QCoro::Task<void> designateDefault(AssistantId id) override
    {
        if (!id.isValid())
            reject(tr("Select an assistant."));
        co_await database_task(path_, "change default assistant", Access::Write, [id](Database &db) {
            lookup(db, id);
            db.write("UPDATE config SET value=? WHERE key='default_assistant_id'", key(id));
        });
        emit events_.eventReceived({BackendEvent::DefaultAssistantChanged{id}});
    }

    QCoro::Task<void> remove(AssistantId id) override
    {
        co_await erase(id, *assistants_);
        emit events_.eventReceived({BackendEvent::AssistantChanged{id}});
    }

    QCoro::Task<void> remove(PersonalityId id) override
    {
        if (reserved(id))
            reject(tr("Packaged personalities cannot be deleted."));
        co_await erase(id, *personalities_);
        emit events_.eventReceived({BackendEvent::PersonalityChanged{id}});
    }

    std::shared_ptr<void> reference(AssistantId id, PersonalityId personality) override
    {
        if (assistants_->deleting.contains(id.value) || personalities_->deleting.contains(personality.value))
            reject(tr("The selected definition is being deleted."));
        auto release = [assistants = assistants_, personalities = personalities_, id, personality](void *) {
            unpin(*assistants, id.value);
            if (personality.isValid())
                unpin(*personalities, personality.value);
        };
        ++assistants_->counts[id.value];
        if (personality.isValid())
            ++personalities_->counts[personality.value];
        return std::shared_ptr<void>{nullptr, std::move(release)};
    }

    QCoro::Task<ExpandedPrompt> preview(Definition draft) override
    {
        validate_root(draft.root);
        const auto profile = profile_ ? profile_() : RootTemplate{};
        const auto personality = co_await database_task(path_, "preview assistant", Access::Read,
            [id = draft.personality](Database &db) { return lookup(db, id); });
        const auto parent = prompts::compose(factory_root_prompt, profile);
        QStringList warnings;
        std::optional<ModelDescriptor> model;
        try {
            model = co_await select_model(models_, {}, draft.preferred_model);
        } catch (const std::invalid_argument &error) {
            warnings.append(QString::fromUtf8(error.what()));
        }
        auto expanded = prompts::expand(compose_root(profile, {draft, personality}, {}),
            {QDateTime::currentDateTimeUtc(), model, {}});
        expanded.warnings.append(warnings);
        expanded.context.prepend(tr("Personality: %1").arg(personality.name));
        expanded.context.append(tr("A chat using Replace discards the inherited assistant and personality instructions."));
        expanded.parent_template = parent;
        co_return expanded;
    }

    QCoro::Task<void> exportFile(AssistantId id, QString path) override
    {
        const auto object = portable(co_await resolve(id));
        co_await write_file(path, object);
    }

    QCoro::Task<void> exportFile(PersonalityId id, QString path) override
    {
        const auto value = co_await database_task(path_, "export personality", Access::Read,
            [id](Database &db) { return lookup(db, id); });
        const QJsonObject object{{"version", 1}, {"kind", "personality"}, {"personality", portable(value)}};
        co_await write_file(path, object);
    }

    QCoro::Task<ImportResult> importFile(QString path, bool assistant) override
    {
        const auto future = QtConcurrent::run([path, assistant] { return read_file(path, assistant); });
        PortableDefinition value;
        try {
            value = co_await future;
        } catch (const QUnhandledException &error) {
            std::rethrow_exception(error.exception());
        }
        ImportResult result;
        result.personality = value.personality.id = {QUuid::createUuid()};
        if (value.assistant) {
            result.assistant = value.assistant->id = {QUuid::createUuid()};
            value.assistant->personality = result.personality;
            if (value.assistant->preferred_model) {
                try {
                    const auto model = co_await select_model(models_, {}, value.assistant->preferred_model);
                    if (!model)
                        reject(tr("The preferred model is unavailable."));
                } catch (const std::invalid_argument &) {
                    value.assistant->preferred_model.reset();
                    result.warnings.append(tr("The imported preferred model is unavailable. Select a model in the assistant editor."));
                }
            }
        }
        co_await database_task(path_, "import assistant definitions", Access::Write, [value](Database &db) {
            write(db, value.personality, true);
            if (value.assistant)
                write(db, *value.assistant, true);
        });
        emit events_.eventReceived({BackendEvent::PersonalityChanged{result.personality}});
        if (result.assistant.isValid())
            emit events_.eventReceived({BackendEvent::AssistantChanged{result.assistant}});
        co_return result;
    }

    QCoro::Task<InferenceResult> invoke(AssistantId id, QString input, std::optional<ModelId> model,
        InferenceOptions options, RootTemplate root, IInferenceEventSink &sink, ExecutionContext parent) override
    {
        if (!inference_ || !parent.id.isValid() || input.trimmed().isEmpty())
            reject(tr("Assistant invocation requires input and a parent execution."));
        validate_text(input, max_instructions);
        validate_root(root);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes{2};
        if (!parent.deadline || deadline < *parent.deadline)
            parent.deadline = deadline;
        if (parent.cancellation.stop_requested() || std::chrono::steady_clock::now() >= *parent.deadline)
            reject(tr("Assistant invocation was cancelled or its deadline expired."));
        const auto clock = QDateTime::currentDateTimeUtc();
        const auto profile = profile_ ? profile_() : RootTemplate{};
        const auto resolved = co_await resolve(id);
        const auto hold = reference(resolved.definition.id, resolved.personality.id);
        const auto selected = co_await select_model(models_, model, resolved.definition.preferred_model);
        const auto choice = selected ? std::optional{selected->id} : (model ? model : resolved.definition.preferred_model);
        if (!choice)
            reject(tr("Select a model for this assistant."));
        InferenceRequest request{*choice, Operation::Generate, {}, {Modality::Text}, {}, options};
        request.assistant_defaults = resolved.definition.defaults;
        request.stateless_helper = true;
        request.attribute_helper = parent.attribute_usage;
        request.model_defaults = co_await inference_->snapshotDefaults(*choice);
        request.input_policy = parent.input_policy;
        const auto expanded = prompts::expand(compose_root(profile, resolved, root), {clock, selected, {}});
        if (!expanded.text.isEmpty())
            request.messages.push_back({{QUuid::createUuid()}, Message::Role::System, {TextContent{expanded.text}}});
        request.messages.push_back({{QUuid::createUuid()}, Message::Role::User, {TextContent{input}}});
        const InferenceId invocation{QUuid::createUuid()};
        auto result = co_await inference_->infer(invocation, std::move(request), sink, parent);
        if (result.finish_reason == InferenceResult::FinishReason::ToolCalls ||
                std::ranges::any_of(result.content, [](const auto &part) {
                    return std::holds_alternative<ToolCallContent>(part);
                }))
            reject(tr("The helper returned an unsolicited tool call."));
        co_return result;
    }

private:
    static void unpin(References &refs, QUuid id)
    {
        const auto position = refs.counts.find(id);
        if (position != refs.counts.end() && --position->second == 0)
            refs.counts.erase(position);
    }

    template<class ID>
    QCoro::Task<void> erase(ID id, References &refs)
    {
        if (!id.isValid() || refs.deleting.contains(id.value))
            reject(tr("Select an available definition."));
        refs.deleting.insert(id.value);
        const auto unlock = qScopeGuard([&] { refs.deleting.remove(id.value); });
        const auto active = refs.counts.contains(id.value) ? refs.counts.at(id.value) : 0;
        co_await database_task(path_, "delete assistant definition", Access::Write, [id, active](Database &db) {
            constexpr bool assistant = std::is_same_v<ID, AssistantId>;
            auto count = db.prepare(assistant ? "SELECT count(*) FROM conversations WHERE assistant_id=?" :
                "SELECT count(*) FROM assistants WHERE personality_id=?", key(id));
            count.next();
            const auto references = count.integer64(0) + active;
            if constexpr (assistant) {
                if (id == default_id(db))
                    reject(tr("Designate another default assistant first. References: %1.").arg(references));
            }
            if (references)
                reject(tr("The definition is still in use. References: %1.").arg(references));
            db.write(assistant ? "DELETE FROM assistants WHERE id=?" : "DELETE FROM personalities WHERE id=?", key(id));
            if (db.changes() != 1)
                reject(tr("The selected definition no longer exists."));
        });
        ++deletion_revision_;
    }

    quint64 deletion_revision_ = 0;
    QString path_;
    IEventSource &events_;
    IModelService *models_;
    std::function<RootTemplate()> profile_;
    IInferenceService *inference_;
    std::shared_ptr<References> assistants_ = std::make_shared<References>();
    std::shared_ptr<References> personalities_ = std::make_shared<References>();
};

} // namespace

QString compose_root(const RootTemplate &profile, const Resolved &assistant, const RootTemplate &local)
{
    validate_root(profile);
    auto result = prompts::compose(prompts::compose(factory_root_prompt, profile), assistant.definition.root);
    result = prompts::compose(result, {PromptMode::Extend, assistant.personality.instructions});
    return prompts::compose(result, local);
}

QCoro::Task<std::optional<ModelDescriptor>> select_model(IModelService *models,
    std::optional<ModelId> explicit_model, std::optional<ModelId> preferred_model)
{
    if (!models)
        co_return std::nullopt;
    const auto configured = co_await models->models();
    const auto desired = explicit_model ? explicit_model : preferred_model;
    if (desired) {
        const auto match = std::ranges::find(configured, *desired, &ModelDescriptor::id);
        if (match == configured.end())
            reject(tr("The selected or preferred model is unavailable. Enable it in Models or select a different chat model."));
        co_return *match;
    }
    if (!configured.empty())
        co_return configured.front();
    co_return std::nullopt;
}

std::unique_ptr<Service> make_service(QString path, IEventSource &events, IModelService *models,
    std::function<RootTemplate()> profile, IInferenceService *inference)
{
    return std::make_unique<ProfileService>(std::move(path), events, models, std::move(profile), inference);
}

} // namespace gloriosus::assistant
