/* Per-thread ownership of Perl interpreters in MULTI_PERL builds. */
#include "pycompat.h"
#include <pythread.h>
#include <EXTERN.h>
#include <perl.h>

#include "thrd_ctx.h"
#include "perlmodule.h"

#if PY_VERSION_HEX >= 0x03070000
static Py_tss_t context_key = Py_tss_NEEDS_INIT;
#define context_get() PyThread_tss_get(&context_key)
#define context_set(value) PyThread_tss_set(&context_key, value)
#else
static int context_key = -1;
static void *context_get(void) { return PyThread_get_key_value(context_key); }
static int context_set(void *value)
{
    PyThread_delete_key_value(context_key);
    return value ? PyThread_set_key_value(context_key, value) : 0;
}
#endif
static const char capsule_name[] = "pyperl.thread_context";

static void
release_thread_context(void *data)
{
    thread_ctx *ctx = data;
#if PY_VERSION_HEX >= 0x030D0000
    if (Py_IsFinalizing())
#elif PY_VERSION_HEX >= 0x03070000
    if (_Py_IsFinalizing())
#elif PY_VERSION_HEX >= 0x03020000
    if (_Py_Finalizing != NULL)
#else
    if (!Py_IsInitialized())
#endif
        return;
    if (ctx->perl->host_owned)
        return;

    /* The thread-state dictionary is cleared while Python is still attached.
       Perl destructors may call back into Python using this same context. */
    ctx->perl->thread_done = true;
    if (ctx->perl->refcnt == 0) {
        ctx->last_py_state = PyEval_SaveThread();
        free_perl(ctx->perl->my_perl);
        PyEval_RestoreThread(ctx->last_py_state);
        PyMem_RawFree(ctx->perl);
    }
    context_set(NULL);
    PyMem_RawFree(ctx);
}

#if PY_VERSION_HEX >= 0x03010000
static void
release_capsule(PyObject *capsule)
{
    release_thread_context(PyCapsule_GetPointer(capsule, capsule_name));
}
#endif

static thread_ctx *
initialize_thread_ctx(PerlInterpreter *host)
{
    thread_ctx *ctx = PyMem_RawCalloc(1, sizeof(*ctx));
    refcounted_perl *owner = PyMem_RawCalloc(1, sizeof(*owner));
    if (!ctx || !owner)
        Py_FatalError("Cannot allocate a PyPerl thread context");
    ctx->perl = owner;
    owner->host_owned = host != NULL;
    owner->my_perl = host ? host : new_perl();
    if (!owner->my_perl || context_set(ctx))
        Py_FatalError("Cannot initialize a PyPerl thread context");

    PyObject *dict = PyThreadState_GetDict();
#if PY_VERSION_HEX >= 0x03010000
    PyObject *capsule = PyCapsule_New(ctx, capsule_name, release_capsule);
#else
    PyObject *capsule = PyCObject_FromVoidPtr(ctx, release_thread_context);
#endif
    if (!dict || !capsule || PyDict_SetItemString(dict, capsule_name, capsule) < 0)
        Py_FatalError("Cannot register the PyPerl thread cleanup callback");
    Py_DECREF(capsule);
    return ctx;
}

thread_ctx *
get_thread_ctx(void)
{
    thread_ctx *ctx = context_get();
    return ctx ? ctx : initialize_thread_ctx(NULL);
}

void
thrd_ctx_init(PerlInterpreter *host)
{
#if PY_VERSION_HEX >= 0x03070000
    if (PyThread_tss_create(&context_key))
#else
    if (context_key < 0 && (context_key = PyThread_create_key()) < 0)
#endif
        Py_FatalError("Cannot create the PyPerl thread context key");
    if (host)
        initialize_thread_ctx(host);
}
