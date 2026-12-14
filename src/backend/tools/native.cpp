#include "native.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QRegularExpression>

#include <cmath>
#include <stdexcept>

namespace gloriosus::tools {
namespace {

QJsonObject object(QJsonObject fields, QJsonArray required)
{
    return {{"type", "object"}, {"properties", fields}, {"required", required}, {"additionalProperties", false}};
}

QJsonObject string(int max, QJsonArray choices = {})
{
    QJsonObject field{{"type", "string"}, {"minLength", 1}, {"maxLength", max}};
    if (!choices.isEmpty())
        field.insert("enum", choices);
    return field;
}

ToolResult result(const ToolInvocation &invocation, QJsonObject value)
{
    return {{invocation.call.callId, {StructuredContent{std::move(value)}}, false}, ToolResult::Status::Completed};
}

class Expression {
public:
    explicit Expression(QStringView text) : text_{text} {}

    double evaluate()
    {
        const auto value = sum(0);
        if (!tail().isEmpty())
            throw std::invalid_argument{"Unexpected token in expression."};
        return value;
    }

private:
    QStringView tail()
    {
        while (position_ < text_.size() && text_[position_].isSpace())
            ++position_;
        return text_.mid(position_);
    }

    bool take(QChar token)
    {
        const auto remaining = tail();
        if (remaining.isEmpty() || remaining.front() != token)
            return false;
        ++position_;
        return true;
    }

    static double finite(double value)
    {
        if (!std::isfinite(value))
            throw std::invalid_argument{"The result is outside the finite real-number range."};
        return value;
    }

    double sum(unsigned depth)
    {
        auto value = product(depth);
        for (;;) {
            if (take(u'+'))
                value = finite(value + product(depth));
            else if (take(u'-'))
                value = finite(value - product(depth));
            else
                return value;
        }
    }

    double product(unsigned depth)
    {
        auto value = term(depth);
        for (;;) {
            if (take(u'*')) {
                value = finite(value * term(depth));
            } else if (take(u'/')) {
                const auto divisor = term(depth);
                if (divisor == 0)
                    throw std::invalid_argument{"Division by zero."};
                value = finite(value / divisor);
            } else {
                return value;
            }
        }
    }

    double term(unsigned depth)
    {
        if (depth >= 32)
            throw std::invalid_argument{"Expression nesting exceeds 32 levels."};
        if (take(u'+'))
            return term(depth + 1);
        if (take(u'-'))
            return -term(depth + 1);
        double value;
        if (take(u'(')) {
            value = sum(depth + 1);
            if (!take(u')'))
                throw std::invalid_argument{"Missing closing parenthesis."};
        } else {
            static const QRegularExpression number{QStringLiteral(R"(\A(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?)")};
            const auto match = number.matchView(tail());
            if (!match.hasMatch())
                throw std::invalid_argument{"Expected a decimal number or parenthesis."};
            bool ok = false;
            value = match.capturedView().toDouble(&ok);
            if (!ok)
                throw std::invalid_argument{"A literal is outside the supported numeric range."};
            position_ += match.capturedLength();
        }
        if (take(u'^'))
            return finite(std::pow(value, term(depth + 1)));
        return finite(value);
    }

    QStringView text_;
    qsizetype position_ = 0;
};

class Calculator final : public IToolProvider {
public:
    QCoro::Task<std::vector<ToolDescriptor>> discover(ExecutionContext) override
    {
        co_return builtInTools();
    }

    std::vector<ToolDescriptor> builtInTools() const override
    {
        return {{
            {QStringLiteral("native.math"), QStringLiteral("calculate")},
            QStringLiteral("Evaluate decimal arithmetic using +, -, *, /, ^ and parentheses. Binary64 precision."),
            object({{"expression", string(1024)}}, {"expression"}), QStringLiteral("1"), 0,
            QCoreApplication::translate("BuiltInTools", "Works out arithmetic, including powers and expressions with parentheses.")
        }};
    }

    QCoro::Task<ToolResult> invoke(ToolId, QString, ToolTarget, ToolInvocation invocation, ExecutionContext) override
    {
        try {
            const auto expression = invocation.call.arguments.value("expression").toString();
            const auto value = Expression{expression}.evaluate();
            co_return result(invocation, {{"value", value}, {"precision", "IEEE 754 binary64, about 15 significant digits"}});
        } catch (const std::invalid_argument &error) {
            co_return result(invocation, {{"error", error.what()}});
        }
    }
};

QTimeZone zone(const QJsonValue &value)
{
    const auto id = value.toString().toLatin1();
    if (id != "UTC" && !QTimeZone::isTimeZoneIdAvailable(id))
        throw std::invalid_argument{"Use UTC or an available IANA time-zone ID."};
    return QTimeZone{id};
}

QDateTime local(const QDate &date, const QTime &time, const QTimeZone &zone)
{
    const QDateTime value{date, time, zone, QDateTime::TransitionResolution::Reject};
    if (!value.isValid())
        throw std::invalid_argument{"The date or time is invalid, skipped, or ambiguous in this time zone."};
    return value;
}

QDateTime parse(const QJsonValue &value, const QTimeZone &z)
{
    const auto text = value.toString();
    if (text.size() != 19 || text.at(10) != u'T')
        throw std::invalid_argument{"Use local ISO date and time YYYY-MM-DDTHH:mm:ss and supply the zone separately."};
    const auto date = QDate::fromString(text.first(10), Qt::ISODate);
    const auto time = QTime::fromString(text.last(8), Qt::ISODate);
    if (date.toString(Qt::ISODate) + u'T' + time.toString(Qt::ISODate) != text)
        throw std::invalid_argument{"The local ISO date and time is invalid."};
    return local(date, time, z);
}

QDateTime calculate_date(const QDateTime &start, const QJsonObject &args)
{
    const auto amount = args.value("amount").toInteger();
    const auto unit = args.value("unit").toString();
    if (args.value("mode") == QStringLiteral("elapsed")) {
        const QHash<QString, qint64> seconds{{"seconds", 1}, {"minutes", 60}, {"hours", 3600},
            {"days", 86400}, {"weeks", 604800}};
        const auto factor = seconds.value(unit);
        if (!factor)
            throw std::invalid_argument{"Elapsed arithmetic does not accept months or years."};
        return start.addSecs(amount * factor);
    }
    const auto date = start.date();
    QDate end;
    if (unit == "days" || unit == "weeks")
        end = date.addDays(unit == "weeks" ? 7 * amount : amount);
    else if (unit == "months" || unit == "years") {
        end = unit == "months" ? date.addMonths(int(amount)) : date.addYears(int(amount));
        if (end.day() != date.day())
            throw std::invalid_argument{"The target month does not contain the requested day."};
    } else {
        throw std::invalid_argument{"Calendar arithmetic accepts days, weeks, months, or years."};
    }
    return local(end, start.time(), start.timeZone());
}

QJsonObject describe(const QDateTime &value)
{
    const auto iso = value.toString(Qt::ISODate);
    if (iso.isEmpty())
        throw std::invalid_argument{"The result is outside the ISO date range."};
    return {{"datetime", iso}, {"timezone", QString::fromUtf8(value.timeZone().id())}};
}

class Time final : public IToolProvider {
public:
    explicit Time(const execution::Registry &executions) : executions_{executions} {}

    QCoro::Task<std::vector<ToolDescriptor>> discover(ExecutionContext context) override
    {
        const auto access = executions_.toolAccess(context.id);
        auto descriptors = builtInTools();
        if (!access || !access->clock.isValid()) {
            std::erase_if(descriptors, [](const auto &tool) { return tool.id.name == "get_current_time"; });
        }
        co_return descriptors;
    }

    std::vector<ToolDescriptor> builtInTools() const override
    {
        const auto time = string(19);
        const auto timezone = string(128);
        return {
            entry(QStringLiteral("date_calculate"),
                QStringLiteral("Add calendar or elapsed units to YYYY-MM-DDTHH:mm:ss in an IANA zone or UTC. Calendar days preserve local time; elapsed days are 86400 seconds. Reject DST gaps and ambiguity."),
                object({{"datetime", time}, {"timezone", timezone},
                        {"amount", QJsonObject{{"type", "integer"}, {"minimum", -10000}, {"maximum", 10000}}},
                        {"unit", string(7, {"seconds", "minutes", "hours", "days", "weeks", "months", "years"})},
                        {"mode", string(8, {"calendar", "elapsed"})}},
                    {"datetime", "timezone", "amount", "unit", "mode"}),
                QCoreApplication::translate("BuiltInTools", "Adds or subtracts time from a date. For example, it can find the date three weeks from today.")),
            entry(QStringLiteral("convert_timezone"),
                QStringLiteral("Convert YYYY-MM-DDTHH:mm:ss from one IANA zone or UTC to another. Reject ambiguous or skipped source times."),
                object({{"datetime", time}, {"from_timezone", timezone}, {"to_timezone", timezone}},
                    {"datetime", "from_timezone", "to_timezone"}),
                QCoreApplication::translate("BuiltInTools", "Shows what the same moment looks like in another time zone.")),
            entry(QStringLiteral("get_current_time"),
                QStringLiteral("Return the current time in the execution's authorized time zone."), object({}, {}),
                QCoreApplication::translate("BuiltInTools", "Reads the current date and time in the time zone the app allows for this chat."))
        };
    }

    QCoro::Task<ToolResult> invoke(ToolId id, QString, ToolTarget, ToolInvocation invocation, ExecutionContext context) override
    {
        try {
            const auto &args = invocation.call.arguments;
            if (id.name == "get_current_time") {
                const auto access = executions_.toolAccess(context.id);
                if (!access || !access->clock.isValid())
                    co_return ToolResult{{invocation.call.callId, {}, true}, ToolResult::Status::Denied};
                co_return result(invocation, describe(QDateTime::currentDateTimeUtc().toTimeZone(access->clock)));
            }
            if (id.name == "date_calculate")
                co_return result(invocation, describe(calculate_date(parse(args.value("datetime"), zone(args.value("timezone"))), args)));
            co_return result(invocation, describe(parse(args.value("datetime"), zone(args.value("from_timezone")))
                .toTimeZone(zone(args.value("to_timezone")))));
        } catch (const std::invalid_argument &error) {
            co_return result(invocation, {{"error", error.what()}});
        }
    }

private:
    static ToolDescriptor entry(QString name, QString description, QJsonObject schema, QString user_description)
    {
        return {{QStringLiteral("native.time"), std::move(name)}, std::move(description), std::move(schema),
                QStringLiteral("1"), 0, std::move(user_description)};
    }

    const execution::Registry &executions_;
};

} // namespace

std::shared_ptr<IToolProvider> calculator() { return std::make_shared<Calculator>(); }
std::shared_ptr<IToolProvider> timeTools(const execution::Registry &executions) { return std::make_shared<Time>(executions); }

} // namespace gloriosus::tools
