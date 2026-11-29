/*
 * Thread context (only used for MULTI_PERL builds)
 *
 * Copyright 2000-2001 ActiveState
 *
 */

#include <EXTERN.h>
#include <perl.h>
#include <Python.h>

#include "thrd_ctx.h"
#include "perlmodule.h"

static perl_key thrd_ctx_key;

static int
set_thread_ctx(thread_ctx *ctx)
{
#ifdef WIN32
    return TlsSetValue(thrd_ctx_key, ctx) ? 0 : -1;
#else
    return pthread_setspecific(thrd_ctx_key, ctx);
#endif
}

thread_ctx *
get_thread_ctx(void)
{
#ifdef WIN32
    thread_ctx *ctx = TlsGetValue(thrd_ctx_key);
#else
    thread_ctx *ctx = pthread_getspecific(thrd_ctx_key);
#endif
    if (ctx)
        return ctx;

    ctx = PyMem_RawCalloc(1, sizeof(*ctx));
    refcounted_perl *owner = PyMem_RawCalloc(1, sizeof(*owner));
    if (!ctx || !owner)
        Py_FatalError("Cannot allocate a PyPerl thread context");

    ctx->perl = owner;
    owner->my_perl = new_perl();
    if (!owner->my_perl || set_thread_ctx(ctx))
        Py_FatalError("Cannot initialize a PyPerl thread context");
    return ctx;
}

static void
free_thread_ctx(void *data)
{
    thread_ctx *ctx = data;
#if PY_VERSION_HEX >= 0x030D0000
    if (Py_IsFinalizing())
#else
    if (_Py_IsFinalizing())
#endif
        return;

    PyGILState_STATE state = PyGILState_Ensure();
    ctx->perl->thread_done = true;
    if (ctx->perl->refcnt == 0) {
        /* pthreads clears the key before calling its destructor. Perl
           destructors can call Python, which still needs this context. */
        set_thread_ctx(ctx);
        ctx->last_py_state = PyEval_SaveThread();
        free_perl(ctx->perl->my_perl);
        PyEval_RestoreThread(ctx->last_py_state);
        set_thread_ctx(NULL);
        PyMem_RawFree(ctx->perl);
    }
    PyMem_RawFree(ctx);
    PyGILState_Release(state);
}

void
thrd_ctx_init()
{
#ifdef WIN32 /* XXX free_thread_ctx() needs to be called in DllMain() */
    if ((thrd_ctx_key = TlsAlloc()) == TLS_OUT_OF_INDEXES)
#else
    if (pthread_key_create(&thrd_ctx_key, free_thread_ctx))
#endif
    {
	Py_FatalError("Can't create TSD key for thrd_ctx");
    }

#ifdef BOOT_FROM_PERL
    {
	dTHX;
	refcounted_perl* p = (refcounted_perl*)PyMem_RawMalloc(sizeof(refcounted_perl));
	thread_ctx* ctx = (thread_ctx*)PyMem_RawMalloc(sizeof(thread_ctx));
	if (!p || !ctx) {
	    Py_FatalError("Can't allocate memory for thread context");
	}
	/* fprintf(stderr, "Allocated new thread context %p\n", ctx); */
	memset(ctx, 0, sizeof(thread_ctx));

	p->my_perl = my_perl;
	p->refcnt = 0;
	p->thread_done = 0;

	ctx->perl = p;
#ifdef WIN32
	TlsSetValue(thrd_ctx_key, (void*)ctx);
#else
	pthread_setspecific(thrd_ctx_key, (void*)ctx);
#endif
    }
#endif

}

#if defined(WIN32) && defined(MULTI_PERL)

BOOL WINAPI
DllMain(HINSTANCE hInstance, DWORD dwReason, DWORD lpReserved)
{
    BOOL ret = TRUE;
    switch (dwReason) {
    case DLL_THREAD_DETACH:
	{
	    thread_ctx* ctx = (thread_ctx*)TlsGetValue(thrd_ctx_key);
	    if (ctx)
		free_thread_ctx(ctx);
	}
	break;
    }
    return ret;
}

#endif
