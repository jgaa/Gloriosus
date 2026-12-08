#include "limits.h"
#include "sandbox.h"

#include <Luau/Compiler.h>
#include <lua.h>
#include <lualib.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QStringDecoder>
#include <QtEndian>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unistd.h>

namespace gloriosus::tools::luau {
namespace {

struct Vm {
    std::size_t memory = 0;
    unsigned safe_points = 0;
    QByteArray printed;
};

void *allocate(void *data, void *old, std::size_t previous, std::size_t size)
{
    auto &vm = *static_cast<Vm *>(data);
    if (!old)
        previous = 0;
    if (!size) {
        std::free(old);
        vm.memory -= previous;
        return nullptr;
    }
    const auto base = vm.memory - previous;
    if (size > vm_bytes - base)
        return nullptr;
    auto *memory = std::realloc(old, size);
    if (memory)
        vm.memory = base + size;
    return memory;
}

char null_value;
constexpr char array_marker[] = "Gloriosus.JSON.array";

int capture(lua_State *state)
{
    auto &printed = static_cast<Vm *>(lua_callbacks(state)->userdata)->printed;
    for (int i = 1; i <= lua_gettop(state); ++i) {
        size_t length = 0;
        const auto *text = lua_isstring(state, i) ? lua_tolstring(state, i, &length) : nullptr;
        if (!text) {
            text = lua_type(state, i) == LUA_TBOOLEAN ? (lua_toboolean(state, i) ? "true" : "false") :
                lua_isnil(state, i) ? "nil" : "<value>";
            length = std::strlen(text);
        }
        if (length + 2 > print_bytes - printed.size())
            _exit(4);
        if (i > 1)
            printed += '\t';
        printed.append(text, qsizetype(length));
    }
    if (std::size_t(printed.size()) == print_bytes)
        _exit(4);
    printed += '\n';
    return 0;
}

void allowFields(lua_State *state, std::initializer_list<QByteArrayView> names)
{
    // Remove every field except the audited list, including future additions upstream.
    lua_pushnil(state);
    while (lua_next(state, -2)) {
        lua_pop(state, 1);
        std::size_t size = 0;
        const auto *key = lua_tolstring(state, -1, &size);
        if (key && std::find(names.begin(), names.end(), QByteArrayView(key, qsizetype(size))) != names.end())
            continue;
        lua_pushvalue(state, -1);
        lua_pushnil(state);
        lua_rawset(state, -4);
    }
}

void globals(lua_State *state)
{
    lua_pushcfunction(state, luaopen_base, "base");
    lua_call(state, 0, 0);
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    allowFields(state, {"assert", "error", "ipairs", "next", "pairs", "select", "tonumber", "tostring", "type"});
    lua_pop(state, 1);

    lua_pushcfunction(state, luaopen_math, "math");
    lua_call(state, 0, 1);
    allowFields(state, {"abs", "acos", "asin", "atan", "atan2", "ceil", "cos", "deg", "exp", "floor", "fmod",
                        "huge", "log", "log10", "max", "min", "modf", "pi", "pow", "rad", "sign", "sin", "sqrt", "tan"});
    lua_setglobal(state, "math");

    lua_pushcfunction(state, luaopen_table, "table");
    lua_call(state, 0, 1);
    allowFields(state, {"clear", "concat", "create", "find", "insert", "move", "remove", "sort"});
    lua_setglobal(state, "table");

    lua_pushcfunction(state, luaopen_string, "string");
    lua_call(state, 0, 1);
    allowFields(state, {"byte", "char", "find", "len", "lower", "rep", "reverse", "sub", "upper"});
    lua_setglobal(state, "string");

    lua_pushcfunction(state, capture, "print");
    lua_setglobal(state, "print");
    lua_pushlightuserdata(state, &null_value);
    lua_setglobal(state, "json_null");
    lua_newtable(state);
    lua_setreadonly(state, -1, true);
    lua_setfield(state, LUA_REGISTRYINDEX, array_marker);
}

bool pushJson(lua_State *state, const QJsonValue &value, unsigned depth)
{
    if (!depth || !lua_checkstack(state, 4))
        return false;
    if (value.isObject()) {
        const auto object = value.toObject();
        lua_createtable(state, 0, int(object.size()));
        for (auto item = object.begin(); item != object.end(); ++item) {
            const auto key = item.key().toUtf8();
            lua_pushlstring(state, key.constData(), key.size());
            if (!pushJson(state, item.value(), depth - 1))
                return false;
            lua_rawset(state, -3);
        }
    } else if (value.isArray()) {
        const auto array = value.toArray();
        lua_createtable(state, int(array.size()), 0);
        lua_getfield(state, LUA_REGISTRYINDEX, array_marker);
        lua_setmetatable(state, -2);
        int i = 1;
        for (const auto &item : array) {
            if (!pushJson(state, item, depth - 1))
                return false;
            lua_rawseti(state, -2, i++);
        }
    } else if (value.isString()) {
        const auto string = value.toString().toUtf8();
        lua_pushlstring(state, string.constData(), string.size());
    } else if (value.isDouble()) {
        if (!std::isfinite(value.toDouble()))
            return false;
        lua_pushnumber(state, value.toDouble());
    } else if (value.isBool()) {
        lua_pushboolean(state, value.toBool());
    } else if (value.isNull()) {
        lua_pushlightuserdata(state, &null_value);
    } else {
        return false;
    }
    return true;
}

class Marshal {
public:
    QJsonValue read(lua_State *state, unsigned depth)
    {
        if (!depth || !lua_checkstack(state, 4) || remaining_ < 32)
            return QJsonValue::Undefined;
        remaining_ -= 32;
        switch (lua_type(state, -1)) {
        case LUA_TNIL: return QJsonValue::Null;
        case LUA_TLIGHTUSERDATA:
            return lua_touserdata(state, -1) == &null_value ? QJsonValue::Null : QJsonValue::Undefined;
        case LUA_TBOOLEAN: return bool(lua_toboolean(state, -1));
        case LUA_TNUMBER: {
            const auto n = lua_tonumber(state, -1);
            return std::isfinite(n) ? QJsonValue(n) : QJsonValue::Undefined;
        }
        case LUA_TSTRING: return readString(state, -1);
        case LUA_TTABLE: return readTable(state, depth);
        default: return QJsonValue::Undefined;
        }
    }

private:
    QJsonValue readString(lua_State *state, int index)
    {
        std::size_t size = 0;
        const auto *text = lua_tolstring(state, index, &size);
        if (size > remaining_ / 6)
            return QJsonValue::Undefined;
        remaining_ -= size * 6;
        QStringDecoder decoder{QStringDecoder::Utf8};
        const QString string = decoder.decode(QByteArrayView{text, qsizetype(size)});
        return decoder.hasError() ? QJsonValue(QJsonValue::Undefined) : QJsonValue(string);
    }

    QJsonValue readTable(lua_State *state, unsigned depth)
    {
        const auto identity = lua_topointer(state, -1);
        if (visiting_.contains(identity))
            return QJsonValue::Undefined;
        visiting_.insert(identity);
        bool marked_array = false;
        if (lua_getmetatable(state, -1)) {
            lua_getfield(state, LUA_REGISTRYINDEX, array_marker);
            marked_array = lua_rawequal(state, -1, -2);
            lua_pop(state, 2);
        }
        const int length = lua_objlen(state, -1);
        QJsonObject object;
        QMap<int, QJsonValue> array;
        lua_pushnil(state);
        while (lua_next(state, -2)) {
            const auto item = read(state, depth - 1);
            lua_pop(state, 1);
            if (item.isUndefined())
                return QJsonValue::Undefined;
            if (lua_type(state, -1) == LUA_TSTRING && !marked_array) {
                const auto key = readString(state, -1);
                if (key.isUndefined())
                    return QJsonValue::Undefined;
                object.insert(key.toString(), item);
            } else if (lua_type(state, -1) == LUA_TNUMBER) {
                const auto key = lua_tonumber(state, -1);
                if (!(key >= 1 && key <= length && std::floor(key) == key))
                    return QJsonValue::Undefined;
                array.insert(int(key), item);
            } else {
                return QJsonValue::Undefined;
            }
        }
        visiting_.remove(identity);
        if (array.isEmpty() && !marked_array)
            return object;
        if (!object.isEmpty() || array.size() != length)
            return QJsonValue::Undefined;
        QJsonArray dense;
        for (const auto &entry : std::as_const(array))
            dense.append(entry);
        return dense;
    }

    QSet<const void *> visiting_;
    std::size_t remaining_ = output_bytes - print_bytes;
};

QJsonObject run(const QJsonObject &request)
{
    const auto error = [](const char *detail) { return QJsonObject{{"error", detail}}; };
    const auto source = request.value("source").toString().toUtf8();
    const auto input = request.value("input");
    if (source.isEmpty() || std::size_t(source.size()) > source_bytes || source.contains('\0') || input.isUndefined() ||
        std::size_t(QJsonDocument(QJsonArray{input}).toJson(QJsonDocument::Compact).size()) > input_bytes + 2)
        return error("Invalid source or input size.");

    Vm vm;
    const std::unique_ptr<lua_State, decltype(&lua_close)> main{lua_newstate(allocate, &vm), lua_close};
    if (!main)
        return error("Unable to allocate the Luau VM.");
    lua_callbacks(main.get())->userdata = &vm;
    lua_callbacks(main.get())->interrupt = [](lua_State *state, int gc) {
        auto &vm = *static_cast<Vm *>(lua_callbacks(state)->userdata);
        if (gc < 0 && ++vm.safe_points > interrupts)
            _exit(4);
    };
    globals(main.get());
    luaL_sandbox(main.get());
    auto *script = lua_newthread(main.get());
    luaL_sandboxthread(script);
    if (!pushJson(script, input, json_depth))
        return error("Input exceeds the supported JSON depth.");

    lua_setglobal(script, "input");
    Luau::CompileOptions options;
    options.optimizationLevel = 0;
    options.debugLevel = 0;
    const auto code = Luau::compile(std::string(source.constData(), source.size()), options);
    if (code.empty() || code.front() == 0 || luau_load(script, "=tool", code.data(), code.size(), 0) != 0)
        return error("Luau source did not compile.");
    if (lua_pcall(script, 0, 1, 0) != 0)
        return error("Luau execution failed.");
    const auto value = Marshal{}.read(script, json_depth);
    QStringDecoder decoder{QStringDecoder::Utf8};
    const QString printed = decoder.decode(vm.printed);
    if (value.isUndefined() || decoder.hasError())
        return error("Return one bounded JSON value and print valid UTF-8. Cycles, sparse arrays, mixed keys and nonfinite numbers are unsupported.");
    return {{"result", value}, {"printed", printed}};
}

template<typename Transfer>
bool transfer(char *buffer, std::size_t count, Transfer syscall)
{
    while (count) {
        const auto size = syscall(buffer, count);
        if (size > 0) {
            buffer += size;
            count -= size;
        } else if (size == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

int worker()
{
    const auto receive = [](void *p, std::size_t n) { return read(STDIN_FILENO, p, n); };
    const auto send = [](const void *p, std::size_t n) { return write(STDOUT_FILENO, p, n); };
    char prefix[4];
    if (!transfer(prefix, sizeof(prefix), receive))
        return 2;
    const auto size = qFromBigEndian<quint32>(prefix);
    if (size == 0 || size > request_bytes)
        return 2;
    QByteArray bytes(qsizetype(size), Qt::Uninitialized);
    if (!transfer(bytes.data(), size, receive))
        return 2;
    const auto request = QJsonDocument::fromJson(bytes);
    if (!request.isObject())
        return 2;
    bytes = QJsonDocument(run(request.object())).toJson(QJsonDocument::Compact);
    if (std::size_t(bytes.size()) > output_bytes)
        return 4;
    qToBigEndian<quint32>(bytes.size(), prefix);
    return transfer(prefix, sizeof(prefix), send) && transfer(bytes.data(), bytes.size(), send) ? 0 : 2;
}

} // namespace
} // namespace gloriosus::tools::luau

int main(int argc, char **argv)
{
    using namespace gloriosus::tools::luau;
    if (!isolate() || !verifyIsolation())
        return 3;
    if (argc == 2 && std::strcmp(argv[1], "--self-test") == 0)
        return 0;
    if (argc != 1)
        return 2;
    return worker();
}
