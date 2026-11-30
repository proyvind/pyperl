#ifndef PYPERL_LANG_LOCK_H
#define PYPERL_LANG_LOCK_H

/* Copyright 2000-2001 ActiveState */

void lang_lock_init(void);
#ifdef USE_ITHREADS
/* The Perl VM owns each ithread and serializes its execution. */
extern PerlInterpreter *pyperl_guest_perl(void);
#endif

/* Callers use these names to describe which interpreter may execute code. */
#define ASSERT_LOCK_PERL
#define ASSERT_LOCK_PYTHON
#define ASSERT_LOCK_BOTH

#ifdef MULTI_PERL
#define ENTER_PERL   do { ctx->last_py_state = PyEval_SaveThread(); } while (0)
#define ENTER_PYTHON do { \
    PyThreadState *resume = ctx->last_py_state; \
    ctx->last_py_state = NULL; \
    PyEval_RestoreThread(resume); \
} while (0)
#define PYTHON_LOCK   ENTER_PYTHON
#define PYTHON_UNLOCK ENTER_PERL
#define PERL_LOCK     ((void)0)
#define PERL_UNLOCK   ((void)0)
#define PERL_PIN      ((void)0)
#define PERL_UNPIN    ((void)0)
#else
unsigned int pyperl_swap_guest_lock(bool guest, unsigned int depth);
PyThreadState *pyperl_parked_state(void);
void pyperl_set_parked_state(PyThreadState *state);
void pyperl_enter_perl(void);
void pyperl_enter_python(void);
void pyperl_python_lock(void);
void pyperl_python_unlock(void);
void pyperl_perl_lock(void);
void pyperl_perl_unlock(void);
void pyperl_perl_pin(void);

#define ENTER_PERL    pyperl_enter_perl()
#define ENTER_PYTHON  pyperl_enter_python()
#define PYTHON_LOCK   pyperl_python_lock()
#define PYTHON_UNLOCK pyperl_python_unlock()
#define PERL_LOCK     pyperl_perl_lock()
#define PERL_UNLOCK   pyperl_perl_unlock()

/* Keep an active Perl stack with its original thread across Python callbacks. */
#define PERL_PIN      pyperl_perl_pin()
#define PERL_UNPIN    pyperl_perl_unlock()
#endif

#endif
