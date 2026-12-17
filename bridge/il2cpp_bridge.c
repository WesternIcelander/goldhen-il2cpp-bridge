#include "bridge/il2cpp_bridge.h"

#include <orbis/libkernel.h>
#include <strings.h>
#include <string.h>

#include "bridge/hook.h"
#include "log.h"

Il2CppApi il2cpp;
Il2CppModule il2cpp_module;

// The file is Il2CppUserAssemblies.prx in the base game and Il2cppUserAssemblies.prx in the patch.
static bool is_il2cpp_module_name(const char *name)
{
    return strcasecmp(name, "Il2CppUserAssemblies.prx") == 0 ||
           strcasecmp(name, "Il2CppUserAssemblies") == 0;
}

static bool find_module(void)
{
    OrbisKernelModule handles[256];
    size_t count = 0;
    // size = capacity in entries; available = number of loaded modules.
    if (sceKernelGetModuleList(handles, 256, &count) != 0)
        return false;
    if (count > 256)
        count = 256;

    for (size_t i = 0; i < count; i++) {
        OrbisKernelModuleInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelGetModuleInfo(handles[i], &info) != 0)
            continue;
        if (!is_il2cpp_module_name(info.name))
            continue;
        il2cpp_module.handle = handles[i];
        il2cpp_module.base = (uintptr_t)info.segmentInfo[0].address;
        il2cpp_module.code_size = info.segmentInfo[0].size;
        strncpy(il2cpp_module.name, info.name, sizeof(il2cpp_module.name) - 1);
        return true;
    }
    return false;
}

bool bridge_wait_for_module(uint32_t timeout_ms)
{
    // Poll fast: il2cpp_init must be hooked before the player calls it.
    for (uint32_t waited = 0; waited <= timeout_ms; waited += 1) {
        if (find_module()) {
            LOG("module %s handle=%d base=0x%lx code_size=0x%x (after ~%u ms)", il2cpp_module.name,
                il2cpp_module.handle, (unsigned long)il2cpp_module.base, il2cpp_module.code_size, waited);
            return true;
        }
        sceKernelUsleep(1000);
    }
    LOG("timed out after %u ms waiting for the IL2CPP module", timeout_ms);
    return false;
}

#define RESOLVE(field, sym)                                                            \
    do {                                                                               \
        void *p_ = NULL;                                                               \
        if (sceKernelDlsym(il2cpp_module.handle, sym, &p_) != 0 || !p_) {              \
            LOG("dlsym %s failed", sym);                                               \
            failed++;                                                                  \
        }                                                                              \
        *(void **)&il2cpp.field = p_;                                                  \
    } while (0)

int bridge_resolve_api(void)
{
    int failed = 0;
    RESOLVE(domain_get, "il2cpp_domain_get");
    RESOLVE(domain_get_assemblies, "il2cpp_domain_get_assemblies");
    RESOLVE(assembly_get_image, "il2cpp_assembly_get_image");
    RESOLVE(image_get_name, "il2cpp_image_get_name");
    RESOLVE(get_corlib, "il2cpp_get_corlib");
    RESOLVE(class_from_name, "il2cpp_class_from_name");
    RESOLVE(class_get_method_from_name, "il2cpp_class_get_method_from_name");
    RESOLVE(thread_attach, "il2cpp_thread_attach");
    RESOLVE(string_new, "il2cpp_string_new");
    RESOLVE(array_new, "il2cpp_array_new");
    RESOLVE(array_length, "il2cpp_array_length");
    RESOLVE(string_chars, "il2cpp_string_chars");
    RESOLVE(string_length, "il2cpp_string_length");
    RESOLVE(class_get_name, "il2cpp_class_get_name");
    RESOLVE(add_internal_call, "il2cpp_add_internal_call");
    RESOLVE(resolve_icall, "il2cpp_resolve_icall");
    RESOLVE(class_get_type, "il2cpp_class_get_type");
    RESOLVE(type_get_object, "il2cpp_type_get_object");
    RESOLVE(class_is_assignable_from, "il2cpp_class_is_assignable_from");
    RESOLVE(class_get_methods, "il2cpp_class_get_methods");
    RESOLVE(gchandle_new, "il2cpp_gchandle_new");
    RESOLVE(gchandle_get_target, "il2cpp_gchandle_get_target");
    RESOLVE(gchandle_free, "il2cpp_gchandle_free");
    RESOLVE(object_new, "il2cpp_object_new");
    RESOLVE(runtime_invoke, "il2cpp_runtime_invoke");
    RESOLVE(format_exception, "il2cpp_format_exception");
    RESOLVE(class_get_field_from_name, "il2cpp_class_get_field_from_name");
    RESOLVE(field_static_get_value, "il2cpp_field_static_get_value");
    RESOLVE(object_unbox, "il2cpp_object_unbox");
    RESOLVE(field_get_type, "il2cpp_field_get_type");
    RESOLVE(class_from_type, "il2cpp_class_from_type");
    RESOLVE(runtime_class_init, "il2cpp_runtime_class_init");
    if (sceKernelDlsym(il2cpp_module.handle, "il2cpp_gc_wbarrier_set_field", (void **)&il2cpp.gc_wbarrier_set_field) != 0)
        il2cpp.gc_wbarrier_set_field = NULL;
    LOG("il2cpp API resolved, %d failed (il2cpp_domain_get=%p)", failed, (void *)il2cpp.domain_get);
    return failed;
}

// --- Runtime-ready detection -------------------------------------------------------------
// il2cpp_get_corlib() turns non-null *during* il2cpp_init, so polling it races with init
// (calling domain_get/thread_attach mid-init crashed the game). Instead, hook il2cpp_init and
// il2cpp_init_utf16: the ready callback then runs on the game's main thread right after init
// returns, before any managed code.

typedef int (*il2cpp_init_fn)(const void *domain_name);
static il2cpp_init_fn orig_init, orig_init_utf16;
static bridge_ready_fn g_ready_cb;
static volatile int g_ready_started; // guards against both init hooks firing
static volatile int g_ready;         // set only after the callback has finished

static void run_ready(const char *how)
{
    if (__sync_lock_test_and_set(&g_ready_started, 1))
        return;
    LOG("IL2CPP runtime ready (%s), corlib=%p", how, (void *)il2cpp.get_corlib());
    if (g_ready_cb)
        g_ready_cb();
    __sync_synchronize();
    g_ready = 1;
}

static int hook_il2cpp_init(const void *name)
{
    int r = orig_init(name);
    run_ready("il2cpp_init returned");
    return r;
}

static int hook_il2cpp_init_utf16(const void *name)
{
    int r = orig_init_utf16(name);
    run_ready("il2cpp_init_utf16 returned");
    return r;
}

static void log_bytes(const char *what, uintptr_t p)
{
    const uint8_t *b = (const uint8_t *)p;
    LOG("%s at %p (rva 0x%lx): %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
        "%02x %02x %02x %02x",
        what, (void *)p, (unsigned long)bridge_rva(p), b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9],
        b[10], b[11], b[12], b[13], b[14], b[15], b[16], b[17], b[18], b[19]);
}

bool bridge_start(uint32_t timeout_ms, bridge_ready_fn on_ready)
{
    g_ready_cb = on_ready;
    if (!bridge_wait_for_module(timeout_ms))
        return false;
    if (bridge_resolve_api() != 0)
        return false;

    void *init = NULL, *init16 = NULL;
    sceKernelDlsym(il2cpp_module.handle, "il2cpp_init", &init);
    sceKernelDlsym(il2cpp_module.handle, "il2cpp_init_utf16", &init16);

    if (il2cpp.get_corlib()) {
        // Too late to hook init: it already ran (or is running). Give it time to finish.
        LOG("il2cpp_init already started; falling back to a 2 s delay");
        sceKernelUsleep(2000 * 1000);
        il2cpp.thread_attach(il2cpp.domain_get());
        run_ready("late fallback");
        return true;
    }
    bool ok = false;
    if (init) {
        log_bytes("il2cpp_init", (uintptr_t)init);
        ok |= hook_install("il2cpp_init", (uintptr_t)init, (void *)hook_il2cpp_init, (void **)&orig_init);
    }
    if (init16) {
        log_bytes("il2cpp_init_utf16", (uintptr_t)init16);
        ok |= hook_install("il2cpp_init_utf16", (uintptr_t)init16, (void *)hook_il2cpp_init_utf16,
                           (void **)&orig_init_utf16);
    }
    if (!ok)
        LOG("could not hook il2cpp_init; the ready callback will never run");
    return ok;
}

bool bridge_wait_ready(uint32_t timeout_ms)
{
    for (uint32_t waited = 0; waited <= timeout_ms; waited += 10) {
        if (g_ready)
            return true;
        sceKernelUsleep(10 * 1000);
    }
    LOG("timed out after %u ms waiting for il2cpp_init to return", timeout_ms);
    return false;
}

static bool image_matches(const char *image_name, const char *assembly)
{
    if (!assembly)
        return true;
    if (strcmp(image_name, assembly) == 0)
        return true;
    // Allow "Main" for "Main.dll".
    size_t n = strlen(assembly);
    return strncmp(image_name, assembly, n) == 0 && strcmp(image_name + n, ".dll") == 0;
}

Il2CppClass *bridge_find_class(const char *assembly, const char *ns, const char *name)
{
    size_t count = 0;
    const Il2CppAssembly **assemblies = il2cpp.domain_get_assemblies(il2cpp.domain_get(), &count);
    for (size_t i = 0; i < count; i++) {
        const Il2CppImage *image = il2cpp.assembly_get_image(assemblies[i]);
        if (!image || !image_matches(il2cpp.image_get_name(image), assembly))
            continue;
        Il2CppClass *klass = il2cpp.class_from_name(image, ns ? ns : "", name);
        if (klass)
            return klass;
    }
    LOG("class not found: [%s] %s.%s", assembly ? assembly : "*", ns ? ns : "", name);
    return NULL;
}

const MethodInfo *bridge_find_method(const char *assembly, const char *ns, const char *klass,
                                     const char *method, int argc)
{
    Il2CppClass *c = bridge_find_class(assembly, ns, klass);
    if (!c)
        return NULL;
    const MethodInfo *m = il2cpp.class_get_method_from_name(c, method, argc);
    if (!m)
        LOG("method not found: %s.%s::%s/%d", ns ? ns : "", klass, method, argc);
    return m;
}

const MethodInfo *bridge_find_method_rva(const char *assembly, const char *ns, const char *klass, uint32_t rva)
{
    Il2CppClass *c = bridge_find_class(assembly, ns, klass);
    if (!c)
        return NULL;
    void *iter = NULL;
    const MethodInfo *m;
    while ((m = il2cpp.class_get_methods(c, &iter)) != NULL)
        if ((uintptr_t)m->methodPointer == il2cpp_module.base + rva)
            return m;
    LOG("method not found: %s.%s at rva 0x%x", ns ? ns : "", klass, rva);
    return NULL;
}

Il2CppObject *bridge_type_object(Il2CppClass *klass)
{
    return klass ? il2cpp.type_get_object(il2cpp.class_get_type(klass)) : NULL;
}

// System.Delegate fields (Unity 2022.3 IL2CPP; the same in every game built with it).
#define DELEGATE_METHOD_PTR  0x10
#define DELEGATE_INVOKE_IMPL 0x18
#define DELEGATE_METHOD      0x28
#define DELEGATE_METHOD_CODE 0x40

Il2CppObject *bridge_new_delegate(Il2CppClass *delegate_class, void *fn, void *context)
{
    const MethodInfo *invoke = delegate_class ? il2cpp.class_get_method_from_name(delegate_class, "Invoke", -1) : NULL;
    if (!invoke) {
        LOG("bridge_new_delegate: %s has no Invoke", delegate_class ? il2cpp.class_get_name(delegate_class) : "(null)");
        return NULL;
    }
    Il2CppObject *d = il2cpp.object_new(delegate_class);
    if (!d)
        return NULL;
    uint8_t *p = (uint8_t *)d;
    *(void **)(p + DELEGATE_METHOD_PTR) = fn;
    *(void **)(p + DELEGATE_INVOKE_IMPL) = fn;
    *(const MethodInfo **)(p + DELEGATE_METHOD) = invoke;
    *(void **)(p + DELEGATE_METHOD_CODE) = context;
    return d;
}

uintptr_t bridge_method_addr(const char *assembly, const char *ns, const char *klass,
                             const char *method, int argc)
{
    const MethodInfo *m = bridge_find_method(assembly, ns, klass, method, argc);
    return m ? (uintptr_t)m->methodPointer : 0;
}

void bridge_array_set_ref(Il2CppArray *a, uintptr_t index, void *value)
{
    void **slot = bridge_array_data(a) + index;
    if (il2cpp.gc_wbarrier_set_field)
        il2cpp.gc_wbarrier_set_field((Il2CppObject *)a, slot, value);
    else
        *slot = value;
}

char *bridge_string_ascii(Il2CppString *s, char *out, size_t cap)
{
    if (!cap)
        return out;
    size_t n = 0;
    if (s) {
        const uint16_t *c = il2cpp.string_chars(s);
        int32_t len = il2cpp.string_length(s);
        for (int32_t i = 0; i < len && n + 1 < cap; i++)
            out[n++] = c[i] < 0x80 ? (char)c[i] : '?';
    }
    out[n] = 0;
    return out;
}

char *bridge_string_utf8(Il2CppString *s, char *out, size_t cap)
{
    if (!cap)
        return out;
    size_t n = 0;
    if (s) {
        const uint16_t *c = il2cpp.string_chars(s);
        int32_t len = il2cpp.string_length(s);
        for (int32_t i = 0; i < len; i++) {
            uint32_t cp = c[i];
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < len && c[i + 1] >= 0xDC00 && c[i + 1] <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (c[i + 1] - 0xDC00);
                i++;
            }
            uint8_t b[4];
            size_t k;
            if (cp < 0x80) { b[0] = (uint8_t)cp; k = 1; }
            else if (cp < 0x800) { b[0] = 0xC0 | (cp >> 6); b[1] = 0x80 | (cp & 0x3F); k = 2; }
            else if (cp < 0x10000) { b[0] = 0xE0 | (cp >> 12); b[1] = 0x80 | ((cp >> 6) & 0x3F); b[2] = 0x80 | (cp & 0x3F); k = 3; }
            else { b[0] = 0xF0 | (cp >> 18); b[1] = 0x80 | ((cp >> 12) & 0x3F); b[2] = 0x80 | ((cp >> 6) & 0x3F); b[3] = 0x80 | (cp & 0x3F); k = 4; }
            if (n + k + 1 > cap)
                break;
            memcpy(out + n, b, k);
            n += k;
        }
    }
    out[n] = 0;
    return out;
}

Il2CppObject *bridge_invoke(const MethodInfo *m, void *obj, void **params, char *err, size_t errcap)
{
    if (errcap)
        err[0] = 0;
    if (!m) {
        if (errcap)
            strncpy(err, "no method", errcap - 1), err[errcap - 1] = 0;
        return NULL;
    }
    Il2CppException *exc = NULL;
    Il2CppObject *r = il2cpp.runtime_invoke(m, obj, params, &exc);
    if (exc) {
        if (errcap) {
            il2cpp.format_exception(exc, err, (int)errcap);
            if (!err[0])
                strncpy(err, "exception", errcap - 1), err[errcap - 1] = 0;
        }
        return NULL;
    }
    return r;
}

bool bridge_static_field(Il2CppClass *klass, const char *name, void *out)
{
    FieldInfo *f = klass ? il2cpp.class_get_field_from_name(klass, name) : NULL;
    if (!f) {
        LOG("static field not found: %s", name);
        return false;
    }
    il2cpp.runtime_class_init(klass); // as a managed static field access does
    il2cpp.field_static_get_value(f, out);
    return true;
}
