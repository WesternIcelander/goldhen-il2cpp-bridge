#pragma once
// Minimal IL2CPP bridge: find the game's IL2CPP module, resolve the il2cpp_* API
// by name, and look up classes/methods by name. Shared by the PS4 Beat Saber plugins
// (FPFCMode, CustomMaps): keep it free of plugin-specific code. See README.md.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Il2CppDomain Il2CppDomain;
typedef struct Il2CppAssembly Il2CppAssembly;
typedef struct Il2CppImage Il2CppImage;
typedef struct Il2CppClass Il2CppClass;
typedef struct Il2CppThread Il2CppThread;
typedef struct Il2CppObject Il2CppObject;
typedef struct Il2CppString Il2CppString;
typedef struct Il2CppArray Il2CppArray;
typedef struct Il2CppType Il2CppType;
typedef struct FieldInfo FieldInfo;
typedef struct Il2CppException Il2CppException;

// MethodInfo layout (metadata v29-v31): the native code pointer is the first field.
typedef struct MethodInfo {
    void *methodPointer;
} MethodInfo;

typedef struct Il2CppApi {
    Il2CppDomain *(*domain_get)(void);
    const Il2CppAssembly **(*domain_get_assemblies)(const Il2CppDomain *, size_t *);
    const Il2CppImage *(*assembly_get_image)(const Il2CppAssembly *);
    const char *(*image_get_name)(const Il2CppImage *);
    const Il2CppImage *(*get_corlib)(void);
    Il2CppClass *(*class_from_name)(const Il2CppImage *, const char *, const char *);
    const MethodInfo *(*class_get_method_from_name)(Il2CppClass *, const char *, int);
    Il2CppThread *(*thread_attach)(Il2CppDomain *);
    Il2CppString *(*string_new)(const char *);
    Il2CppArray *(*array_new)(Il2CppClass *, uintptr_t);
    uintptr_t (*array_length)(Il2CppArray *);
    uint16_t *(*string_chars)(Il2CppString *);
    int32_t (*string_length)(Il2CppString *);
    const char *(*class_get_name)(Il2CppClass *);
    void (*add_internal_call)(const char *name, void *method);
    void *(*resolve_icall)(const char *name);
    void (*gc_wbarrier_set_field)(Il2CppObject *, void **, void *); // optional
    const Il2CppType *(*class_get_type)(Il2CppClass *);
    Il2CppObject *(*type_get_object)(const Il2CppType *); // System.Type for a class
    bool (*class_is_assignable_from)(Il2CppClass *klass, Il2CppClass *oklass);
    const MethodInfo *(*class_get_methods)(Il2CppClass *, void **iter);
    uint32_t (*gchandle_new)(Il2CppObject *, bool pinned);
    Il2CppObject *(*gchandle_get_target)(uint32_t);
    void (*gchandle_free)(uint32_t);
    Il2CppObject *(*object_new)(Il2CppClass *);
    // Calls a managed method and catches managed exceptions (*exc set, result NULL). Value-type
    // arguments are passed as pointers to the value; a value-type result comes back boxed.
    Il2CppObject *(*runtime_invoke)(const MethodInfo *, void *obj, void **params, Il2CppException **exc);
    void (*format_exception)(const Il2CppException *, char *message, int size);
    FieldInfo *(*class_get_field_from_name)(Il2CppClass *, const char *);
    void (*field_static_get_value)(FieldInfo *, void *value);
    void *(*object_unbox)(Il2CppObject *);
    const Il2CppType *(*field_get_type)(FieldInfo *);
    Il2CppClass *(*class_from_type)(const Il2CppType *);
    void (*runtime_class_init)(Il2CppClass *); // runs the static constructor if it hasn't run
} Il2CppApi;

typedef struct Il2CppModule {
    int32_t handle;
    uintptr_t base;      // load address of segment 0 (code); dump addresses are relative to this
    uint32_t code_size;
    char name[256];
} Il2CppModule;

extern Il2CppApi il2cpp;
extern Il2CppModule il2cpp_module;

// Blocks until the IL2CPP module is loaded (or timeout). Returns false on timeout.
bool bridge_wait_for_module(uint32_t timeout_ms);
// Resolves the il2cpp_* exports. Returns the number that failed (0 = all good).
int bridge_resolve_api(void);
// Called once, as soon as il2cpp_init has returned. Normally runs on the game's main thread
// (inside the il2cpp_init hook) before any managed code: install game hooks here.
typedef void (*bridge_ready_fn)(void);

// Waits for the module, resolves the API and hooks il2cpp_init so `on_ready` runs right after
// it. Call from a plugin thread. Returns false if the bridge can't work.
bool bridge_start(uint32_t timeout_ms, bridge_ready_fn on_ready);
// Blocks until `on_ready` has run (or timeout).
bool bridge_wait_ready(uint32_t timeout_ms);

// Lookups. `assembly` may be NULL to search every image (e.g. "Main.dll").
Il2CppClass *bridge_find_class(const char *assembly, const char *ns, const char *name);
const MethodInfo *bridge_find_method(const char *assembly, const char *ns, const char *klass,
                                     const char *method, int argc);
// Convenience: native address of a method, or 0.
// The method of `klass` whose code is at dump address `rva` (module base + rva). Use it when a
// name + argument count lookup is ambiguous (overloads, generic versions). NULL if none.
const MethodInfo *bridge_find_method_rva(const char *assembly, const char *ns, const char *klass, uint32_t rva);

// System.Type object for a class (for Unity's FindObjectsOfType(Type) and friends).
Il2CppObject *bridge_type_object(Il2CppClass *klass);

// A delegate of class `delegate_class` (e.g. UnityEngine.Events.UnityAction) that calls a C function. Invoking it
// calls fn(context, args..., method): IL2CPP compiles Delegate.Invoke to invoke_impl(method_code, args..., method).
// The delegate holds `context` as a plain pointer, not as a managed reference. NULL if the class has no Invoke.
// The object is unrooted: store it where the GC sees it (a managed field, e.g. through AddListener) before the next
// allocation, or root it with a GC handle.
Il2CppObject *bridge_new_delegate(Il2CppClass *delegate_class, void *fn, void *context);

static inline Il2CppClass *bridge_object_class(void *obj) { return obj ? *(Il2CppClass **)obj : NULL; }

uintptr_t bridge_method_addr(const char *assembly, const char *ns, const char *klass,
                             const char *method, int argc);
static inline uintptr_t bridge_rva(uintptr_t addr) { return addr ? addr - il2cpp_module.base : 0; }

// Array/string helpers (64-bit IL2CPP layout: object header 16 bytes, array data at +32).
static inline void **bridge_array_data(Il2CppArray *a) { return (void **)((uint8_t *)a + 32); }
void bridge_array_set_ref(Il2CppArray *a, uintptr_t index, void *value);
// Copies an Il2CppString into `out` as UTF-8 (truncated on a character boundary). Returns out.
char *bridge_string_utf8(Il2CppString *s, char *out, size_t cap);

// Calls `m` through il2cpp_runtime_invoke, so a managed exception comes back as text instead of
// taking the game down. On success returns the result (boxed for value types, NULL for void) and
// sets err to ""; on an exception returns NULL and writes the formatted exception to err.
Il2CppObject *bridge_invoke(const MethodInfo *m, void *obj, void **params, char *err, size_t errcap);
// Reads static field `name` of `klass` into *out (pointer-sized or smaller fields), running the class's static
// constructor first if needed. Call on a thread attached to IL2CPP. False if missing.
bool bridge_static_field(Il2CppClass *klass, const char *name, void *out);

// Copies an Il2CppString into `out` as ASCII ('?' for non-ASCII). Returns out.
char *bridge_string_ascii(Il2CppString *s, char *out, size_t cap);
