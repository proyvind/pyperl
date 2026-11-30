#define PY_SSIZE_T_CLEAN
/* Copyright 2000-2001 ActiveState
 *
 * This is a python extension module that embeds perl.
 */

#include "pycompat.h"
#include <EXTERN.h>
#include <perl.h>

#include "thrd_ctx.h"
#include "perlmodule.h"
#include "svrv_object.h"
#include "lang_lock.h"
#include "lang_map.h"
#include "try_perlapi.h"

#define PerlError (pyperl_state()->error)
extern void xs_init (pTHXo);

static char *perl_include;
static int started_from_perl;

static int
initialize_perl_runtime(void)
{
    PyObject *bootstrap = PyImport_ImportModule("_pyperl_bootstrap");
    PyObject *path;
    char program[] = "pyperl";
    char *arguments[] = {program, NULL};
    char **argv = arguments;
    int argc = 1;

    if (!bootstrap)
        return -1;
    path = PyObject_GetAttrString(bootstrap, "perl_library");
    Py_DECREF(bootstrap);
    if (!path)
        return -1;
    {
        PyObject *encoded = PyUnicode_EncodeFSDefault(path);
        Py_DECREF(path);
        if (!encoded)
            return -1;
        perl_include = PyMem_RawMalloc(PyBytes_GET_SIZE(encoded) + 3);
        if (perl_include) {
            memcpy(perl_include, "-I", 2);
            memcpy(perl_include + 2, PyBytes_AS_STRING(encoded),
                   PyBytes_GET_SIZE(encoded) + 1);
        }
        Py_DECREF(encoded);
    }
    if (!perl_include) {
        PyErr_NoMemory();
        return -1;
    }
    if (!started_from_perl) {
        PERL_SYS_INIT(&argc, &argv);
    }
    return 0;
}

static PerlInterpreter *
create_perl(void)
{
    PerlInterpreter *previous = PERL_GET_CONTEXT;
    PerlInterpreter *p = perl_alloc();
    char *arguments[] = {
        "pyperl", perl_include, "-mPython::Object", "-e", "$| = 1;", NULL
    };

    if (!p) {
        PyErr_NoMemory();
        return NULL;
    }
    PERL_SET_CONTEXT(p);
    perl_construct(p);
    if (perl_parse(p, xs_init, 5, arguments, NULL) || perl_run(p)) {
        perl_destruct(p);
        perl_free(p);
        PERL_SET_CONTEXT(previous);
        PyErr_SetString(PyExc_ImportError, "Could not initialize embedded Perl");
        return NULL;
    }
    return p;
}

#ifdef MULTI_PERL

PerlInterpreter *
new_perl(void)
{
    return create_perl();
}

void
free_perl(PerlInterpreter *p)
{
    PerlInterpreter *previous = PERL_GET_CONTEXT;
    if (previous == p)
        previous = NULL;
    PERL_SET_CONTEXT(p);
    perl_destruct(p);
    perl_free(p);
    PERL_SET_CONTEXT(previous);
}

#else /* MULTI_PERL */

#ifdef USE_ITHREADS
PerlInterpreter *main_perl = 0;
#endif /* USE_ITHREADS */

#endif /* MULTI_PERL */

#include "pyo.h"


/* Run user-defined exception stringification under Perl's eval boundary. */
static SV *
perl_error_text(pTHX_ SV *error)
{
    if (!SvROK(error))
        return newSVsv(error);
    dSP;
    ENTER;
    SAVETMPS;
    save_scalar(PL_errgv);
    PUSHMARK(SP);
    XPUSHs(error);
    PUTBACK;
    I32 count = call_pv("Python::_pyperl_error_text", G_SCALAR | G_EVAL);
    SPAGAIN;
    SV *text;
    if (count == 1 && !SvROK(ERRSV) && !SvTRUE(ERRSV)) {
        text = newSVsv(TOPs);
    } else {
        text = newSVpvf("%s exception", sv_reftype(SvRV(error), 1));
    }
    SP -= count;
    PUTBACK;
    FREETMPS;
    LEAVE;
    return text;
}

void
propagate_errsv(void)
{
    dCTXP;
    PerlPyErr *py_err = PerlPyErr_from_sv(ERRSV);
    if (py_err) {
        PyErr_Restore(Py_XNewRef(py_err->type), Py_XNewRef(py_err->value),
                      Py_XNewRef(py_err->traceback));
        return;
    }

    SV *error = newSVsv(ERRSV);
    PyObject *value = sv2pyo(error);
    if (value) {
        PYTHON_UNLOCK;
        SV *text = perl_error_text(aTHX_ error);
        STRLEN length;
        const char *bytes = SvPV(text, length);
        PYTHON_LOCK;
        PyObject *message = PyUnicode_DecodeUTF8(bytes, length, "replace");
        PYTHON_UNLOCK;
        SvREFCNT_dec(text);
        PYTHON_LOCK;
        PyObject *exc = message ? PyObject_CallOneArg(PerlError, message) : NULL;
        if (exc && PyObject_SetAttrString(exc, "value", value) == 0)
            PyErr_SetObject(PerlError, exc);
        Py_XDECREF(exc);
        Py_XDECREF(message);
        Py_DECREF(value);
    }
    PYTHON_UNLOCK;
    SvREFCNT_dec(error);
    PYTHON_LOCK;
}

/* Consume the complete Perl stack frame, including on conversion errors. */
static PyObject *
consume_result(pTHX_ I32 returned, I32 context)
{
    PyObject *result = NULL;
    dSP;
    if (SvROK(ERRSV) || SvTRUE(ERRSV)) {
        SP -= returned;
        PUTBACK;
        propagate_errsv();
    }
    else if (context == G_ARRAY || returned > 1) {
        result = PyTuple_New(returned);
        for (I32 i = returned; i > 0; i--) {
            SV *value = POPs;
            if (result) {
                PyObject *item = sv2pyo(value);
                if (item)
                    PyTuple_SET_ITEM(result, i - 1, item);
                else {
                    SP -= i - 1;
                    PUTBACK;
                    Py_CLEAR(result);
                    break;
                }
            }
        }
        PUTBACK;
    }
    else if (returned == 1) {
        SV *value = POPs;
        PUTBACK;
        result = sv2pyo(value);
    }
    else
        result = Py_NewRef(Py_None);

    return result;
}

static I32
call_context(PyObject *value)
{
    if (value == Py_None)
        return G_VOID;
    int truth = PyObject_IsTrue(value);
    return truth < 0 ? -1 : truth ? G_ARRAY : G_SCALAR;
}

static PyObject *
call_perl_with_keywords(PyObject *method, SV *object, I32 context,
          PyObject *args, PyObject *kwargs)
{
    PyObject *method_name = NULL;
    PyObject *result = NULL;
    Py_ssize_t first_argument = 0;
    Py_ssize_t argc = PyTuple_GET_SIZE(args);
    SV *function = NULL;
    bool owns_function = false;
    I32 returned;
    dCTXP;
    SET_CUR_PERL;

    if (kwargs) {
        PyObject *context_arg = PyDict_GetItemString(kwargs, "__wantarray__");
        if (context_arg) {
            context = call_context(context_arg);
            if (context < 0)
                return NULL;
        }
        Py_ssize_t position = 0;
        PyObject *key, *value;
        while (PyDict_Next(kwargs, &position, &key, &value)) {
            if (!PyUnicode_AsUTF8(key))
                return NULL;
        }
    }

    if (method == Py_None || (method && PyUnicode_GET_LENGTH(method) == 0)) {
        Py_ssize_t length;
        if (argc < (object ? 1 : 2)) {
            PyErr_SetString(PerlError, "Need both a method name and a object/class");
            return NULL;
        }
        method_name = PyObject_Str(PyTuple_GET_ITEM(args, 0));
        if (!method_name)
            return NULL;
        const char *text = PyUnicode_AsUTF8AndSize(method_name, &length);
        if (!text || memchr(text, '\0', length)) {
            if (text)
                PyErr_SetString(PyExc_ValueError, "Perl method name contains a null byte");
            Py_DECREF(method_name);
            return NULL;
        }
        method = method_name;
        first_argument = 1;
    }
    else if (method && !object && !argc) {
        PyErr_SetString(PerlError, "Missing object/class");
        return NULL;
    }
    else if (!method) {
        if (object) {
            function = object;
            object = NULL;
        }
        else if (argc) {
            owns_function = true;
            first_argument = 1;
        }
        else {
            PyErr_SetString(PerlError, "Missing function argument");
            return NULL;
        }
    }

    PERL_LOCK;
    PERL_PIN;
    dSP;
    ENTER;
    SAVETMPS;
    save_scalar(PL_errgv);
    if (method)
        function = sv_2mortal(pyo2sv(method));
    else if (owns_function)
        function = sv_2mortal(pyo2sv(PyTuple_GET_ITEM(args, 0)));
    PUSHMARK(SP);
    if (object)
        XPUSHs(sv_2mortal(newRV_inc(SvRV(object))));
    for (Py_ssize_t i = first_argument; i < argc; i++)
        XPUSHs(sv_2mortal(pyo2sv(PyTuple_GET_ITEM(args, i))));
    if (kwargs) {
        Py_ssize_t position = 0;
        PyObject *key, *value;
        while (PyDict_Next(kwargs, &position, &key, &value)) {
            const char *name = PyUnicode_AsUTF8(key);
            if (name[0] == '_' && name[1] == '_')
                continue;
            XPUSHs(sv_2mortal(pyo2sv(key)));
            XPUSHs(sv_2mortal(pyo2sv(value)));
        }
    }
    PUTBACK;
    PYTHON_UNLOCK;

    returned = call_sv(function, context | G_EVAL | (method ? G_METHOD : 0));
    PYTHON_LOCK;
    result = consume_result(aTHX_ returned, context);

    PYTHON_UNLOCK;
    FREETMPS;
    LEAVE;
    PERL_UNPIN;
    ENTER_PYTHON;
    Py_XDECREF(method_name);
    return result;
}

PyObject *
call_perl(PyObject *method, SV *object, I32 context, PyObject *args, PyObject *kwargs)
{
    /* Keyword conversion can reenter Python or allow other threads to run. */
    PyObject *snapshot = kwargs ? PyDict_Copy(kwargs) : NULL;
    if (kwargs && !snapshot)
        return NULL;
    PyObject *result = call_perl_with_keywords(method, object, context, args, snapshot);
    Py_XDECREF(snapshot);
    return result;
}



#ifdef MULTI_PERL

#include "opcode.c"

static PyObject *
safecall(PyObject *self, PyObject *args, PyObject *keywds)
{
    char *root;
    char *op_mask;
    Py_ssize_t op_mask_len;
    char op_mask_buf[OP_MASK_BUF_SIZE];
    PyObject *realargs;
    PyObject *ret;
    GV *gv;
    dCTXP;

    if (!PyArg_ParseTuple(args, "ss#O!:safecall",
              &root, &op_mask, &op_mask_len,
              &PyTuple_Type, &realargs))
    return NULL;

    ENTER_PERL;
    SET_CUR_PERL;
    /* This code is adapted from Opcode::_safe_call_sv() */

    ENTER;
    if (op_mask_len != opset_len) {
        LEAVE;
        ENTER_PYTHON;
        PyErr_SetString(PyExc_ValueError, "Invalid opset: wrong size");
        return NULL;
    }
    opmask_addlocal(aTHX_ op_mask, op_mask_len, op_mask_buf);

    save_aptr(&PL_endav);
    PL_endav = (AV*)sv_2mortal((SV*)newAV()); /* ignore END blocks for now */

    save_hptr(&PL_defstash);        /* save current default stash    */
    save_hptr(&PL_curstash);
    /* the assignment to global defstash changes our sense of 'main'    */

    if (ctx->root_stash) {
    PL_defstash = PL_curstash = ctx->root_stash;
    }
    else {
    save_hptr(&ctx->root_stash);
    ctx->root_stash = PL_defstash;
    }

    PL_defstash = gv_stashpv(root, GV_ADDWARN); /* should exist already    */
    PL_curstash = PL_defstash;

    /* defstash must itself contain a main:: so we'll add that now    */
    /* take care with the ref counts (was cause of long standing bug)    */
    /* XXX I'm still not sure if this is right, GV_ADDWARN should warn!    */
    gv = gv_fetchpv("main::", GV_ADDWARN, SVt_PVHV);
    sv_free((SV*)GvHV(gv));
    GvHV(gv) = (HV*)SvREFCNT_inc(PL_defstash);

    /* %INC must be clean for use/require in compartment */
    save_hash(PL_incgv);
    GvHV(PL_incgv) = (HV*)SvREFCNT_inc(GvHV(gv_HVadd(gv_fetchpv("INC",TRUE,SVt_PVHV))));
    
    ENTER_PYTHON; /* just so call_perl can change it back :-( */
    ret = call_perl(0, 0, G_SCALAR, realargs, keywds);

    ENTER_PERL;
    LEAVE;

    ENTER_PYTHON;
    return ret;
}

static void
restore_unsafe_env(thread_ctx *ctx)
{
    PerlInterpreter *my_perl = ctx->perl->my_perl;
    PERL_UNUSED_VAR(my_perl);

    save_hptr(&PL_defstash);
    save_hptr(&PL_curstash);
    save_hptr(&ctx->root_stash);
    PL_defstash = PL_curstash = ctx->root_stash;
    ctx->root_stash = 0;

    /* Remove opmask */
    SAVEVPTR(PL_op_mask);
    PL_op_mask = 0;
}


static PyObject *
unsafe_call_perl(PyObject *method, SV* obj, I32 gimme,
         PyObject *args,
         PyObject *keywds)
{
    dCTXP;
    PyObject *res;
    int leave_needed = 0;
    if (ctx->root_stash) {
    /* reenter from safe, set back root */
    ENTER;
    leave_needed++;
    restore_unsafe_env(ctx);
    }
    res = call_perl(method, obj, gimme, args, keywds);
    if (leave_needed)
    LEAVE;  /* restore safe env */
    return res;
}

#define CALL_PERL          unsafe_call_perl
#define RESTORE_UNSAFE_ENV if (ctx->root_stash) restore_unsafe_env(ctx)
#else /* MULTI_PERL */

#define CALL_PERL          call_perl
#define RESTORE_UNSAFE_ENV /*empty*/

#endif /* MULTI_PERL */


static PyObject *
call(PyObject *self, PyObject *args, PyObject *keywds)
{
    return CALL_PERL(0, 0, G_SCALAR, args, keywds);
}


static PyObject *
call_tuple(PyObject *self, PyObject *args, PyObject *keywds)
{
    return CALL_PERL(0, 0, G_ARRAY, args, keywds);
}


static PyObject *
callm(PyObject *self, PyObject *args, PyObject *keywds)
{
    return CALL_PERL(Py_None, 0, G_SCALAR, args, keywds);
}


static PyObject *
callm_tuple(PyObject *self, PyObject *args, PyObject *keywds)
{
    return CALL_PERL(Py_None, 0, G_ARRAY, args, keywds);
}


static PyObject *
eval_source(PyObject *source, I32 context)
{
    Py_ssize_t length;
    const char *code = PyUnicode_AsUTF8AndSize(source, &length);
    PyObject *result;
    dCTXP;
    if (!code)
        return NULL;
    ENTER_PERL;
    SET_CUR_PERL;
    PERL_PIN;
    ENTER;
    SAVETMPS;
    save_scalar(PL_errgv);
    RESTORE_UNSAFE_ENV;
    SV *text = sv_2mortal(newSVpvn_utf8(code, length, 1));
    I32 returned = eval_sv(text, context);
    PYTHON_LOCK;
    result = consume_result(aTHX_ returned, context);
    PYTHON_UNLOCK;
    FREETMPS;
    LEAVE;
    PERL_UNPIN;
    ENTER_PYTHON;
    return result;
}

static PyObject *
eval(PyObject *self, PyObject *args, PyObject *kwargs)
{
    static char *names[] = {"code", "__wantarray__", NULL};
    PyObject *source, *wantarray = Py_False;
    if (PyTuple_GET_SIZE(args) > 1) {
        PyErr_SetString(PyExc_TypeError, "eval() accepts only one positional argument");
        return NULL;
    }
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "U|O:eval", names,
                                     &source, &wantarray))
        return NULL;
    I32 context = call_context(wantarray);
    return context < 0 ? NULL : eval_source(source, context);
}

static PyObject *
eval_tuple(PyObject *self, PyObject *source)
{
    return eval_source(source, G_ARRAY);
}

static PyObject *
require(PyObject *self, PyObject *args)
{
    char *module;
    SV *code;
    SV *res_sv;
    PyObject *res_pyo;
    STRLEN n_a;
    int errsv;
    dCTXP;

    ASSERT_LOCK_PYTHON;
  
    if (!PyArg_ParseTuple(args, "s:perl.require", &module))
    return NULL;

    ENTER_PERL;
    SET_CUR_PERL;
    PERL_PIN;

    ENTER;
    SAVETMPS;
    save_scalar(PL_errgv);
    RESTORE_UNSAFE_ENV;

    code = newSVpv("require ", 0);
    sv_catpv(code, module);

    res_sv = eval_pv(SvPVx(code, n_a), FALSE);
    SvREFCNT_dec(code);
    errsv = SvROK(ERRSV) || SvTRUE(ERRSV);

    PYTHON_LOCK;

    if (errsv) {
    propagate_errsv();
    res_pyo = NULL;
    }
    else {
    res_pyo = sv2pyo(res_sv);
    }

    PYTHON_UNLOCK;

    FREETMPS;
    LEAVE;
    PERL_UNPIN;

    ENTER_PYTHON;
    return res_pyo;
}


static PyObject *
defined(PyObject *self, PyObject *args)
{
    char *name;
    char type;
    SV* sv;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    if (!PyArg_ParseTuple(args, "s:perl.defined", &name))
    return NULL;
    ENTER_PERL;
    SET_CUR_PERL;

    ENTER;
    RESTORE_UNSAFE_ENV;

    if (isIDFIRST(*name)) {
    type = '&';
    }
    else {
    type = *name;
    name++;
    }

    if (*name) {
    switch (type) {
    case '$': sv =      get_sv(name, 0); break;
    case '@': sv = (SV*)get_av(name, 0); break;
    case '%': sv = (SV*)get_hv(name, 0); break;
    case '&': sv = (SV*)get_cv(name, 0); break;
    default:
        LEAVE;
        ENTER_PYTHON;
        PyErr_Format(PerlError, "Bad type spec '%c'", type);
        return NULL;
    }
    }
    else {
    LEAVE;
    ENTER_PYTHON;
    PyErr_Format(PerlError, "Missing identifier name");
    return NULL;
    }
    LEAVE;
    ENTER_PYTHON;
    return Py_BuildValue("i", (sv != 0));
}


static PyObject *
get_ref(PyObject *self, PyObject *args, PyObject *keywds)
{
    char *name;
    PyObject *create_arg = Py_False;
    char type;
    SV* sv;
    PyObject* pyo;
    static char *kwlist[] = { "name", "create", NULL };
    dCTXP;

    ASSERT_LOCK_PYTHON;

    /* Establish 'name' and 'create' */
    if (!PyArg_ParseTupleAndKeywords(args, keywds, "s|O:perl.get_ref", kwlist,
                     &name, &create_arg))
        return NULL;
    int create = PyObject_IsTrue(create_arg);
    if (create < 0)
        return NULL;

    PERL_LOCK;
    SET_CUR_PERL;

    ENTER;
    RESTORE_UNSAFE_ENV;

    /* We assume that none of the stuff below can trigger perl code to
     * start running, so it is safe to hold both locks while doing this work.
     */

    if (isIDFIRST(*name)) {
    type = '&';
    }
    else {
    type = *name;
    name++;
    }

    if (*name) {
    switch (type) {
    case '$': sv =      get_sv(name, create); break;
    case '@': sv = (SV*)get_av(name, create); break;
    case '%': sv = (SV*)get_hv(name, create); break;
    case '&': sv = (SV*)get_cv(name, create); break;
    default:
        LEAVE;
        PERL_UNLOCK;
        PyErr_Format(PerlError, "Bad type spec '%c'", type);
        return NULL;
    }
    if (!sv) {
        LEAVE;
        PERL_UNLOCK;
        PyErr_Format(PerlError, "No perl object named %s", name);
        return NULL;
    }
    SvREFCNT_inc(sv);
    }
    else {
    switch (type) {
    case '$': sv =      newSV(0); break;
    case '@': sv = (SV*)newAV();  break;
    case '%': sv = (SV*)newHV();  break;
    default:
        LEAVE;
        PERL_UNLOCK;
        PyErr_Format(PerlError, "Bad type spec '%c'", type);
        return NULL;
    }
    }

    sv = newRV_noinc(sv);
    pyo = PySVRV_New(sv);
    SvREFCNT_dec(sv);  /* since PySVRV_New incremented it */
    LEAVE;

    PERL_UNLOCK;
    ASSERT_LOCK_PYTHON;

    return pyo;
}


static PyObject *
array(PyObject *self, PyObject *args)
{
    PyObject *argument;
    PyObject *items;
    PyObject *result;
    AV *av;
    SV *reference;
    dCTXP;

    if (!PyArg_ParseTuple(args, "O:perl.array", &argument))
        return NULL;
    items = PySequence_Tuple(argument);
    if (!items)
        return NULL;

    PERL_LOCK;
    SET_CUR_PERL;
    av = newAV();
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(items); i++)
        av_push(av, pyo2sv(PyTuple_GET_ITEM(items, i)));
    reference = newRV_noinc((SV *)av);
    result = PySVRV_New(reference);
    PYTHON_UNLOCK;
    SvREFCNT_dec(reference);
    ENTER_PYTHON;
    Py_DECREF(items);
    return result;
}

static PyObject *
release_handles(PyObject *module, PyObject *ignored)
{
    pyperl_clear_handles(PyModule_GetState(module));
    Py_RETURN_NONE;
}

static PyMethodDef PerlMethods[] = {
    {"_release_handles", release_handles, METH_NOARGS, NULL},
    { "call",        (PyCFunction)(void (*)(void))call,        METH_VARARGS|METH_KEYWORDS},
    { "call_tuple",  (PyCFunction)(void (*)(void))call_tuple,  METH_VARARGS|METH_KEYWORDS},
    { "callm",       (PyCFunction)(void (*)(void))callm,       METH_VARARGS|METH_KEYWORDS},
    { "callm_tuple", (PyCFunction)(void (*)(void))callm_tuple, METH_VARARGS|METH_KEYWORDS},
#ifdef MULTI_PERL
    { "safecall",    (PyCFunction)(void (*)(void))safecall,    METH_VARARGS|METH_KEYWORDS},
#endif
    { "eval",        (PyCFunction)(void (*)(void))eval, METH_VARARGS | METH_KEYWORDS},
    { "eval_tuple",  eval_tuple,  METH_O},
    { "require",     require,     METH_VARARGS},
    { "defined",     defined,     METH_VARARGS},
    { "get_ref",     (PyCFunction)(void (*)(void))get_ref,     METH_VARARGS|METH_KEYWORDS},
    { "array",       array,       METH_VARARGS},
    { NULL, NULL } /* Sentinel */
};


#define STATE_KEY "_pyperl.native_module"

bridge_state *
pyperl_state(void)
{
    PyObject *module = PySys_GetObject(STATE_KEY);
    /* All callers have entered through this interpreter's initialized module. */
    return PyModule_GetState(module);
}

static int
prepare_runtime(void)
{
    static int initialized;
#if PY_VERSION_HEX < 0x03070000
    PyEval_InitThreads();
#endif
    int status = 0;
    lang_lock_init();
    PERL_LOCK;
    if (!initialized) {
        status = initialize_perl_runtime();
        if (status == 0) {
#ifdef MULTI_PERL
            thrd_ctx_init(started_from_perl ? PERL_GET_CONTEXT : NULL);
#else
            PerlInterpreter *p = started_from_perl ? PERL_GET_CONTEXT : create_perl();
            if (!p)
                status = -1;
#ifdef USE_ITHREADS
            else
                main_perl = p;
#endif
#endif
        }
        initialized = status == 0;
    }
    PERL_UNLOCK;
    return status;
}

static int
module_traverse(PyObject *module, visitproc visit, void *arg)
{
    bridge_state *state = PyModule_GetState(module);
    Py_VISIT(state->error);
    Py_VISIT(state->reference_type);
    Py_VISIT(state->binary_strings);
    return 0;
}

static int
module_clear(PyObject *module)
{
    bridge_state *state = PyModule_GetState(module);
    pyperl_clear_handles(state);
    Py_CLEAR(state->error);
    Py_CLEAR(state->reference_type);
    Py_CLEAR(state->binary_strings);
    return 0;
}

static void
module_free(void *module)
{
    module_clear((PyObject *)module);
}

static int
module_exec(PyObject *module)
{
    bridge_state *state = PyModule_GetState(module);
    state->interpreter = PyInterpreterState_Get();
#ifdef MULTI_PERL
    if (state->interpreter != PyInterpreterState_Main()) {
        PyErr_SetString(PyExc_ImportError, "Python subinterpreters require a shared Perl build");
        return -1;
    }
#endif
    if (prepare_runtime() < 0)
        return -1;
    state->reference_type = pyperl_reference_type(module);
    state->error = PyErr_NewException("perl.PerlError", NULL, NULL);
    if (!state->reference_type || !state->error || initialize_protocols(module) < 0 ||
        PyModule_AddObjectRef(module, "PerlError", state->error) < 0 ||
        PyModule_AddObjectRef(module, "Reference", state->reference_type) < 0)
        return -1;
#ifdef BOOT_FROM_PERL
    const int embeds_python = 1;
#else
    const int embeds_python = 0;
#endif
#ifdef MULTI_PERL
    const int multi_perl = 1;
#else
    const int multi_perl = 0;
#endif
    if (PyModule_AddIntConstant(module, "BOOT_FROM_PERL", embeds_python) < 0 ||
        PyModule_AddIntConstant(module, "MULTI_PERL", multi_perl) < 0)
        return -1;
    PyObject *atexit = PyImport_ImportModule("atexit");
    PyObject *cleanup = PyObject_GetAttrString(module, "_release_handles");
    PyObject *registered = atexit && cleanup
        ? PyObject_CallMethod(atexit, "register", "O", cleanup) : NULL;
    Py_XDECREF(cleanup);
    Py_XDECREF(atexit);
    if (!registered)
        return -1;
    Py_DECREF(registered);
    return PySys_SetObject(STATE_KEY, module);
}

#if PY_VERSION_HEX >= 0x03050000
static PyModuleDef_Slot module_slots[] = {
    {Py_mod_exec, module_exec},
#if defined(Py_GIL_DISABLED) && !defined(MULTI_PERL)
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
#endif
#if PY_VERSION_HEX >= 0x030C0000
#ifdef MULTI_PERL
    {Py_mod_multiple_interpreters, Py_MOD_MULTIPLE_INTERPRETERS_NOT_SUPPORTED},
#else
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
#endif
#endif
    {0, NULL}
};

#endif

static struct PyModuleDef ModuleDef = {
    PyModuleDef_HEAD_INIT,
    .m_name = "perl",
    .m_size = sizeof(bridge_state),
    .m_methods = PerlMethods,
#if PY_VERSION_HEX >= 0x03050000
    .m_slots = module_slots,
#endif
    .m_traverse = module_traverse,
    .m_clear = module_clear,
    .m_free = module_free,
};

PyMODINIT_FUNC
PyInit_perl(void)
{
#if PY_VERSION_HEX >= 0x03050000
    return PyModuleDef_Init(&ModuleDef);
#else
    PyObject *module = PyModule_Create(&ModuleDef);
    if (module && module_exec(module) < 0)
        Py_CLEAR(module);
    return module;
#endif
}

#ifdef BOOT_FROM_PERL
static void
finish_host_python(pTHX_ void *unused)
{
    dCTX;
    ENTER_PYTHON;
#if PY_VERSION_HEX >= 0x03060000
    if (Py_FinalizeEx() < 0)
        Perl_warn(aTHX_ "Could not flush Python streams during shutdown");
#else
    Py_Finalize();
#endif
}

void
pyperl_start_python(pTHX)
{
    SV *directory = get_sv("Python::Object::module_dir", 0);
    PyObject *path, *module;
    const char *program = PYPERL_EXECUTABLE;
    if (started_from_perl)
        croak("An earlier attempt to initialize embedded Python failed");
    if (!directory || !SvOK(directory))
        croak("Cannot locate the PyPerl modules");
    if (PyImport_AppendInittab("perl", PyInit_perl) < 0)
        croak("Cannot register the built-in perl module");

    started_from_perl = 1;
    /* Outside the build environment, let CPython locate a matching runtime. */
    if (PerlLIO_access(program, 0) != 0)
        program = "python" Py_STRINGIFY(PY_MAJOR_VERSION) "." Py_STRINGIFY(PY_MINOR_VERSION);
#if PY_VERSION_HEX >= 0x03080000
    PyConfig config;
    PyStatus status;
    PyConfig_InitPythonConfig(&config);
    config.install_signal_handlers = 0;
    status = PyConfig_SetBytesString(&config, &config.program_name, program);
    if (!PyStatus_Exception(status))
        status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status))
        croak("Cannot start embedded Python: %s",
              status.err_msg ? status.err_msg : "initialization interrupted");
#else
    size_t length = mbstowcs(NULL, program, 0);
    if (length == (size_t)-1)
        croak("Cannot decode the Python program name");
    /* CPython retains this pointer until interpreter shutdown. */
    static wchar_t *program_name;
    program_name = PyMem_RawMalloc((length + 1) * sizeof(*program_name));
    if (!program_name)
        croak("Cannot store the Python program name");
    mbstowcs(program_name, program, length + 1);
    Py_SetProgramName(program_name);
    Py_InitializeEx(0);
    PyEval_InitThreads();
#endif
    path = PyUnicode_DecodeFSDefault(SvPV_nolen(directory));
    PyObject *sys_module = path ? PyImport_ImportModule("sys") : NULL;
    PyObject *search_path = sys_module ? PyObject_GetAttrString(sys_module, "path") : NULL;
    Py_XDECREF(sys_module);
    int path_status = search_path ? PyList_Insert(search_path, 0, path) : -1;
    Py_XDECREF(search_path);
    Py_XDECREF(path);
    if (path_status < 0) {
        PyErr_Print();
        croak("Cannot add the PyPerl directory to Python's search path");
    }
    module = PyImport_ImportModule("perl");
    if (!module) {
        PyErr_Print();
        croak("Cannot initialize the Python interface to the host Perl");
    }
    Py_DECREF(module);
    call_atexit(finish_host_python, NULL);
    {
        dCTX;
        ENTER_PERL;
    }
}
#endif
