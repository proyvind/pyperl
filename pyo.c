/* Ownership of Python objects retained by Perl. */
#include <Python.h>
#include <EXTERN.h>
#include <perl.h>

#include "pyo.h"
#include "lang_lock.h"
#include "thrd_ctx.h"
#include "perlmodule.h"

static int free_python_object(pTHX_ SV *, MAGIC *);
static int free_python_error(pTHX_ SV *, MAGIC *);

static MGVTBL object_magic = {.svt_free = free_python_object};
static MGVTBL error_magic = {.svt_free = free_python_error};

static int
free_python_object(pTHX_ SV *sv, MAGIC *magic)
{
    PyObject *object;
    if (!Py_IsInitialized())
        return 0;
    dCTX;

    memcpy(&object, magic->mg_ptr, sizeof(object));
    bool has_gil = PyGILState_Check();
    if (!has_gil)
        PYTHON_LOCK;
    Py_DECREF(object);
    if (!has_gil)
        PYTHON_UNLOCK;
    return 0;
}

static int
free_python_error(pTHX_ SV *sv, MAGIC *magic)
{
    PerlPyErr *error = (PerlPyErr *)magic->mg_ptr;
    if (!Py_IsInitialized())
        return 0;
    dCTX;

    bool has_gil = PyGILState_Check();
    if (!has_gil)
        PYTHON_LOCK;
    Py_XDECREF(error->type);
    Py_XDECREF(error->value);
    Py_XDECREF(error->traceback);
    if (!has_gil)
        PYTHON_UNLOCK;
    return 0;
}

SV *
newPerlPyObject_noinc(PyObject *object)
{
    dCTXP;
    SV *reference = newSV(0);
    SV *inner = newSVrv(reference, "Python::Object");
    sv_magicext(inner, NULL, PERL_MAGIC_ext, &object_magic,
                (const char *)&object, sizeof(object));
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
    MAGIC *magic;
    PyObject *object;

    if (!SvROK(reference) || !SvOBJECT(SvRV(reference)))
        return NULL;
    magic = mg_findext(SvRV(reference), PERL_MAGIC_ext, &object_magic);
    if (!magic)
        return NULL;
    memcpy(&object, magic->mg_ptr, sizeof(object));
    return object;
}

PyObject *
PerlPyObject_pyo(SV *reference)
{
    PyObject *object = PerlPyObject_pyo_or_null(reference);
    if (!object)
        croak("Not a Python::Object");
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
    sv_magicext(SvRV(target), NULL, PERL_MAGIC_ext, &object_magic,
                (const char *)&object, sizeof(object));
}

SV *
newPerlPyErr(PerlPyErr **error)
{
    dCTXP;
    SV *reference = newSV(0);
    SV *inner = newSVrv(reference, "Python::Err");
    PerlPyErr initial = {NULL, NULL, NULL};
    MAGIC *magic = sv_magicext(inner, NULL, PERL_MAGIC_ext, &error_magic,
                               (const char *)&initial, sizeof(initial));
    *error = (PerlPyErr *)magic->mg_ptr;
    return reference;
}

PerlPyErr *
PerlPyErr_from_sv(SV *reference)
{
    dCTXP;
    if (SvROK(reference) && SvOBJECT(SvRV(reference))) {
        MAGIC *magic = mg_findext(SvRV(reference), PERL_MAGIC_ext, &error_magic);
        if (magic)
            return (PerlPyErr *)magic->mg_ptr;
    }
    return NULL;
}
