#define PY_SSIZE_T_CLEAN
/* Copyright 2000-2001 ActiveState
 * Hash operations for perl.Reference.
 */

#include "pycompat.h"
#include <EXTERN.h>
#include <perl.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "thrd_ctx.h"
#include "svrv_object.h"
#include "svrv_collections.h"
#include "perlmodule.h"
#include "lang_lock.h"
#include "lang_map.h"
#include "try_perlapi.h"

static int
hash_key_check(PyObject *key)
{
    if (!PyUnicode_Check(key) && !PyBytes_Check(key)) {
        PyErr_SetString(PyExc_TypeError, "perl hash key must be string");
        return 0;
    }
    if (PyUnicode_Check(key) && !PyUnicode_AsUTF8(key))
        return 0;
    return 1;
}

int
svrv_hash_contains(HV *hash, PyObject *key)
{
    dCTXP;
    if (!hash_key_check(key))
        return -1;

    PERL_LOCK;
    SV *perl_key = pyo2sv(key);
    PYTHON_UNLOCK;
    int exists = try_hash_exists(hash, perl_key);
    SvREFCNT_dec(perl_key);
    ENTER_PYTHON;
    return exists;
}

static PyObject *
pysvrv_has_key(PySVRV *self, PyObject *args)
{
    PyObject *key;
    int exists;
    dCTXP;
    if (!PyArg_ParseTuple(args, "O:has_key", &key))
        return NULL;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    exists = svrv_hash_contains((HV *)SvRV(self->rv), key);
    return exists < 0 ? NULL : PyBool_FromLong(exists);
}

static PyObject *
hash_list(PySVRV *self, HashProjection projection)
{
    AV *entries;
    PyObject *result = NULL;
    dCTXP;

    CHECK_OWNED_PY;
    SET_CUR_PERL;
    ENTER_PERL;
    if (try_hash_entries((HV *)SvRV(self->rv), projection, &entries) == 0) {
        SSize_t stride = projection == HASH_ITEMS ? 2 : 1;
        SSize_t count = av_count(entries) / stride;
        PYTHON_LOCK;
        result = PyList_New(count);
        for (SSize_t i = 0; result && i < count; i++) {
            PyObject *item = sv2pyo(*av_fetch(entries, stride * i, 0));
            if (item && projection == HASH_ITEMS) {
                PyObject *key = item;
                PyObject *value = sv2pyo(*av_fetch(entries, stride * i + 1, 0));
                item = value ? PyTuple_Pack(2, key, value) : NULL;
                Py_DECREF(key);
                Py_XDECREF(value);
            }
            if (item)
                PyList_SET_ITEM(result, i, item);
            else
                Py_CLEAR(result);
        }
        PYTHON_UNLOCK;
        SvREFCNT_dec((SV *)entries);
    }
    ENTER_PYTHON;
    return result;
}

static PyObject *
pysvrv_keys(PySVRV *self, PyObject *ignored)
{
    return hash_list(self, HASH_KEYS);
}

static PyObject *
pysvrv_values(PySVRV *self, PyObject *ignored)
{
    return hash_list(self, HASH_VALUES);
}

static PyObject *
pysvrv_items(PySVRV *self, PyObject *ignored)
{
    return hash_list(self, HASH_ITEMS);
}

PyObject *
svrv_hash_iter(PySVRV *self)
{
    PyObject *keys = hash_list(self, HASH_KEYS);
    if (!keys)
        return NULL;
    PyObject *iter = PyObject_GetIter(keys);
    Py_DECREF(keys);
    return iter;
}

int
svrv_hash_assign(HV *hv, PyObject *key, PyObject *val)
{
    dCTXP;
    int status;
    if (!hash_key_check(key))
        return -1;
    PERL_LOCK;
    SV *perl_key = pyo2sv(key);
    SV *value = val ? pyo2sv(val) : NULL;
    PYTHON_UNLOCK;
    if (val)
        status = try_hash_store(hv, perl_key, value);
    else {
        int found = try_hash_delete(hv, perl_key);
        status = found > 0 ? 0 : -1;
    }
    SvREFCNT_dec(value);
    SvREFCNT_dec(perl_key);
    ENTER_PYTHON;
    if (status < 0 && !PyErr_Occurred())
        PyErr_SetObject(PyExc_KeyError, key);
    return status;
}

static PyObject *
pysvrv_update(PySVRV *self, PyObject *args)
{
    PyObject *mapping;
    PyObject *dict;
    PyObject *key, *value;
    Py_ssize_t position = 0;
    dCTXP;

    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "O:update", &mapping))
        return NULL;
    dict = PyObject_CallOneArg((PyObject *)&PyDict_Type, mapping);
    if (!dict)
        return NULL;
    while (PyDict_Next(dict, &position, &key, &value)) {
        if (!hash_key_check(key)) {
            Py_DECREF(dict);
            return NULL;
        }
    }

    position = 0;
    while (PyDict_Next(dict, &position, &key, &value)) {
        SET_CUR_PERL;
        if (svrv_hash_assign((HV *)SvRV(self->rv), key, value) < 0) {
            Py_DECREF(dict);
            return NULL;
        }
    }
    Py_DECREF(dict);
    return Py_NewRef(Py_None);
}

static PyObject*
pysvrv_clear(PySVRV *self, PyObject *args)
{
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(self->kind == SVt_PVHV);
    int status = try_hash_clear((HV *)SvRV(self->rv));

    ENTER_PYTHON;
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
pysvrv_copy(PySVRV *self, PyObject *args)
{
    AV *entries;
    PyObject *result = NULL;
    dCTXP;

    CHECK_OWNED_PY;
    ENTER_PERL;
    SET_CUR_PERL;
    if (try_hash_entries((HV *)SvRV(self->rv), HASH_ITEMS, &entries) == 0) {
        HV *copy = newHV();
        SSize_t count = av_count(entries);
        for (SSize_t i = 0; i < count; i += 2) {
            SV *key = *av_fetch(entries, i, 0);
            SV *value = SvREFCNT_inc(*av_fetch(entries, i + 1, 0));
            if (!hv_store_ent(copy, key, value, 0))
                SvREFCNT_dec(value);
        }
        SvREFCNT_dec((SV *)entries);
        SV *reference = newRV_noinc((SV *)copy);
        PYTHON_LOCK;
        result = PySVRV_New(reference);
        PYTHON_UNLOCK;
        SvREFCNT_dec(reference);
    }
    ENTER_PYTHON;
    return result;
}

PyObject *
svrv_hash_get(HV *hash, PyObject *key, PyObject *fallback)
{
    dCTXP;
    if (!hash_key_check(key))
        return NULL;

    PERL_LOCK;
    SV *perl_key = pyo2sv(key);
    PYTHON_UNLOCK;
    SV *value = NULL;
    int status = try_hash_fetch(hash, perl_key, &value);
    PYTHON_LOCK;
    PyObject *item = status < 0 ? NULL :
        value ? sv2pyo(value) : Py_XNewRef(fallback);
    if (!item && !PyErr_Occurred())
        PyErr_SetObject(PyExc_KeyError, key);
    PYTHON_UNLOCK;
    SvREFCNT_dec(value);
    SvREFCNT_dec(perl_key);
    ENTER_PYTHON;
    return item;
}

static PyObject *
pysvrv_get(PySVRV *self, PyObject *args)
{
    PyObject *key, *fallback = Py_None;
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    if (!PyArg_ParseTuple(args, "O|O:get", &key, &fallback))
        return NULL;
    return svrv_hash_get((HV *)SvRV(self->rv), key, fallback);
}

PyMethodDef svrv_hash_methods[] = {
    {"has_key",	(PyCFunction)pysvrv_has_key, METH_VARARGS},
    {"keys",	(PyCFunction)pysvrv_keys,    METH_NOARGS},
    {"items",	(PyCFunction)pysvrv_items,   METH_NOARGS},
    {"values",	(PyCFunction)pysvrv_values,  METH_NOARGS},
    {"update",	(PyCFunction)pysvrv_update,  METH_VARARGS},
    {"clear",	(PyCFunction)pysvrv_clear,   METH_NOARGS},
    {"copy",	(PyCFunction)pysvrv_copy,    METH_NOARGS},
    {"get",     (PyCFunction)pysvrv_get,     METH_VARARGS},
    {NULL, NULL}
};

#ifdef __cplusplus
}
#endif
