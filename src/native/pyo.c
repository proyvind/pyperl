/* Perl magic owns Python references in the interpreter that created them. */
#include "pycompat.h"
#include <stdatomic.h>
#include <EXTERN.h>
#include <perl.h>
#include <XSUB.h>

#include "pyo.h"
#include "lang_lock.h"
#include "thrd_ctx.h"
#include "perlmodule.h"
#include "bridge_state.h"

typedef struct pyperl_handle {
    _Atomic(bridge_state *) owner;
    PyInterpreterState *interpreter;
    struct pyperl_handle *next;
    struct pyperl_handle *previous;
    bool uncopyable;
    bool orphaned;
    PerlPyErr payload;  /* Plain objects use only value. */
} Handle;

/* Perl ithreads have different interpreter locks. Protect their common
   Python owner list, and release the guard before running any finalizers. */
static atomic_flag registry_guard = ATOMIC_FLAG_INIT;

static void
lock_registry(void)
{
    while (atomic_flag_test_and_set_explicit(&registry_guard, memory_order_acquire)) {}
}

static void
unlock_registry(void)
{
    atomic_flag_clear_explicit(&registry_guard, memory_order_release);
}

static int free_handle(pTHX_ SV *value, MAGIC *magic);
#ifdef USE_ITHREADS
static int duplicate_handle(pTHX_ MAGIC *magic, CLONE_PARAMS *params);
#define COPY_HANDLE .svt_dup = duplicate_handle,
#else
#define COPY_HANDLE
#endif
static MGVTBL object_magic = {COPY_HANDLE .svt_free = free_handle};
static MGVTBL error_magic = {COPY_HANDLE .svt_free = free_handle};
static MGVTBL memo_magic = {.svt_free = free_handle};

static PyThreadState *
parked_state(void)
{
#ifdef MULTI_PERL
    thread_ctx *ctx = pyperl_peek_thread_ctx();
    return ctx ? ctx->last_py_state : NULL;
#else
    return pyperl_parked_state();
#endif
}

#ifdef USE_ITHREADS
#ifdef _MSC_VER
static __declspec(thread) PerlInterpreter *active_guest;
#else
static _Thread_local PerlInterpreter *active_guest;
#endif

PerlInterpreter *
pyperl_guest_perl(void)
{
    return active_guest;
}

static bool
is_perl_clone(pTHX)
{
    SV **root = PL_modglobal ? hv_fetchs(PL_modglobal, "PyPerl.root", 0) : NULL;
    return root && INT2PTR(PerlInterpreter *, SvUV(*root)) != aTHX;
}

/* A native Perl ithread has no suspended CPython thread state. Attach for
   the duration of the XSUB, including when Perl unwinds through croak(). */
typedef struct {
    PerlInterpreter *previous;
    PyGILState_STATE gil;
    bool gilstate;
    PyThreadState *caller;
#ifdef MULTI_PERL
    refcounted_perl owner;
    thread_ctx ctx;
    thread_ctx *previous_ctx;
#else
    unsigned int depth;
#endif
} GuestCall;

static void
leave_guest(pTHX_ void *data)
{
    GuestCall *call = data;
    dCTX;
    PYTHON_LOCK;
#ifdef MULTI_PERL
    pyperl_swap_guest_ctx(call->previous_ctx);
#else
    pyperl_swap_guest_lock(call->previous != NULL, call->depth);
#endif
    active_guest = call->previous;
    if (call->gilstate) {
        PyGILState_Release(call->gil);
    } else {
        PyThreadState *parked = PyEval_SaveThread();
#ifdef MULTI_PERL
        call->previous_ctx->last_py_state = parked;
#else
        pyperl_set_parked_state(parked);
#endif
    }
    Safefree(call);
}

static void
enter_guest(pTHX)
{
    GuestCall *call;
    Newxz(call, 1, GuestCall);
    call->caller = parked_state();
    if (call->caller) {
        dCTX;
        PYTHON_LOCK;
    } else {
        call->gil = PyGILState_Ensure();
        call->gilstate = true;
    }
    call->previous = active_guest;
    active_guest = aTHX;
#ifdef MULTI_PERL
    call->owner.my_perl = aTHX;
    call->owner.host_owned = true;
    call->ctx.perl = &call->owner;
    call->previous_ctx = pyperl_swap_guest_ctx(&call->ctx);
#else
    call->depth = pyperl_swap_guest_lock(true, 1);
#endif
    bool initialized = PySys_GetObject(PYPERL_STATE_KEY) != NULL;
    if (!initialized) {
        PyObject *module = PyImport_ImportModule("perl");
        initialized = module != NULL;
        Py_XDECREF(module);
        if (!initialized)
            PyErr_Clear();
    }
    {
        dCTX;
        PYTHON_UNLOCK;
    }
    SAVEDESTRUCTOR_X(leave_guest, call);
    if (!initialized)
        croak("Cannot initialize Python for this Perl ithread");
}
#endif

static PyInterpreterState *
current_interpreter(void)
{
    PyThreadState *parked = parked_state();
    return parked ? PyThreadState_GetInterpreter(parked) : PyInterpreterState_Get();
}

static Handle *
find_handle(pTHX_ SV *ref, const MGVTBL *table)
{
    if (!SvROK(ref) || !SvOBJECT(SvRV(ref)) || !SvMAGICAL(SvRV(ref)))
        return NULL;
    MAGIC *magic = mg_findext(SvRV(ref), PERL_MAGIC_ext, table);
    return magic ? (Handle *)magic->mg_ptr : NULL;
}

#ifndef MULTI_PERL
typedef struct interpreter_call {
    PyThreadState *caller;
    PyThreadState *target;
    struct interpreter_call *previous;
    bool created;
} InterpreterCall;

#ifdef _MSC_VER
static __declspec(thread) InterpreterCall *active_call;
#else
static _Thread_local InterpreterCall *active_call;
#endif

static void
restore_interpreter(pTHX_ void *data)
{
    InterpreterCall *call = data;
    if (call->created) {
        PYTHON_LOCK;
        PyThreadState_Clear(call->target);
        PyThreadState_DeleteCurrent();
    }
    pyperl_set_parked_state(call->caller);
    active_call = call->previous;
    PERL_UNPIN;
    Safefree(call);
}

/* Called inside a Perl save scope while Python is detached. Reentrant
   calls back into an interpreter reuse its suspended Python thread state. */
static bool
enter_interpreter(pTHX_ Handle *handle)
{
    PyThreadState *caller = parked_state();
    if (!atomic_load(&handle->owner))
        return false;
    if (PyThreadState_GetInterpreter(caller) == handle->interpreter)
        return true;
    InterpreterCall *call;
    Newxz(call, 1, InterpreterCall);
    call->caller = caller;
    call->previous = active_call;
    for (InterpreterCall *frame = active_call; frame; frame = frame->previous) {
        if (PyThreadState_GetInterpreter(frame->caller) == handle->interpreter) {
            call->target = frame->caller;
            break;
        }
    }
    if (!call->target) {
        PYTHON_LOCK;
        lock_registry();
        if (handle->owner)
            call->target = PyThreadState_New(handle->interpreter);
        unlock_registry();
        PYTHON_UNLOCK;
        if (!call->target) {
            Safefree(call);
            return false;
        }
        call->created = true;
    }
    PERL_PIN;
    SAVEDESTRUCTOR_X(restore_interpreter, call);
    active_call = call;
    pyperl_set_parked_state(call->target);
    return true;
}

#endif

XS_INTERNAL(dispatch_python_xs)
{
    dSP;
    MAGIC *link = mg_findext((SV *)cv, PERL_MAGIC_ext, NULL);
    CV *original = (CV *)link->mg_obj;
    ENTER;
#ifdef USE_ITHREADS
    if (active_guest != aTHX && is_perl_clone(aTHX))
        enter_guest(aTHX);
#endif
    I32 end = SP - PL_stack_base;
    for (I32 index = TOPMARK + 1; index <= end; index++) {
        SV *arg = PL_stack_base[index];
        SvGETMAGIC(arg);
        Handle *handle = find_handle(aTHX_ arg, &object_magic);
        if (!handle)
            handle = find_handle(aTHX_ arg, &error_magic);
        if (!handle)
            continue;
        if (handle->uncopyable)
            croak("Python object cannot be copied into this Perl ithread");
#ifndef MULTI_PERL
        if (!enter_interpreter(aTHX_ handle))
            croak("The originating Python interpreter has closed");
#else
        if (!handle->owner)
            croak("The originating Python interpreter has closed");
#endif
        break;
    }
    CvXSUB(original)(aTHX_ original);
    LEAVE;
}

static void
route_stash(pTHX_ HV *stash)
{
    hv_iterinit(stash);
    HE *entry;
    while ((entry = hv_iternext(stash))) {
        GV *gv = (GV *)HeVAL(entry);
        if (!isGV_with_GP(gv) || GvSTASH(gv) != stash)
            continue;
        CV *original = GvCVu(gv);
        if (!original || !CvISXSUB(original) || CvXSUB(original) == dispatch_python_xs)
            continue;
        CV *wrapper = newXS(NULL, dispatch_python_xs, __FILE__);
        sv_magicext((SV *)wrapper, (SV *)original, PERL_MAGIC_ext, NULL, NULL, 0);
        GvCV_set(gv, wrapper);
        SvREFCNT_dec((SV *)original);
    }
    mro_method_changed_in(stash);
}

void
pyperl_route_xs(pTHX)
{
#ifdef USE_ITHREADS
    (void)hv_stores(PL_modglobal, "PyPerl.root", newSVuv(PTR2UV(aTHX)));
#endif
#if defined(USE_ITHREADS) || !defined(MULTI_PERL)
    route_stash(aTHX_ gv_stashpv("Python", GV_ADD));
    route_stash(aTHX_ gv_stashpv("Python::Err", GV_ADD));
#endif
}

/* Called with the owning Python interpreter attached. Unlink before decref:
   Python finalizers can reenter Perl and free another magic record. */
static PerlPyErr
unlink_handle(Handle *handle)
{
    if (!handle->owner)
        return (PerlPyErr){0};
    if (handle->previous)
        handle->previous->next = handle->next;
    else
        handle->owner->handles = handle->next;
    if (handle->next)
        handle->next->previous = handle->previous;
    atomic_store(&handle->owner, NULL);
    PerlPyErr payload = handle->payload;
    handle->payload = (PerlPyErr){0};
    return payload;
}

static void
release_payload(PerlPyErr payload)
{
    Py_XDECREF(payload.type);
    Py_XDECREF(payload.value);
    Py_XDECREF(payload.traceback);
}

void
pyperl_clear_handles(bridge_state *state)
{
    if (!state->interpreter)
        return;
    PERL_LOCK;
    lock_registry();
    while (state->handles) {
        Handle *handle = state->handles;
        bool orphaned = handle->orphaned;
        PerlPyErr payload = unlink_handle(handle);
        if (orphaned)
            PyMem_RawFree(handle);
        unlock_registry();
        release_payload(payload);
        lock_registry();
    }
    unlock_registry();
    PERL_UNLOCK;
}

static int
free_handle(pTHX_ SV *value, MAGIC *magic)
{
    Handle *handle = (Handle *)magic->mg_ptr;
    lock_registry();
    bool live = handle->owner != NULL;
    if (live && !Py_IsInitialized()) {
        unlink_handle(handle);
        live = false;
    }
    unlock_registry();
    if (!live) {
        PyMem_RawFree(handle);
        return 0;
    }
    ENTER;
#ifdef USE_ITHREADS
    if (!parked_state() && !pyperl_python_attached())
        enter_guest(aTHX);
#endif
    dCTX;
    bool attached = parked_state() == NULL;
    if (attached)
        PYTHON_UNLOCK;
    ENTER;
#ifndef MULTI_PERL
    if (enter_interpreter(aTHX_ handle))
#endif
    {
        PYTHON_LOCK;
        lock_registry();
        PerlPyErr payload = unlink_handle(handle);
        unlock_registry();
        release_payload(payload);
        PYTHON_UNLOCK;
    }
    LEAVE;
    if (attached)
        PYTHON_LOCK;
    LEAVE;
    lock_registry();
    /* If attaching failed, retain the payload for its owning module to clear. */
    if (handle->owner)
        handle->orphaned = true;
    else
        PyMem_RawFree(handle);
    unlock_registry();
    return 0;
}

static void
link_handle(Handle *handle, bridge_state *owner)
{
    lock_registry();
    handle->interpreter = owner->interpreter;
    handle->owner = owner;
    handle->next = owner->handles;
    if (handle->next)
        handle->next->previous = handle;
    owner->handles = handle;
    unlock_registry();
}

static Handle *
allocate_handle(void)
{
    Handle *handle = PyMem_RawCalloc(1, sizeof(*handle));
    if (!handle)
        croak("Cannot allocate a PyPerl object handle");
    atomic_init(&handle->owner, NULL);
    return handle;
}

#ifdef USE_ITHREADS
/* Associate one deepcopy memo with each source Python interpreter for the
   lifetime of Perl's clone parameters. Perl owns the temporary magic. */
static PyObject *
clone_memo(pTHX_ CLONE_PARAMS *params, bridge_state *owner)
{
    SV *scope = (SV *)params->stashes;
    if (SvMAGICAL(scope)) {
        for (MAGIC *mg = SvMAGIC(scope); mg; mg = mg->mg_moremagic) {
            if (mg->mg_virtual == &memo_magic) {
                Handle *entry = (Handle *)mg->mg_ptr;
                if (entry->owner == owner)
                    return entry->payload.value;
            }
        }
    }
    PyObject *memo = PyDict_New();
    if (memo) {
        Handle *entry = allocate_handle();
        sv_magicext(scope, NULL, PERL_MAGIC_ext, &memo_magic, (const char *)entry, 0);
        link_handle(entry, owner);
        entry->payload.value = memo;
    }
    return memo;
}

static int
duplicate_handle(pTHX_ MAGIC *magic, CLONE_PARAMS *params)
{
    Handle *source = (Handle *)magic->mg_ptr;
    Handle *child = allocate_handle();
    magic->mg_ptr = (char *)child;
    child->uncopyable = source->uncopyable;
    if (!source->owner)
        return 0;

    /* Perl's destination stack does not exist yet during perl_clone().
       Run Python on the live caller's Perl stack, including custom copy hooks.
       On join the caller is the receiving interpreter. */
    PerlInterpreter *destination = aTHX;
    PerlInterpreter *caller = params->flags & CLONEf_JOIN_IN ? destination : params->proto_perl;
    PyObject *memo = NULL;
    {
        dTHXa(caller);
        PERL_SET_CONTEXT(caller);
        ENTER;
        if (!parked_state() && active_guest != caller && is_perl_clone(aTHX))
            enter_guest(aTHX);
#ifndef MULTI_PERL
        if (!enter_interpreter(aTHX_ source)) {
            LEAVE;
            PERL_SET_CONTEXT(destination);
            return 0;
        }
#endif
        dCTX;
        PYTHON_LOCK;
        /* Strawberry Perl uses an allocation pool per interpreter. Its
           magic must be allocated with the destination active in TLS. */
        PERL_SET_CONTEXT(destination);
        memo = clone_memo(destination, params, source->owner);
        PERL_SET_CONTEXT(caller);
        PyObject *module = memo ? PyImport_ImportModule("_pyperl_bootstrap") : NULL;
        PyObject *copy = module ? PyObject_CallMethod(module, "_copy_into_perl_thread", "OO",
                                                      source->payload.value, memo) : NULL;
        Py_XDECREF(module);
        if (copy) {
            link_handle(child, source->owner);
            child->payload.value = copy;
            child->payload.type = Py_XNewRef(source->payload.type);
        } else {
            PyErr_Clear();
            child->uncopyable = true;
        }
        PYTHON_UNLOCK;
        LEAVE;
        PERL_SET_CONTEXT(destination);
    }
    return 0;
}
#endif

static Handle *
attach_handle(pTHX_ SV *inner, const MGVTBL *table)
{
    dCTX;
    Handle *handle = allocate_handle();
    MAGIC *magic = sv_magicext(inner, NULL, PERL_MAGIC_ext, table, (const char *)handle, 0);
    bool attached = parked_state() == NULL;
    if (!attached)
        PYTHON_LOCK;
    link_handle(handle, pyperl_state());
#ifdef USE_ITHREADS
    magic->mg_flags |= MGf_DUP;
#endif
    if (!attached)
        PYTHON_UNLOCK;
    return handle;
}

SV *
newPerlPyObject_noinc(PyObject *object)
{
    dCTXP;
    SV *reference = newSV(0);
    SV *inner = newSVrv(reference, "Python::Object");
    attach_handle(aTHX_ inner, &object_magic)->payload.value = object;
    return reference;
}

SV *
newPerlPyObject_inc(PyObject *object)
{
    dCTX;
    Py_INCREF(object);
    PYTHON_UNLOCK;
    SV *reference = newPerlPyObject_noinc(object);
    PYTHON_LOCK;
    return reference;
}

PyObject *
PerlPyObject_pyo_or_null(SV *reference)
{
    dCTXP;
    Handle *handle = find_handle(aTHX_ reference, &object_magic);
    return handle && handle->owner && handle->interpreter == current_interpreter()
        ? handle->payload.value : NULL;
}

bool
PerlPyObject_uncopyable(SV *reference)
{
    dCTXP;
    Handle *handle = find_handle(aTHX_ reference, &object_magic);
    return handle && handle->uncopyable;
}

PyObject *
PerlPyObject_pyo(SV *reference)
{
    PyObject *object = PerlPyObject_pyo_or_null(reference);
    if (!object && PerlPyObject_uncopyable(reference))
        croak("Python object cannot be copied into this Perl ithread");
    if (!object)
        croak("Expected a live Python::Object belonging to the current Python interpreter");
    return object;
}

void
PerlPyObject_transplant(SV *target, SV *donor)
{
    dCTXP;
    PyObject *object = PerlPyObject_pyo(donor);
    if (!SvROK(target) || !sv_derived_from(target, "Python::Object"))
        croak("Invalid Python::Object target");
    if (SvRV(target) == SvRV(donor))
        return;
    ENTER_PYTHON;
    Py_INCREF(object);
    ENTER_PERL;
    sv_unmagicext(SvRV(target), PERL_MAGIC_ext, &object_magic);
    attach_handle(aTHX_ SvRV(target), &object_magic)->payload.value = object;
}

SV *
newPerlPyErr(PerlPyErr **error)
{
    dCTXP;
    SV *reference = newSV(0);
    SV *inner = newSVrv(reference, "Python::Err");
    *error = &attach_handle(aTHX_ inner, &error_magic)->payload;
    return reference;
}

PerlPyErr *
PerlPyErr_from_sv(SV *reference)
{
    dCTXP;
    Handle *handle = find_handle(aTHX_ reference, &error_magic);
    return handle && handle->owner && handle->interpreter == current_interpreter()
        ? &handle->payload : NULL;
}
