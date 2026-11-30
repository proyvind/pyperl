/* Per-thread ownership of Perl interpreters in MULTI_PERL builds. */
#include "pycompat.h"
#include <pythread.h>
#include <EXTERN.h>
#include <perl.h>

#include "thrd_ctx.h"
#include "perlmodule.h"

static Py_tss_t context_key = Py_tss_NEEDS_INIT;
#define context_get() PyThread_tss_get(&context_key)
#define context_set(value) PyThread_tss_set(&context_key, value)
static const char capsule_name[] = "pyperl.thread_context";

static void
release_thread_context(void *data)
{
    thread_ctx *ctx = data;
#if PY_VERSION_HEX >= 0x030D0000
    if (Py_IsFinalizing())
#else
    if (_Py_IsFinalizing())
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

static void
release_capsule(PyObject *capsule)
{
    release_thread_context(PyCapsule_GetPointer(capsule, capsule_name));
}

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
    PyObject *capsule = PyCapsule_New(ctx, capsule_name, release_capsule);
    if (!dict || !capsule || PyDict_SetItemString(dict, capsule_name, capsule) < 0)
        Py_FatalError("Cannot register the PyPerl thread cleanup callback");
    Py_DECREF(capsule);
    return ctx;
}

#ifdef _MSC_VER
static __declspec(thread) thread_ctx *guest_context;
#else
static _Thread_local thread_ctx *guest_context;
#endif

thread_ctx *
pyperl_swap_guest_ctx(thread_ctx *guest)
{
    thread_ctx *previous = guest_context;
    guest_context = guest;
    return previous;
}

thread_ctx *
pyperl_peek_thread_ctx(void)
{
    return guest_context ? guest_context : context_get();
}

thread_ctx *
get_thread_ctx(void)
{
    thread_ctx *ctx = pyperl_peek_thread_ctx();
    return ctx ? ctx : initialize_thread_ctx(NULL);
}

void
thrd_ctx_init(PerlInterpreter *host)
{
    if (PyThread_tss_create(&context_key))
        Py_FatalError("Cannot create the PyPerl thread context key");
    if (host)
        initialize_thread_ctx(host);
}
