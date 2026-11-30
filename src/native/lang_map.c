#define PY_SSIZE_T_CLEAN
/* Copyright 2000-2001 ActiveState
 *
 * This file contains various conversion function to map
 * between perl and python datatypes.
 */

#include "pycompat.h"
#include <EXTERN.h>
#include <perl.h>

#include "lang_map.h"
#include "lang_lock.h"
#include "thrd_ctx.h"
#include "svrv_object.h"
#include "pyo.h"
#include "try_perlapi.h"

/* when the pyo2sv or sv2py functions are called, both the perl and the python
 * lock need to be held.  These functions must guaranty that they will not
 * trigger execution of any perl or python code (like stringify overload or
 * attribute access), but only execute pure api calls.
 */

SV*
pyo2sv(PyObject *o)
{
    dCTXP;

    ASSERT_LOCK_BOTH;

    if (o == Py_None) {
	return newSV(0);
    }
    else if (PyUnicode_Check(o)) {
        Py_ssize_t length;
        const char *text = PyUnicode_AsUTF8AndSize(o, &length);
        if (!text) {
            PyErr_Clear();
            return newPerlPyObject_inc(o);
        }
        return newSVpvn_utf8(text, length, 1);
    }
    else if (PyBytes_Check(o)) {
        return newSVpvn(PyBytes_AS_STRING(o), PyBytes_GET_SIZE(o));
    }
#ifdef SvIsBOOL
    else if (PyBool_Check(o)) {
        return newSVsv(boolSV(o == Py_True));
    }
#endif
    else if (PyLong_Check(o)) {
        int overflow;
        long long number = PyLong_AsLongLongAndOverflow(o, &overflow);
        if (!overflow && number >= IV_MIN && number <= IV_MAX)
            return newSViv((IV)number);
        if (overflow >= 0) {
            unsigned long long positive = PyLong_AsUnsignedLongLong(o);
            if (!PyErr_Occurred() && positive <= UV_MAX)
                return newSVuv((UV)positive);
            PyErr_Clear();
        }
        return newPerlPyObject_inc(o);
    }
    else if (PyFloat_Check(o)) {
	return newSVnv(PyFloat_AsDouble(o));
    }
    else if (PySVRV_Check(o) && pyperl_reference_local((PySVRV *)o))
    {
	return newRV_inc(SvRV(PySVRV_RV(o)));
    }
    else {
	return newPerlPyObject_inc(o);
    }
}




int
initialize_protocols(PyObject *module)
{
    PyObject *helpers = PyImport_ImportModule("_pyperl_bootstrap");
    if (!helpers)
        return -1;
    bridge_state *state = PyModule_GetState(module);
    state->binary_strings = PyObject_GetAttrString(helpers, "_binary_strings");
    const char *names[] = {"byte_strings", "dup_handle"};
    if (state->binary_strings) {
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            PyObject *helper = PyObject_GetAttrString(helpers, names[i]);
            if (!helper || PyModule_AddObjectRef(module, names[i], helper) < 0) {
                Py_XDECREF(helper);
                Py_CLEAR(state->binary_strings);
                break;
            }
            Py_DECREF(helper);
        }
    }
    Py_DECREF(helpers);
    return state->binary_strings ? 0 : -1;
}

static PyObject *
scalar_string(SV *value)
{
    STRLEN length;
    const char *text = SvPV(value, length);
    if (!SvUTF8(value)) {
        PyObject *mode;
        if (PyContextVar_Get(pyperl_state()->binary_strings, Py_False, &mode) < 0)
            return NULL;
        bool binary = mode == Py_True;
        Py_DECREF(mode);
        if (binary)
            return PyBytes_FromStringAndSize(text, length);
    }
    PyObject *result = PyUnicode_DecodeUTF8(text, length, "strict");

    if (!result && !SvUTF8(value) && PyErr_ExceptionMatches(PyExc_UnicodeDecodeError)) {
        PyErr_Clear();
        result = PyBytes_FromStringAndSize(text, length);
    }
    return result;
}

PyObject *
sv2pyo(SV *sv)
{
    PyObject *object;
    dCTXP;

    ASSERT_LOCK_BOTH;
#ifdef SvIsBOOL
    if (SvIsBOOL(sv))
        return PyBool_FromLong(SvTRUE(sv));
#endif
    if (SvPOK(sv))
        return scalar_string(sv);
    if (SvNOK(sv))
        return PyFloat_FromDouble(SvNV(sv));
    if (SvIOK(sv)) {
        if (SvIsUV(sv))
            return PyLong_FromUnsignedLongLong(SvUV(sv));
        return PyLong_FromLongLong(SvIV(sv));
    }
    if (SvROK(sv)) {
        object = PerlPyObject_pyo_or_null(sv);
        if (!object && PerlPyObject_uncopyable(sv)) {
            PyErr_SetString(PyExc_TypeError, "Python object cannot be copied into this Perl ithread");
            return NULL;
        }
        return object ? Py_NewRef(object) : PySVRV_New(sv);
    }
    if (!SvOK(sv))
        return Py_NewRef(Py_None);
    return scalar_string(sv);
}

/* Both runtimes are held on entry and return. Plain scalars can be read in
   place. A tied fetch may call Perl, and a reference must survive conversion. */
PyObject *
pyperl_array_value(AV *array, SSize_t index)
{
    dCTXP;
    if (!SvMAGICAL((SV *)array)) {
        SV **slot = av_fetch(array, index, 0);
        if (!slot)
            return Py_NewRef(Py_None);
        if (!SvGMAGICAL(*slot) && !SvROK(*slot))
            return sv2pyo(*slot);
    }

    SV *value = NULL;
    PYTHON_UNLOCK;
    int status = try_array_fetch(array, index, &value);
    PYTHON_LOCK;
    if (status < 0)
        return NULL;
    if (!value)
        return Py_NewRef(Py_None);
    PyObject *item = sv2pyo(value);
    PYTHON_UNLOCK;
    SvREFCNT_dec(value);
    PYTHON_LOCK;
    return item;
}
