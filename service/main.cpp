// SPDX-License-Identifier: Apache-2.0
//
// odin-paramd: the parameter service. It reads the definitions, owns the
// file of stored values and is the only process that writes it. On ubus it
// is the object "odin.param":
//
//   list  {component?, reveal?}        all parameters with their values
//   get   {name, component?, reveal?}  one parameter
//   set   {name, value, component?}    check, store, announce
//   reset {name, component?}           back to the default
//
// The value of a secret parameter is left out unless "reveal" is true.
// Every change is announced as the ubus event "odin.param.<NAME>", so a
// listener can take one parameter, a prefix ("odin.param.WIFI_*") or all
// ("odin.param.*").

#include "odin/param.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include <libubox/blobmsg.h>
#include <libubox/uloop.h>
#include <libubus.h>
}

using namespace odin::param;

namespace {

Schema g_schema;
Store g_store(g_schema);
std::string g_store_path = "/data/odin/params.json";
blob_buf g_buf;

enum { A_NAME, A_COMPONENT, A_VALUE, A_REVEAL, A_COUNT };

const blobmsg_policy kPolicy[A_COUNT] = {
    {"name", BLOBMSG_TYPE_STRING},
    {"component", BLOBMSG_TYPE_INT32},
    {"value", BLOBMSG_TYPE_UNSPEC},
    {"reveal", BLOBMSG_TYPE_BOOL},
};

void add_value(blob_buf *buf, const char *key, const Value &value)
{
    struct Visitor {
        blob_buf *buf;
        const char *key;
        void operator()(std::int64_t v) const
        {
            if (v >= std::numeric_limits<std::int32_t>::min() && v <= std::numeric_limits<std::int32_t>::max())
                blobmsg_add_u32(buf, key, static_cast<std::uint32_t>(v));
            else
                blobmsg_add_u64(buf, key, static_cast<std::uint64_t>(v));
        }
        void operator()(std::uint64_t v) const
        {
            // ubus integers are signed; what does not fit goes as decimal text.
            if (v <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                (*this)(static_cast<std::int64_t>(v));
            else
                blobmsg_add_string(buf, key, std::to_string(v).c_str());
        }
        void operator()(float v) const { blobmsg_add_double(buf, key, v); }
        void operator()(double v) const { blobmsg_add_double(buf, key, v); }
        void operator()(const std::string &v) const { blobmsg_add_string(buf, key, v.c_str()); }
    };
    std::visit(Visitor{buf, key}, value);
}

bool to_input(blob_attr *attr, Input &in)
{
    switch (blobmsg_type(attr)) {
    case BLOBMSG_TYPE_INT16:
        in = static_cast<std::int64_t>(static_cast<std::int16_t>(blobmsg_get_u16(attr)));
        return true;
    case BLOBMSG_TYPE_INT32:
        in = static_cast<std::int64_t>(static_cast<std::int32_t>(blobmsg_get_u32(attr)));
        return true;
    case BLOBMSG_TYPE_INT64:
        in = static_cast<std::int64_t>(blobmsg_get_u64(attr));
        return true;
    case BLOBMSG_TYPE_DOUBLE:
        in = blobmsg_get_double(attr);
        return true;
    case BLOBMSG_TYPE_STRING:
        in = std::string(blobmsg_get_string(attr));
        return true;
    default:
        return false;
    }
}

void add_param(blob_buf *buf, const Definition &def, bool reveal)
{
    blobmsg_add_string(buf, "name", def.name.c_str());
    blobmsg_add_u32(buf, "component", def.component);
    blobmsg_add_string(buf, "type", type_name(def.type));
    if (!def.secret || reveal)
        add_value(buf, "value", *g_store.get(def.name, def.component));
    blobmsg_add_u8(buf, "default", g_store.is_default(def.name, def.component));
    if (def.secret)
        blobmsg_add_u8(buf, "secret", 1);
    if (def.read_only)
        blobmsg_add_u8(buf, "read_only", 1);
    if (def.reboot_required)
        blobmsg_add_u8(buf, "reboot_required", 1);
    if (!def.owner.empty())
        blobmsg_add_string(buf, "owner", def.owner.c_str());
}

int status_of(Error e)
{
    switch (e) {
    case Error::Ok: return UBUS_STATUS_OK;
    case Error::UnknownParam: return UBUS_STATUS_NOT_FOUND;
    case Error::ReadOnly: return UBUS_STATUS_PERMISSION_DENIED;
    default: return UBUS_STATUS_INVALID_ARGUMENT;
    }
}

int reply_error(ubus_context *ctx, ubus_request_data *req, Error e)
{
    blob_buf_init(&g_buf, 0);
    blobmsg_add_string(&g_buf, "error", error_text(e));
    ubus_send_reply(ctx, req, g_buf.head);
    return status_of(e);
}

// The component of a request: 1 if not given, 0 if it is not a valid id.
std::uint8_t component_of(blob_attr **tb)
{
    if (!tb[A_COMPONENT])
        return kAutopilot;
    std::uint32_t c = blobmsg_get_u32(tb[A_COMPONENT]);
    return c >= 1 && c <= 255 ? static_cast<std::uint8_t>(c) : 0;
}

bool save()
{
    std::string problem;
    if (g_store.save(g_store_path, problem))
        return true;
    std::fprintf(stderr, "odin-paramd: cannot save: %s\n", problem.c_str());
    return false;
}

void announce(ubus_context *ctx, const Definition &def)
{
    static blob_buf event;
    blob_buf_init(&event, 0);
    add_param(&event, def, false);
    ubus_send_event(ctx, ("odin.param." + def.name).c_str(), event.head);
}

int handle_list(ubus_context *ctx, ubus_object *, ubus_request_data *req, const char *, blob_attr *msg)
{
    blob_attr *tb[A_COUNT];
    blobmsg_parse(kPolicy, A_COUNT, tb, blob_data(msg), blob_len(msg));
    bool reveal = tb[A_REVEAL] && blobmsg_get_bool(tb[A_REVEAL]);
    std::uint8_t component = tb[A_COMPONENT] ? component_of(tb) : 0;
    if (tb[A_COMPONENT] && !component)
        return UBUS_STATUS_INVALID_ARGUMENT;

    blob_buf_init(&g_buf, 0);
    void *array = blobmsg_open_array(&g_buf, "params");
    for (const Definition &def : g_schema.all()) {
        if (component && def.component != component)
            continue;
        void *table = blobmsg_open_table(&g_buf, nullptr);
        add_param(&g_buf, def, reveal);
        blobmsg_close_table(&g_buf, table);
    }
    blobmsg_close_array(&g_buf, array);
    ubus_send_reply(ctx, req, g_buf.head);
    return UBUS_STATUS_OK;
}

int handle_get(ubus_context *ctx, ubus_object *, ubus_request_data *req, const char *, blob_attr *msg)
{
    blob_attr *tb[A_COUNT];
    blobmsg_parse(kPolicy, A_COUNT, tb, blob_data(msg), blob_len(msg));
    std::uint8_t component = component_of(tb);
    if (!tb[A_NAME] || !component)
        return UBUS_STATUS_INVALID_ARGUMENT;
    const Definition *def = g_schema.find(blobmsg_get_string(tb[A_NAME]), component);
    if (!def)
        return reply_error(ctx, req, Error::UnknownParam);
    blob_buf_init(&g_buf, 0);
    add_param(&g_buf, *def, tb[A_REVEAL] && blobmsg_get_bool(tb[A_REVEAL]));
    ubus_send_reply(ctx, req, g_buf.head);
    return UBUS_STATUS_OK;
}

int finish_change(ubus_context *ctx, ubus_request_data *req, const Definition &def, bool changed)
{
    // Saved even when the value in force is the same: the stored entry may
    // have gone (a value set back to its default) or been replaced.
    if (!save())
        return UBUS_STATUS_UNKNOWN_ERROR;
    if (changed)
        announce(ctx, def);
    blob_buf_init(&g_buf, 0);
    blobmsg_add_u8(&g_buf, "changed", changed);
    blobmsg_add_u8(&g_buf, "reboot_required", changed && def.reboot_required);
    ubus_send_reply(ctx, req, g_buf.head);
    return UBUS_STATUS_OK;
}

int handle_set(ubus_context *ctx, ubus_object *, ubus_request_data *req, const char *, blob_attr *msg)
{
    blob_attr *tb[A_COUNT];
    blobmsg_parse(kPolicy, A_COUNT, tb, blob_data(msg), blob_len(msg));
    std::uint8_t component = component_of(tb);
    if (!tb[A_NAME] || !tb[A_VALUE] || !component)
        return UBUS_STATUS_INVALID_ARGUMENT;
    const char *name = blobmsg_get_string(tb[A_NAME]);
    Input in;
    if (!to_input(tb[A_VALUE], in))
        return reply_error(ctx, req, Error::WrongType);
    bool changed = false;
    if (Error e = g_store.set(name, in, component, &changed); e != Error::Ok)
        return reply_error(ctx, req, e);
    return finish_change(ctx, req, *g_schema.find(name, component), changed);
}

int handle_reset(ubus_context *ctx, ubus_object *, ubus_request_data *req, const char *, blob_attr *msg)
{
    blob_attr *tb[A_COUNT];
    blobmsg_parse(kPolicy, A_COUNT, tb, blob_data(msg), blob_len(msg));
    std::uint8_t component = component_of(tb);
    if (!tb[A_NAME] || !component)
        return UBUS_STATUS_INVALID_ARGUMENT;
    const char *name = blobmsg_get_string(tb[A_NAME]);
    bool changed = false;
    if (Error e = g_store.reset(name, component, &changed); e != Error::Ok)
        return reply_error(ctx, req, e);
    return finish_change(ctx, req, *g_schema.find(name, component), changed);
}

// What each method advertises on the bus. The handlers parse with kPolicy.
const blobmsg_policy kListArgs[] = {kPolicy[A_COMPONENT], kPolicy[A_REVEAL]};
const blobmsg_policy kGetArgs[] = {kPolicy[A_NAME], kPolicy[A_COMPONENT], kPolicy[A_REVEAL]};
const blobmsg_policy kSetArgs[] = {kPolicy[A_NAME], kPolicy[A_VALUE], kPolicy[A_COMPONENT]};
const blobmsg_policy kResetArgs[] = {kPolicy[A_NAME], kPolicy[A_COMPONENT]};

template <std::size_t N>
ubus_method make_method(const char *name, ubus_handler_t handler, const blobmsg_policy (&args)[N])
{
    ubus_method m{};
    m.name = name;
    m.handler = handler;
    m.policy = args;
    m.n_policy = static_cast<int>(N);
    return m;
}

void make_parent_dir(const std::string &path)
{
    for (std::size_t i = 1; i < path.size(); i++) {
        if (path[i] == '/')
            ::mkdir(path.substr(0, i).c_str(), 0755);
    }
}

}  // namespace

int main(int argc, char **argv)
{
    std::string dir = "/usr/share/odin/params.d";
    const char *socket = nullptr;
    int opt;
    while ((opt = ::getopt(argc, argv, "d:f:s:")) != -1) {
        switch (opt) {
        case 'd': dir = optarg; break;
        case 'f': g_store_path = optarg; break;
        case 's': socket = optarg; break;
        default:
            std::fprintf(stderr, "usage: %s [-d definitions-dir] [-f store-file] [-s ubus-socket]\n", argv[0]);
            return 2;
        }
    }

    // A bad definition file or stored value is reported and left out; the
    // service still starts with what is good.
    std::vector<std::string> problems;
    g_schema.load_dir(dir, problems);
    make_parent_dir(g_store_path);
    bool loaded = g_store.load(g_store_path, problems);
    for (const std::string &p : problems)
        std::fprintf(stderr, "odin-paramd: %s\n", p.c_str());
    if (!loaded) {
        // Neither the file nor its backup can be read. Start from defaults,
        // but set the broken file aside so a later save does not destroy it.
        std::string aside = g_store_path + ".broken";
        ::rename(g_store_path.c_str(), aside.c_str());
        std::fprintf(stderr, "odin-paramd: stored values unusable, moved to %s; using defaults\n", aside.c_str());
        problems.clear();
        g_store.load(g_store_path, problems);
    }
    std::fprintf(stderr, "odin-paramd: %zu parameter(s) defined\n", g_schema.all().size());

    uloop_init();
    ubus_context *ctx = ubus_connect(socket);
    if (!ctx) {
        std::fprintf(stderr, "odin-paramd: cannot connect to ubus\n");
        return 1;
    }
    ubus_add_uloop(ctx);

    static ubus_method methods[] = {
        make_method("list", handle_list, kListArgs),
        make_method("get", handle_get, kGetArgs),
        make_method("set", handle_set, kSetArgs),
        make_method("reset", handle_reset, kResetArgs),
    };
    static ubus_object_type type{};
    type.name = "odin.param";
    type.methods = methods;
    type.n_methods = static_cast<int>(std::size(methods));
    static ubus_object object{};
    object.name = "odin.param";
    object.type = &type;
    object.methods = methods;
    object.n_methods = static_cast<int>(std::size(methods));

    if (int ret = ubus_add_object(ctx, &object); ret) {
        std::fprintf(stderr, "odin-paramd: cannot add the ubus object: %s\n", ubus_strerror(ret));
        return 1;
    }

    uloop_run();
    ubus_free(ctx);
    uloop_done();
    return 0;
}
