/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The library that the client's .NET runtime loads as its profiler (coreclr.h). It asks the runtime for one thing, to
 * be told of each assembly before its code is used, and replaces the listed methods then.
 *
 * The runtime's interfaces are COM's: an object is a pointer to a table of functions. Only what is called here is
 * described, by its place in that table; the places never change once published. */
#include "coreclr.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "adapters/native/wire.h"
#include "core/text.h"
#include "crypto/aead.h"
#include "il.h"
#include "nap.h"
#include "text/adapters.h"

typedef int32_t hresult;
typedef uint32_t token;
typedef uint16_t wide; /* UTF-16 */
typedef struct {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
} guid;
typedef struct {
    void **slots;
} object;

/* A function by its place in an object's table. */
#define CALL(o, slot, ...) ((hresult (*)(void *, __VA_ARGS__))((object *)(o))->slots[slot])

enum { /* ICorProfilerInfo11 */
    INFO_SET_ENVIRONMENT = 100, INFO_SET_EVENT_MASK = 16, INFO_GET_MODULE_INFO = 20, INFO_GET_MODULE_METADATA = 21, INFO_GET_IL = 22,
    INFO_GET_IL_ALLOCATOR = 23, INFO_SET_IL = 24
};
enum { MALLOC_ALLOC = 3 };
enum { /* IMetaDataImport */
    IMPORT_CLOSE_ENUM = 3, IMPORT_FIND_TYPE = 9, IMPORT_ENUM_METHODS_NAMED = 19, IMPORT_METHOD_PROPS = 30
};
enum { /* IMetaDataEmit */
    EMIT_DEFINE_METHOD = 10, EMIT_DEFINE_TYPEREF = 12, EMIT_DEFINE_MEMBERREF = 14, EMIT_DEFINE_STRING = 28
};
enum { ASSEMBLY_EMIT_DEFINE_REF = 4 };
enum { CALLBACK_INITIALIZE = 3, CALLBACK_MODULE_ATTACHED = 17, CALLBACK_SLOTS = 128 };
enum { EVENTS_MODULE_LOADS = 0x4, OPEN_WRITE = 1 };
enum { METHOD_PRIVATE_STATIC = 0x0091 /* private, static, hide by signature */ };

static const guid IID_INFO11 = {0x06398876u, 0x8987, 0x4154, {0xB6, 0x21, 0x40, 0xA0, 0x0D, 0x6E, 0x4D, 0x04}};
static const guid IID_EMIT = {0xBA3FEE4Cu, 0xECB9, 0x4E41, {0x83, 0xB7, 0x18, 0x3F, 0xA4, 0x1C, 0xD8, 0x59}};
static const guid IID_IMPORT = {0x7DAC8207u, 0xD3AE, 0x4C75, {0x9B, 0x67, 0x92, 0x80, 0x1A, 0x49, 0x7D, 0x44}};
static const guid IID_ASSEMBLY_EMIT = {0x211EF15Bu, 0x5317, 0x4438, {0xB1, 0x96, 0xDE, 0xC8, 0x7B, 0x88, 0x76, 0x93}};

static object *info;
static oan_wire_settings settings;
static char own_dir[PATH_MAX];
static int to_launcher = -1;
static pthread_mutex_t pipe_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- the launcher -------------------------------------------------------- */

static int write_all(int fd, const void *data, size_t n)
{
    const char *p = data;
    while (n > 0) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int read_all(int fd, void *data, size_t n)
{
    char *p = data;
    while (n > 0) {
        ssize_t k = read(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static void tell(uint32_t type, const void *data, size_t n)
{
    uint32_t head[2];
    head[0] = type;
    head[1] = (uint32_t)n;
    (void)pthread_mutex_lock(&pipe_lock);
    if (to_launcher >= 0 && (write_all(to_launcher, head, sizeof head) != 0 || write_all(to_launcher, data, n) != 0)) {
        (void)close(to_launcher); /* the launcher is gone: the client goes on */
        to_launcher = -1;
    }
    (void)pthread_mutex_unlock(&pipe_lock);
}

void ocr_fail(const char *why)
{
    tell(OAN_F_FAILED, why, strlen(why));
    _exit(OAN_EXIT_ADAPTER); /* at once: no code of the client's runs any more */
}

static void fail_patch(const char *name)
{
    char why[300];
    (void)text_snprintf(why, sizeof why, T(adapters_fit_cannot_replace), name);
    ocr_fail(why);
}

/* The pipes' numbers are in the environment, nothing else is. */
static int read_settings(void)
{
    const char *e = getenv("OPENFSD_ADAPTER_PIPES");
    int in = -1, out = -1, ok = 0;
    uint32_t head[2];
    if (e != NULL && sscanf(e, "%d,%d", &in, &out) == 2 && in > 2 && out > 2) {
        (void)fcntl(in, F_SETFD, FD_CLOEXEC);
        (void)fcntl(out, F_SETFD, FD_CLOEXEC);
#ifdef F_SETNOSIGPIPE
        (void)fcntl(out, F_SETNOSIGPIPE, 1);
#endif
        to_launcher = out;
        if (read_all(in, head, sizeof head) == 0 && head[0] == OAN_F_SETTINGS && head[1] <= OAN_FRAME_MAX) {
            char *p = malloc(head[1] + 1u);
            if (p != NULL && read_all(in, p, head[1]) == 0)
                ok = oan_settings_get(slice_make(p, head[1]), &settings) == 0;
            if (p != NULL)
                crypto_wipe_mem(p, head[1]);
            free(p);
        }
        (void)close(in);
    }
    return ok ? 0 : -1;
}

/* ---- metadata ------------------------------------------------------------ */

/* UTF-8 as UTF-16. Its length, or -1. */
static int to_wide(wide *out, size_t cap, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t n = 0;
    while (*p != 0) {
        uint32_t c = *p++;
        int more = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
        if (more < 0)
            return -1;
        if (more > 0)
            c &= 0x3fu >> more;
        for (; more > 0; more--) {
            if ((*p & 0xc0) != 0x80)
                return -1;
            c = c << 6 | (*p++ & 0x3fu);
        }
        if (n + 3 > cap)
            return -1;
        if (c >= 0x10000u) {
            c -= 0x10000u;
            out[n++] = (wide)(0xd800u | c >> 10);
            out[n++] = (wide)(0xdc00u | (c & 0x3ffu));
        } else {
            out[n++] = (wide)c;
        }
    }
    if (n >= cap)
        return -1;
    out[n] = 0;
    return (int)n;
}

typedef struct {
    uintptr_t id;
    object *emit, *import, *assembly;
    token core;             /* the runtime's own library, as an assembly this one refers to */
    token glue, hooks;      /* the adapter's, 0 until needed */
} module;

static object *query(object *from, const guid *what)
{
    void *o = NULL;
    return CALL(from, 0, const guid *, void **)(from, what, &o) >= 0 ? o : NULL;
}

static void release(object *o)
{
    if (o != NULL)
        (void)((uint32_t (*)(void *))o->slots[2])(o);
}

static int module_open(module *m, uintptr_t id)
{
    void *o = NULL;
    memset(m, 0, sizeof *m);
    m->id = id;
    if (CALL(info, INFO_GET_MODULE_METADATA, uintptr_t, uint32_t, const guid *, void **)(info, id, OPEN_WRITE, &IID_EMIT, &o) < 0 ||
        o == NULL)
        return -1;
    m->emit = o;
    m->import = query(m->emit, &IID_IMPORT);
    m->assembly = query(m->emit, &IID_ASSEMBLY_EMIT);
    return m->import != NULL && m->assembly != NULL ? 0 : -1;
}

static void module_close(module *m)
{
    release(m->assembly);
    release(m->import);
    release(m->emit);
}

typedef struct { /* ASSEMBLYMETADATA */
    uint16_t major, minor, build, revision;
    wide *locale;
    uint32_t nlocale;
    void *processors;
    uint32_t nprocessors;
    void *systems;
    uint32_t nsystems;
} assembly_version;

static token assembly_ref(module *m, const char *name, int major, const uint8_t *key, uint32_t nkey)
{
    assembly_version v;
    wide w[200];
    token t = 0;
    memset(&v, 0, sizeof v);
    v.major = (uint16_t)major;
    if (to_wide(w, 200, name) < 0 ||
        CALL(m->assembly, ASSEMBLY_EMIT_DEFINE_REF, const void *, uint32_t, const wide *, const assembly_version *,
             const void *, uint32_t, uint32_t, token *)(m->assembly, key, nkey, w, &v, NULL, 0, 0, &t) < 0)
        return 0;
    return t;
}

static token type_ref(module *m, token scope, const char *name)
{
    wide w[300];
    token t = 0;
    if (scope == 0 || to_wide(w, 300, name) < 0 ||
        CALL(m->emit, EMIT_DEFINE_TYPEREF, token, const wide *, token *)(m->emit, scope, w, &t) < 0)
        return 0;
    return t;
}

static token member_ref(module *m, token type, const char *name, const buf *sig)
{
    wide w[200];
    token t = 0;
    if (type == 0 || sig->err || to_wide(w, 200, name) < 0 ||
        CALL(m->emit, EMIT_DEFINE_MEMBERREF, token, const wide *, const uint8_t *, uint32_t, token *)(
            m->emit, type, w, (const uint8_t *)sig->p, (uint32_t)sig->len, &t) < 0)
        return 0;
    return t;
}

static token core_type(module *m, const char *name)
{
    static const uint8_t key[8] = {0x7c, 0xec, 0x85, 0xd7, 0xbe, 0xa7, 0x79, 0x8e};
    if (m->core == 0)
        m->core = assembly_ref(m, "System.Private.CoreLib", 10, key, sizeof key);
    return type_ref(m, m->core, name);
}

static token hook_ref(module *m, const char *name, const buf *sig)
{
    if (m->hooks == 0) {
        m->glue = assembly_ref(m, ocr_client_patches.assembly, 0, NULL, 0);
        m->hooks = type_ref(m, m->glue, ocr_client_patches.hooks);
    }
    return member_ref(m, m->hooks, name, sig);
}

typedef struct {
    token type, method;
    const uint8_t *sig;
    uint32_t nsig;
    int args, has_this, is_void; /* args with `this` */
} found;

/* The one method of that name with so many arguments (-1: any). */
static int find_method(module *m, const char *type, const char *name, int args, found *f)
{
    wide w[400];
    void *e = NULL;
    token list[32];
    uint32_t n = 0, i;
    int hits = 0;
    memset(f, 0, sizeof *f);
    if (to_wide(w, 400, type) < 0 || CALL(m->import, IMPORT_FIND_TYPE, const wide *, token, token *)(m->import, w, 0, &f->type) < 0 ||
        to_wide(w, 400, name) < 0 ||
        CALL(m->import, IMPORT_ENUM_METHODS_NAMED, void **, token, const wide *, token *, uint32_t, uint32_t *)(
            m->import, &e, f->type, w, list, 32, &n) < 0)
        return -1;
    for (i = 0; i < n; i++) {
        const uint8_t *sig = NULL;
        uint32_t nsig = 0;
        int count, has_this = 0, is_void = 0;
        if (CALL(m->import, IMPORT_METHOD_PROPS, token, token *, wide *, uint32_t, uint32_t *, uint32_t *, const uint8_t **,
                 uint32_t *, uint32_t *, uint32_t *)(m->import, list[i], NULL, NULL, 0, NULL, NULL, &sig, &nsig, NULL, NULL) < 0)
            continue;
        count = ocr_sig_args(sig, nsig, &has_this, &is_void);
        if (count < 0 || (args >= 0 && count - has_this != args))
            continue;
        f->method = list[i];
        f->sig = sig;
        f->nsig = nsig;
        f->args = count;
        f->has_this = has_this;
        f->is_void = is_void;
        hits++;
    }
    if (e != NULL)
        ((void (*)(void *, void *))m->import->slots[IMPORT_CLOSE_ENUM])(m->import, e);
    return hits == 1 ? 0 : -1;
}

static int set_body(module *m, token method, const void *il, size_t n)
{
    void *a = NULL, *p;
    int ok = 0;
    if (CALL(info, INFO_GET_IL_ALLOCATOR, uintptr_t, void **)(info, m->id, &a) < 0 || a == NULL)
        return -1;
    p = ((void *(*)(void *, uint32_t))((object *)a)->slots[MALLOC_ALLOC])(a, (uint32_t)n);
    if (p != NULL) {
        memcpy(p, il, n);
        ok = CALL(info, INFO_SET_IL, uintptr_t, token, const void *)(info, m->id, method, p) >= 0;
    }
    release(a);
    return ok ? 0 : -1;
}

/* ---- replacing ----------------------------------------------------------- */

static int patch(module *m, const ocr_patch *p)
{
    found f;
    buf sig, il;
    token base = 0, to;
    int r = -1;
    buf_init(&sig, 1024);
    buf_init(&il, 1024);
    if (find_method(m, p->type, p->method, p->args, &f) != 0)
        goto out;
    if (strcmp(p->method, ".ctor") == 0) { /* of a class without a base class of its own */
        buf_put(&sig, "\x20\x00\x01", 3);  /* instance void () */
        if ((base = member_ref(m, core_type(m, "System.Object"), ".ctor", &sig)) == 0)
            goto out;
        buf_reset(&sig);
    }
    if (ocr_sig_static(&sig, f.sig, f.nsig) != 0 || (to = hook_ref(m, p->glue, &sig)) == 0 ||
        ocr_body_forward(&il, f.args, base, to) != 0)
        goto out;
    r = set_body(m, f.method, il.p, il.len);
out:
    buf_free(&sig);
    buf_free(&il);
    return r;
}

static token define_method(module *m, token type, const char *name, const void *sig, size_t nsig)
{
    wide w[64];
    token t = 0;
    if (to_wide(w, 64, name) < 0 ||
        CALL(m->emit, EMIT_DEFINE_METHOD, token, const wide *, uint32_t, const uint8_t *, uint32_t, uint32_t, uint32_t,
             token *)(m->emit, type, w, METHOD_PRIVATE_STATIC, sig, (uint32_t)nsig, 0, 0, &t) < 0)
        return 0;
    return t;
}

/* The entry point's code moves to a new method. In its place: load the glue, start it, then call that method. The
 * start is in a method of its own, because the runtime looks up what a method calls before it runs any of it, and
 * the glue is not loaded by then. */
static int patch_entry(module *m, const ocr_client *c)
{
    static const uint8_t void_static[] = {0x00, 0x00, 0x01};
    found f;
    buf sig, il;
    wide path[PATH_MAX + 200];
    char file[PATH_MAX + 200];
    const uint8_t *old = NULL;
    uint32_t nold = 0;
    token context, get_default, load, text = 0, hook, start, moved;
    int n, r = -1;
    buf_init(&sig, 1024);
    buf_init(&il, 1024);
    if (find_method(m, c->type, c->method, -1, &f) != 0 || f.has_this ||
        CALL(info, INFO_GET_IL, uintptr_t, token, const uint8_t **, uint32_t *)(info, m->id, f.method, &old, &nold) < 0 ||
        nold == 0)
        goto out;
    context = core_type(m, "System.Runtime.Loader.AssemblyLoadContext");
    buf_put(&sig, "\x00\x00", 2);
    if (ocr_sig_class(&sig, context) != 0 || (get_default = member_ref(m, context, "get_Default", &sig)) == 0)
        goto out;
    buf_reset(&sig);
    buf_put(&sig, "\x20\x01", 2);
    if (ocr_sig_class(&sig, core_type(m, "System.Reflection.Assembly")) != 0)
        goto out;
    buf_putc(&sig, 0x0e); /* string */
    if ((load = member_ref(m, context, "LoadFromAssemblyPath", &sig)) == 0)
        goto out;
    (void)snprintf(file, sizeof file, "%s/%s.dll", own_dir, c->assembly);
    if ((n = to_wide(path, sizeof path / sizeof path[0], file)) < 0 ||
        CALL(m->emit, EMIT_DEFINE_STRING, const wide *, uint32_t, token *)(m->emit, path, (uint32_t)n, &text) < 0)
        goto out;
    buf_reset(&sig);
    buf_put(&sig, void_static, sizeof void_static);
    if ((hook = hook_ref(m, c->start, &sig)) == 0 ||
        (start = define_method(m, f.type, "openfsd_start", void_static, sizeof void_static)) == 0 ||
        (moved = define_method(m, f.type, "openfsd_main", f.sig, f.nsig)) == 0 || set_body(m, moved, old, nold) != 0 ||
        ocr_body_forward(&il, 0, 0, hook) != 0 || set_body(m, start, il.p, il.len) != 0)
        goto out;
    buf_reset(&il);
    if (ocr_body_entry(&il, f.args, get_default, text, load, start, moved) != 0)
        goto out;
    r = set_body(m, f.method, il.p, il.len);
out:
    buf_free(&sig);
    buf_free(&il);
    return r;
}

/* The file's name, from what the runtime calls the module. */
static int module_name(uintptr_t id, char *out, size_t cap)
{
    wide w[PATH_MAX];
    const void *base;
    uint32_t n = 0, i, from = 0;
    uintptr_t assembly;
    if (CALL(info, INFO_GET_MODULE_INFO, uintptr_t, const void **, uint32_t, uint32_t *, wide *, uintptr_t *)(
            info, id, &base, PATH_MAX, &n, w, &assembly) < 0 || n == 0 || n > PATH_MAX)
        return -1;
    for (i = 0; i < n; i++)
        if (w[i] == '/')
            from = i + 1u;
    for (i = from; i < n && w[i] != 0; i++) {
        if (i - from + 1u >= cap || w[i] > 0x7e)
            return -1;
        out[i - from] = (char)w[i];
    }
    out[i - from] = '\0';
    return 0;
}

static hresult module_attached(void *self, uintptr_t id, uintptr_t assembly)
{
    const ocr_client *c = &ocr_client_patches;
    char name[200];
    module m;
    size_t i;
    int opened = 0;
    (void)self;
    (void)assembly;
    if (module_name(id, name, sizeof name) != 0)
        return 0;
    if (strcmp(name, c->module) == 0) {
        if (module_open(&m, id) != 0 || patch_entry(&m, c) != 0)
            fail_patch("start");
        opened = 1;
    }
    for (i = 0; i < c->npatches; i++) {
        if (strcmp(name, c->patches[i].module) != 0)
            continue;
        if (!opened && module_open(&m, id) != 0)
            fail_patch(c->patches[i].name);
        opened = 1;
        if (patch(&m, &c->patches[i]) != 0)
            fail_patch(c->patches[i].name);
    }
    if (opened)
        module_close(&m);
    return 0;
}

/* ---- what the runtime calls ---------------------------------------------- */

/* The programs that the client starts get neither the runtime's settings for this library nor the pipes' numbers. The
 * runtime has a copy of the environment by now, which is the one that they get. */
static int clean_environment(void)
{
    static const char *const ours[] = {"CORECLR_ENABLE_PROFILING", "CORECLR_PROFILER", "CORECLR_PROFILER_PATH",
                                       "OPENFSD_ADAPTER_PIPES"};
    wide w[64];
    size_t i;
    for (i = 0; i < sizeof ours / sizeof ours[0]; i++) {
        (void)unsetenv(ours[i]);
        if (to_wide(w, 64, ours[i]) < 0 || CALL(info, INFO_SET_ENVIRONMENT, const wide *, const wide *)(info, w, NULL) < 0)
            return -1;
    }
    return 0;
}

static hresult initialize(void *self, object *unknown)
{
    Dl_info here;
    char *slash;
    (void)self;
    if (read_settings() != 0) {
        ocr_fail(T(adapters_fit_no_settings));
    }
    if (settings.language[0] != '\0')
        text_lang_set(text_lang_find(settings.language));
    if (dladdr((const void *)&ocr_client_patches, &here) == 0 || here.dli_fname == NULL ||
        realpath(here.dli_fname, own_dir) == NULL || (slash = strrchr(own_dir, '/')) == NULL)
        ocr_fail(T(adapters_fit_no_start));
    else
        *slash = '\0';
    info = query(unknown, &IID_INFO11);
    if (info == NULL || clean_environment() != 0 || CALL(info, INFO_SET_EVENT_MASK, uint32_t)(info, EVENTS_MODULE_LOADS) < 0)
        ocr_fail(T(adapters_fit_no_start));
    return 0;
}

static hresult nothing(void) { return 0; }
static uint32_t one(void *self)
{
    (void)self;
    return 1;
}
static hresult itself(void *self, const guid *what, void **out)
{
    (void)what;
    *out = self;
    return 0;
}

static void *callback_slots[CALLBACK_SLOTS];
static object callback = {callback_slots};

static hresult create(void *self, void *outer, const guid *what, void **out)
{
    (void)self;
    (void)outer;
    (void)what;
    *out = &callback;
    return 0;
}

static void *factory_slots[5];
static object factory = {factory_slots};

OCR_API hresult DllGetClassObject(const guid *class_id, const guid *what, void **out);
OCR_API hresult DllGetClassObject(const guid *class_id, const guid *what, void **out)
{
    size_t i;
    (void)class_id;
    (void)what;
    for (i = 0; i < CALLBACK_SLOTS; i++)
        callback_slots[i] = (void *)nothing;
    callback_slots[0] = factory_slots[0] = (void *)itself;
    callback_slots[1] = callback_slots[2] = factory_slots[1] = factory_slots[2] = (void *)one;
    callback_slots[CALLBACK_INITIALIZE] = (void *)initialize;
    callback_slots[CALLBACK_MODULE_ATTACHED] = (void *)module_attached;
    factory_slots[3] = (void *)create;
    factory_slots[4] = (void *)nothing;
    *out = &factory;
    return 0;
}

OCR_API hresult DllCanUnloadNow(void);
OCR_API hresult DllCanUnloadNow(void) { return 1; }

/* ---- what the glue calls ------------------------------------------------- */

const char *ocr_text(int which)
{
    switch (which) {
    case OCR_JOIN: return settings.join;
    case OCR_CLIENT_DIR: return settings.client_dir;
    case OCR_STATE_DIR: return settings.state_dir;
    case OCR_VERSION: return settings.version;
    case OCR_NAME: return settings.name;
    case OCR_NETWORK: return settings.network;
    case OCR_P2P_GROUP: return settings.p2p_group;
    case OCR_PASSWORD: return settings.password;
    case OCR_VOICE: return settings.voice;
    case OCR_LANGUAGE: return settings.language;
    case OCR_OWN_DIR: return own_dir;
    default: return "";
    }
}

uint32_t ocr_number(int which)
{
    switch (which) {
    case OCR_P2P: return (uint32_t)settings.p2p;
    case OCR_HOLD_S: return (uint32_t)settings.hold_s;
    case OCR_CID: return settings.cid;
    case OCR_LANGUAGE_CHOSEN: return (uint32_t)settings.language_chosen;
    default: return 0;
    }
}

void ocr_forget_password(void) { crypto_wipe_mem(settings.password, sizeof settings.password); }
void ocr_ready(void)
{
    (void)ocr_no_nap();
    tell(OAN_F_READY, "", 0);
}
void ocr_disabled(const char *why) { tell(OAN_F_DISABLED, why, strlen(why)); }

void ocr_status(const oa_status *s, const oa_voice_status *v, int client_connected)
{
    oan_status st;
    oan_status_from(&st, s, v);
    st.attached = 1;
    st.client_connected = client_connected != 0;
    tell(OAN_F_STATUS, &st, sizeof st);
}
