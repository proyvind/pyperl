/* Perl magic owns Python references in the interpreter that created them. */
#include "pycompat.h"
#include <EXTERN.h>
#include <perl.h>
#include <XSUB.h>

#include "pyo.h"
#include "lang_lock.h"
#include "thrd_ctx.h"
#include "perlmodule.h"
#include "bridge_state.h"

typedef struct pyperl_handle {
    bridge_state *owner;
    struct pyperl_handle *next;
    struct pyperl_handle *previous;
    PerlPyErr payload;  /* Plain objects use only value. */
} Handle;

static int free_handle(pTHX_ SV *value, MAGIC *magic);
static MGVTBL object_magic = {.svt_free = free_handle};
static MGVTBL error_magic = {.svt_free = free_handle};

static PyThreadState *
parked_state(void)
{
#ifdef MULTI_PERL
    return get_thread_ctx()->last_py_state;
#else
    return pyperl_parked_state();
#endif
}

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
static void
enter_interpreter(pTHX_ bridge_state *owner)
{
    PyThreadState *caller = parked_state();
    if (PyThreadState_GetInterpreter(caller) == owner->interpreter)
        return;
    InterpreterCall *call;
    Newxz(call, 1, InterpreterCall);
    call->caller = caller;
    call->previous = active_call;
    for (InterpreterCall *frame = active_call; frame; frame = frame->previous) {
        if (PyThreadState_GetInterpreter(frame->caller) == owner->interpreter) {
            call->target = frame->caller;
            break;
        }
    }
    if (!call->target) {
        PYTHON_LOCK;
        call->target = PyThreadState_New(owner->interpreter);
        PYTHON_UNLOCK;
        if (!call->target) {
            Safefree(call);
            croak("Cannot attach to the originating Python interpreter");
        }
        call->created = true;
    }
    PERL_PIN;
    SAVEDESTRUCTOR_X(restore_interpreter, call);
    active_call = call;
    pyperl_set_parked_state(call->target);
}

XS_INTERNAL(dispatch_python_xs)
{
    dSP;
    CV *original = (CV *)CvXSUBANY(cv).any_ptr;
    for (SV **arg = PL_stack_base + TOPMARK + 1; arg <= SP; arg++) {
        Handle *handle = find_handle(aTHX_ *arg, &object_magic);
        if (!handle)
            handle = find_handle(aTHX_ *arg, &error_magic);
        if (!handle)
            continue;
        if (!handle->owner)
            croak("The originating Python interpreter has closed");
        if (current_interpreter() != handle->owner->interpreter) {
            ENTER;
            enter_interpreter(aTHX_ handle->owner);
            CvXSUB(original)(aTHX_ original);
            LEAVE;
            return;
        }
        break;
    }
    CvXSUB(original)(aTHX_ original);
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
        CvXSUBANY(wrapper).any_ptr = original;
        sv_magicext((SV *)wrapper, (SV *)original, PERL_MAGIC_ext, NULL, NULL, 0);
        GvCV_set(gv, wrapper);
        SvREFCNT_dec((SV *)original);
    }
    mro_method_changed_in(stash);
}
#endif

void
pyperl_route_xs(pTHX)
{
#ifndef MULTI_PERL
    route_stash(aTHX_ gv_stashpv("Python", GV_ADD));
    route_stash(aTHX_ gv_stashpv("Python::Err", GV_ADD));
#endif
}

/* Called with the owning Python interpreter attached. Unlink before decref:
   Python finalizers can reenter Perl and free another magic record. */
static void
clear_handle(Handle *handle)
{
    if (handle->previous)
        handle->previous->next = handle->next;
    else
        handle->owner->handles = handle->next;
    if (handle->next)
        handle->next->previous = handle->previous;
    handle->owner = NULL;
    PerlPyErr payload = handle->payload;
    handle->payload = (PerlPyErr){0};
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
    while (state->handles)
        clear_handle(state->handles);
    PERL_UNLOCK;
}

static int
free_handle(pTHX_ SV *value, MAGIC *magic)
{
    Handle *handle = (Handle *)magic->mg_ptr;
    if (!handle->owner || !Py_IsInitialized())
        return 0;
    dCTX;
    bool attached = parked_state() == NULL;
    if (attached)
        PYTHON_UNLOCK;
    ENTER;
#ifndef MULTI_PERL
    enter_interpreter(aTHX_ handle->owner);
#endif
    PYTHON_LOCK;
    clear_handle(handle);
    PYTHON_UNLOCK;
    LEAVE;
    if (attached)
        PYTHON_LOCK;
    return 0;
}

static Handle *
attach_handle(pTHX_ SV *inner, const MGVTBL *table)
{
    dCTX;
    Handle initial = {0};
    MAGIC *magic = sv_magicext(inner, NULL, PERL_MAGIC_ext, table,
                               (const char *)&initial, sizeof(initial));
    Handle *handle = (Handle *)magic->mg_ptr;
    bool attached = parked_state() == NULL;
    if (!attached)
        PYTHON_LOCK;
    bridge_state *owner = pyperl_state();
    handle->owner = owner;
    handle->next = owner->handles;
    if (handle->next)
        handle->next->previous = handle;
    owner->handles = handle;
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
    return handle && handle->owner && handle->owner->interpreter == current_interpreter()
        ? handle->payload.value : NULL;
}

PyObject *
PerlPyObject_pyo(SV *reference)
{
    PyObject *object = PerlPyObject_pyo_or_null(reference);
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
    return handle && handle->owner && handle->owner->interpreter == current_interpreter()
        ? &handle->payload : NULL;
}
