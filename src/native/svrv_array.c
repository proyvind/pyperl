#define PY_SSIZE_T_CLEAN
/* Copyright 2000-2001 ActiveState
 * Array operations for perl.Reference.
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

/* NULL without an exception denotes an out-of-bounds index. */
static PyObject *
array_lookup(AV *array, Py_ssize_t index)
{
    dCTXP;
    PERL_LOCK;
    SET_CUR_PERL;
    SSize_t size;
    if (SvMAGICAL((SV *)array)) {
        PYTHON_UNLOCK;
        size = try_array_len(array);
        PYTHON_LOCK;
    } else {
        size = av_count(array);
    }
    if (size >= 0 && index < 0)
        index += size;
    PyObject *item = index >= 0 && index < size ? pyperl_array_value(array, index) : NULL;
    PERL_UNLOCK;
    return item;
}

static PyObject *
array_item(AV *array, Py_ssize_t index)
{
    PyObject *item = array_lookup(array, index);
    if (!item && !PyErr_Occurred())
        PyErr_SetString(PyExc_IndexError, "perl array index out of range");
    return item;
}

static int
mutate_array(PySVRV *self, Py_ssize_t offset, Py_ssize_t remove,
             PyObject *items)
{
    dCTXP;
    PERL_LOCK;
    SET_CUR_PERL;
    AV *av = (AV *)SvRV(self->rv);
    AV *replacement = NULL;
    if (items) {
        replacement = newAV();
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(items); i++)
            av_push(replacement, pyo2sv(PyTuple_GET_ITEM(items, i)));
    }
    PYTHON_UNLOCK;
    SSize_t size = try_array_len(av);
    int status = -1;
    if (size >= 0) {
        if (offset < 0)
            offset += size;
        if (remove == 1 && (offset < 0 || offset >= size)) {
            PYTHON_LOCK;
            PyErr_SetString(PyExc_IndexError, "perl array index out of range");
            PYTHON_UNLOCK;
        }
        else {
            offset = Py_MIN(Py_MAX(offset, 0), size);
            status = try_array_splice(av, offset, Py_MIN(remove, size - offset), replacement);
        }
    }
    SvREFCNT_dec((SV *)replacement);
    ENTER_PYTHON;
    return status;
}

static PyObject *
pysvrv_append(PySVRV *self, PyObject *value)
{
    dCTX;
    CHECK_OWNED_PY;
    PyObject *items = PyTuple_Pack(1, value);
    if (!items)
        return NULL;
    int status = mutate_array(self, PY_SSIZE_T_MAX, 0, items);
    Py_DECREF(items);
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
pysvrv_insert(PySVRV *self, PyObject *args)
{
    Py_ssize_t index;
    PyObject *value;
    PyObject *items;
    dCTX;

    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "nO:insert", &index, &value))
        return NULL;
    items = PyTuple_Pack(1, value);
    if (!items)
        return NULL;
    int status = mutate_array(self, index, 0, items);
    Py_DECREF(items);
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
pysvrv_extend(PySVRV *self, PyObject *args)
{
    PyObject *sequence;
    PyObject *items;
    dCTX;

    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "O:extend", &sequence))
        return NULL;
    items = PySequence_Tuple(sequence);
    if (!items)
        return NULL;
    int status = mutate_array(self, PY_SSIZE_T_MAX, 0, items);
    Py_DECREF(items);
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
pysvrv_pop(PySVRV *self, PyObject *args)
{
    Py_ssize_t index = -1;
    PyObject *item;
    dCTXP;

    CHECK_OWNED_PY;
    SET_CUR_PERL;
    if (!PyArg_ParseTuple(args, "|n:pop", &index))
        return NULL;

    PERL_LOCK;
    item = array_item((AV *)SvRV(self->rv), index);
    if (item && mutate_array(self, index, 1, NULL) < 0)
        Py_CLEAR(item);
    PERL_UNLOCK;
    return item;
}

static Py_ssize_t
array_find(AV *av, PyObject *value, bool count_matches)
{
    Py_ssize_t count = 0;
    for (Py_ssize_t index = 0;; index++) {
        PyObject *item = array_lookup(av, index);
        if (!item)
            return count_matches && !PyErr_Occurred() ? count : -1;
        int equal = PyObject_RichCompareBool(item, value, Py_EQ);
        Py_DECREF(item);
        if (equal < 0)
            return -1;
        if (equal) {
            if (!count_matches)
                return index;
            count++;
        }
    }
}

static PyObject *
pysvrv_remove(PySVRV *self, PyObject *value)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    PERL_LOCK;
    Py_ssize_t index = array_find((AV *)SvRV(self->rv), value, false);
    if (index < 0) {
        PERL_UNLOCK;
        if (!PyErr_Occurred())
            PyErr_SetString(PyExc_ValueError, "perlarray.remove(x): x not in list");
        return NULL;
    }
    int status = mutate_array(self, index, 1, NULL);
    PERL_UNLOCK;
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
pysvrv_index(PySVRV *self, PyObject *value)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    Py_ssize_t index = array_find((AV *)SvRV(self->rv), value, false);
    if (index < 0) {
        if (!PyErr_Occurred())
            PyErr_SetString(PyExc_ValueError, "perlarray.index(x): x not in list");
        return NULL;
    }
    return PyLong_FromSsize_t(index);
}

static PyObject *
pysvrv_count(PySVRV *self, PyObject *value)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    Py_ssize_t count = array_find((AV *)SvRV(self->rv), value, true);
    return count < 0 ? NULL : PyLong_FromSsize_t(count);
}

static PyObject *
replace_array(PySVRV *self, PyObject *list)
{
    PyObject *items = PyList_AsTuple(list);
    if (!items)
        return NULL;
    int status = mutate_array(self, 0, PY_SSIZE_T_MAX, items);
    Py_DECREF(items);
    return status < 0 ? NULL : Py_NewRef(Py_None);
}

static PyObject *
pysvrv_reverse(PySVRV *self, PyObject *ignored)
{
    dCTX;
    CHECK_OWNED_PY;
    PyObject *list = PySequence_List((PyObject *)self);
    if (!list)
        return NULL;
    PyObject *result = PyList_Reverse(list) < 0 ? NULL : replace_array(self, list);
    Py_DECREF(list);
    return result;
}

static PyObject *
pysvrv_sort(PySVRV *self, PyObject *args, PyObject *kwargs)
{
    dCTX;
    CHECK_OWNED_PY;
    PyObject *list = PySequence_List((PyObject *)self);
    if (!list)
        return NULL;
    PyObject *sort = PyObject_GetAttrString(list, "sort");
    PyObject *sorted = sort ? PyObject_Call(sort, args, kwargs) : NULL;
    Py_XDECREF(sort);
    PyObject *result = sorted ? replace_array(self, list) : NULL;
    Py_XDECREF(sorted);
    Py_DECREF(list);
    return result;
}

/* only useful for debugging (and test suite) */
static PyObject*
pysvrv_av_alloc(PySVRV *self, PyObject *args)
{
    AV* av;
    PyObject *t;
    long left, middle, right;

    dCTXP;

    ASSERT_LOCK_PYTHON;
    SET_CUR_PERL;
    CHECK_OWNED_PY;


    ENTER_PERL;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);

    left = AvARRAY(av) - AvALLOC(av);  /* extra allocated at beginning */
    middle = AvFILLp(av) + 1;          /* used */
    right  = AvMAX(av) - AvFILLp(av);  /* extra allocated at end */

    ENTER_PYTHON;
    t = PyTuple_New(3);
    if (t == NULL)
	return NULL;

    PyTuple_SetItem(t, 0, PyLong_FromLong(left));
    PyTuple_SetItem(t, 1, PyLong_FromLong(middle));
    PyTuple_SetItem(t, 2, PyLong_FromLong(right));
    ASSERT_LOCK_PYTHON;
    return t;
}

int
svrv_array_contains(AV *array, PyObject *value)
{
    if (array_find(array, value, false) >= 0)
        return 1;
    return PyErr_Occurred() ? -1 : 0;
}

PyObject *
svrv_array_item(PySVRV *self, Py_ssize_t index)
{
    CHECK_OWNED_PY;
    SV *value = SvRV(self->rv);
    if (self->kind == SVt_PVAV)
        return array_item((AV *)value, index);
    svrv_type_error("Can't sequence index", value);
    return NULL;
}

static Py_ssize_t
array_index_key(PyObject *key)
{
    if (!PyIndex_Check(key)) {
        PyErr_SetString(PyExc_TypeError, "perl array index must be integer");
        return -1;
    }
    return PyNumber_AsSsize_t(key, PyExc_IndexError);
}

/* Snapshot Perl values before copying. This also preserves sparse entries
   and lets tied fetches raise Python exceptions. */
static int
append_array_items(AV *destination, AV *source, Py_ssize_t start,
                   Py_ssize_t step, Py_ssize_t count)
{
    for (Py_ssize_t i = 0; i < count; i++) {
        SV *item = NULL;
        if (try_array_fetch(source, start + i * step, &item) < 0)
            return -1;
        av_push(destination, item ? newSVsv_nomg(item) : newSV(0));
        SvREFCNT_dec(item);
    }
    return 0;
}

static PyObject *
finish_array(AV *array, int status)
{
    PyObject *result = NULL;
    dCTXP;

    if (status < 0)
        SvREFCNT_dec((SV *)array);
    else {
        SV *reference = newRV_noinc((SV *)array);
        PYTHON_LOCK;
        result = PySVRV_New(reference);
        PYTHON_UNLOCK;
        SvREFCNT_dec(reference);
    }
    return result;
}

PyObject *
svrv_array_concat(PySVRV *self, PyObject *other)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;

    if (!PySVRV_Check(other)) {
        PyErr_SetString(PyExc_TypeError, "Perl array concatenation requires two Perl arrays");
        return NULL;
    }
    if (!svrv_check_owner((PySVRV *)other))
        return NULL;
    ENTER_PERL;
    AV *first = (AV *)SvRV(self->rv);
    AV *second = (AV *)SvRV(((PySVRV *)other)->rv);
    if (SvTYPE(first) != SVt_PVAV || SvTYPE(second) != SVt_PVAV) {
        ENTER_PYTHON;
        PyErr_SetString(PyExc_TypeError, "Perl array concatenation requires two Perl arrays");
        return NULL;
    }
    AV *array = newAV();
    SSize_t len = try_array_len(first);
    int status = len < 0 ? -1 : append_array_items(array, first, 0, 1, len);
    if (status == 0) {
        len = try_array_len(second);
        status = len < 0 ? -1 : append_array_items(array, second, 0, 1, len);
    }
    PyObject *result = finish_array(array, status);
    ENTER_PYTHON;
    return result;
}

PyObject *
svrv_array_repeat(PySVRV *self, Py_ssize_t count)
{
    dCTXP;
    CHECK_OWNED_PY;
    ENTER_PERL;
    SET_CUR_PERL;

    AV *source = (AV *)SvRV(self->rv);
    if (SvTYPE(source) != SVt_PVAV) {
        ENTER_PYTHON;
        svrv_type_error("Can't repeat", (SV *)source);
        return NULL;
    }
    SSize_t length = try_array_len(source);
    if (length < 0) {
        ENTER_PYTHON;
        return NULL;
    }
    if (length > 0 && count > PY_SSIZE_T_MAX / length) {
        ENTER_PYTHON;
        return PyErr_NoMemory();
    }
    AV *array = newAV();
    int status = 0;
    if (length > 0 && count > 0) {
        status = append_array_items(array, source, 0, 1, length);
        for (Py_ssize_t i = 1; i < count && status == 0; i++)
            status = append_array_items(array, array, 0, 1, length);
    }
    PyObject *result = finish_array(array, status);
    ENTER_PYTHON;
    return result;
}

static PyObject *
array_slice(AV *source, PyObject *slice)
{
    Py_ssize_t start, stop, step;
    dCTXP;

    if (PySlice_Unpack(slice, &start, &stop, &step) < 0)
        return NULL;
    ENTER_PERL;
    SSize_t length = try_array_len(source);
    if (length < 0) {
        ENTER_PYTHON;
        return NULL;
    }
    Py_ssize_t count = PySlice_AdjustIndices(length, &start, &stop, step);
    AV *array = newAV();
    int status = append_array_items(array, source, start, step, count);
    PyObject *result = finish_array(array, status);
    ENTER_PYTHON;
    return result;
}

static int
array_assign_slice(AV *av, PyObject *slice, PyObject *value)
{
    Py_ssize_t start, stop, step;
    dCTXP;

    if (PySlice_Unpack(slice, &start, &stop, &step) < 0)
        return -1;
    PyObject *items = value ? PySequence_Tuple(value) : NULL;
    if (value && !items)
        return -1;

    ENTER_PERL;
    Py_ssize_t size = try_array_len(av);
    PYTHON_LOCK;
    if (size < 0) {
        PERL_UNLOCK;
        Py_XDECREF(items);
        return -1;
    }
    Py_ssize_t removed = PySlice_AdjustIndices(size, &start, &stop, step);
    Py_ssize_t added = items ? PyTuple_GET_SIZE(items) : 0;
    if (items && step != 1 && added != removed) {
        PERL_UNLOCK;
        PyErr_Format(PyExc_ValueError,
                     "attempt to assign sequence of size %zd to extended slice of size %zd",
                     added, removed);
        Py_DECREF(items);
        return -1;
    }
    AV *replacement = newAV();
    for (Py_ssize_t i = 0; i < added; i++)
        av_push(replacement, pyo2sv(PyTuple_GET_ITEM(items, i)));
    PYTHON_UNLOCK;

    int status = 0;
    if (step == 1)
        status = try_array_splice(av, start, removed, replacement);
    else if (items) {
        for (Py_ssize_t i = 0; i < added && status == 0; i++)
            status = try_array_store(av, start + i * step, *av_fetch(replacement, i, 0));
    }
    else if (removed) {
        if (step > 0) {
            start += (removed - 1) * step;
            step = -step;
        }
        for (Py_ssize_t i = 0; i < removed && status == 0; i++)
            status = try_array_splice(av, start + i * step, 1, NULL);
    }
    SvREFCNT_dec((SV *)replacement);
    ENTER_PYTHON;
    Py_XDECREF(items);
    return status;
}

PyObject *
svrv_array_subscript(AV *array, PyObject *key)
{
    Py_ssize_t index;
    if (PySlice_Check(key))
        return array_slice(array, key);
    index = array_index_key(key);
    if (index == -1 && PyErr_Occurred())
        return NULL;
    return array_item(array, index);
}

int
svrv_array_assign(AV *av, PyObject *key, PyObject *val)
{
    dCTXP;
    int status;
    Py_ssize_t index;
    if (PySlice_Check(key))
        return array_assign_slice(av, key, val);
    index = array_index_key(key);
    if (index == -1 && PyErr_Occurred())
        return -1;
    ENTER_PERL;
    SSize_t size = try_array_len(av);
    if (size < 0) {
        ENTER_PYTHON;
        return -1;
    }
    if (index < 0)
        index += size;
    if (index < 0 || index >= size) {
        ENTER_PYTHON;
        PyErr_SetString(PyExc_IndexError, "perl array assignment index out of range");
        return -1;
    }
    if (val) {
        PYTHON_LOCK;
        SV *value = pyo2sv(val);
        PYTHON_UNLOCK;
        status = try_array_store(av, index, value);
        SvREFCNT_dec(value);
    } else {
        status = try_array_splice(av, index, 1, NULL);
    }
    ENTER_PYTHON;
    return status;
}

PyMethodDef svrv_array_methods[] = {
    {"append",	(PyCFunction)pysvrv_append,  METH_O},
    {"insert",	(PyCFunction)pysvrv_insert,  METH_VARARGS},
    {"extend",  (PyCFunction)pysvrv_extend,  METH_VARARGS},
    {"pop",	(PyCFunction)pysvrv_pop,     METH_VARARGS},
    {"remove",	(PyCFunction)pysvrv_remove,  METH_O},
    {"index",	(PyCFunction)pysvrv_index,   METH_O},
    {"count",	(PyCFunction)pysvrv_count,   METH_O},
    {"reverse",	(PyCFunction)pysvrv_reverse, METH_NOARGS},
    {"sort",	(PyCFunction)pysvrv_sort,    METH_VARARGS | METH_KEYWORDS},
    {"av_alloc",(PyCFunction)pysvrv_av_alloc,METH_NOARGS},
    {NULL, NULL} /* sentinel */
};

#ifdef __cplusplus
}
#endif
