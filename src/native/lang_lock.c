/* Copyright 2000-2001 ActiveState */
#include "pycompat.h"
#include <pythread.h>
#include <stdatomic.h>
#include <EXTERN.h>
#include <perl.h>

#include "lang_lock.h"

#ifndef MULTI_PERL

#ifdef _MSC_VER
#define THREAD_LOCAL __declspec(thread)
#else
#define THREAD_LOCAL _Thread_local
#endif

static PyThread_type_lock interpreter_lock;
static THREAD_LOCAL unsigned int lock_depth;
static THREAD_LOCAL PyThreadState *python_state;
static THREAD_LOCAL bool guest_execution;

unsigned int
pyperl_swap_guest_lock(bool guest, unsigned int depth)
{
    unsigned int old = lock_depth;
    guest_execution = guest;
    lock_depth = depth;
    return old;
}

void
lang_lock_init(void)
{
    static atomic_flag guard = ATOMIC_FLAG_INIT;
    while (atomic_flag_test_and_set_explicit(&guard, memory_order_acquire)) {
        /* Another Python interpreter is allocating the process-wide lock. */
    }
    if (!interpreter_lock)
        interpreter_lock = PyThread_allocate_lock();
    atomic_flag_clear_explicit(&guard, memory_order_release);
    if (!interpreter_lock)
        Py_FatalError("Cannot allocate the Perl interpreter lock");
}

void
pyperl_perl_lock(void)
{
    if (!guest_execution && !lock_depth && !PyThread_acquire_lock(interpreter_lock, NOWAIT_LOCK)) {
        Py_BEGIN_ALLOW_THREADS
        PyThread_acquire_lock(interpreter_lock, WAIT_LOCK);
        Py_END_ALLOW_THREADS
    }
    lock_depth++;
}

void
pyperl_perl_pin(void)
{
    assert(lock_depth);
    lock_depth++;
}

void
pyperl_perl_unlock(void)
{
    assert(lock_depth);
    if (--lock_depth == 0 && !guest_execution)
        PyThread_release_lock(interpreter_lock);
}

PyThreadState *
pyperl_parked_state(void)
{
    return python_state;
}

void
pyperl_set_parked_state(PyThreadState *state)
{
    python_state = state;
}

void
pyperl_python_lock(void)
{
    PyThreadState *state = python_state;
    python_state = NULL;
    PyEval_RestoreThread(state);
}

void
pyperl_python_unlock(void)
{
    assert(!python_state);
    python_state = PyEval_SaveThread();
}

void
pyperl_enter_perl(void)
{
    pyperl_python_unlock();
    if (!lock_depth++ && !guest_execution)
        PyThread_acquire_lock(interpreter_lock, WAIT_LOCK);
}

void
pyperl_enter_python(void)
{
    pyperl_perl_unlock();
    pyperl_python_lock();
}

#else

void
lang_lock_init(void)
{
}

#endif
