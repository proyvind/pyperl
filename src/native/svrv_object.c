#define PY_SSIZE_T_CLEAN
/* Copyright 2000-2001 ActiveState
 *
 * svrv_objects encapsulate a perl SvRV().
 */

#include "pycompat.h"
#include <EXTERN.h>
#include <perl.h>
#include <stdbool.h>
#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "thrd_ctx.h"
#include "svrv_object.h"
#include "perlmodule.h"
#include "lang_lock.h"
#include "lang_map.h"
#include "try_perlapi.h"

#ifdef USE_ITHREADS
/* Perl owns its child VM. Its registry keeps foreign Python finalizers from
   entering the child after its threads->join or from a different OS thread. */
typedef struct child_reference {
    atomic_uint refs;  /* one each for the Perl registry and the Python wrapper */
    atomic_bool closed;
    PerlInterpreter *interpreter;
    SV *value;
    struct child_reference *next;
} ChildReference;

typedef struct {
    ChildReference *head;
    unsigned int allocations;
    bool sweeping;
} ChildRegistry;

static void
drop_child_ref(ChildReference *ref)
{
    if (atomic_fetch_sub(&ref->refs, 1) == 1)
        PyMem_RawFree(ref);
}

static void
sweep_children(pTHX_ ChildRegistry *registry, bool closing)
{
    if (registry->sweeping)
        return;
    registry->sweeping = true;
    ChildReference **link = &registry->head;
    while (*link) {
        ChildReference *ref = *link;
        if (!closing && atomic_load(&ref->refs) > 1) {
            link = &ref->next;
            continue;
        }
        *link = ref->next;
        atomic_store(&ref->closed, true);
        /* The caller has detached Python while running Perl destructors. */
        SvREFCNT_dec(ref->value);
        drop_child_ref(ref);
    }
    registry->sweeping = false;
}

static int
free_child_registry(pTHX_ SV *value, MAGIC *magic)
{
    sweep_children(aTHX_ (ChildRegistry *)magic->mg_ptr, true);
    return 0;
}

static int
duplicate_registry(pTHX_ MAGIC *magic, CLONE_PARAMS *params)
{
    *(ChildRegistry *)magic->mg_ptr = (ChildRegistry){0};
    return 0;
}

static MGVTBL registry_magic = {
    .svt_free = free_child_registry,
    .svt_dup = duplicate_registry,
};

static ChildReference *
register_child_ref(pTHX_ SV *value)
{
    dCTX;
    SV **slot = hv_fetchs(PL_modglobal, "PyPerl.references", 1);
    MAGIC *mg = SvMAGICAL(*slot) ? mg_findext(*slot, PERL_MAGIC_ext, &registry_magic) : NULL;
    if (!mg) {
        ChildRegistry empty = {0};
        mg = sv_magicext(*slot, NULL, PERL_MAGIC_ext, &registry_magic,
                         (const char *)&empty, sizeof(empty));
        mg->mg_flags |= MGf_DUP;
    }
    ChildRegistry *registry = (ChildRegistry *)mg->mg_ptr;
    if (++registry->allocations == 64) {
        registry->allocations = 0;
        PYTHON_UNLOCK;
        sweep_children(aTHX_ registry, false);
        PYTHON_LOCK;
    }
    ChildReference *ref = PyMem_RawMalloc(sizeof(*ref));
    if (!ref) {
        PyErr_NoMemory();
        return NULL;
    }
    atomic_init(&ref->refs, 2);
    atomic_init(&ref->closed, false);
    ref->interpreter = aTHX;
    ref->value = value;
    ref->next = registry->head;
    registry->head = ref;
    return ref;
}
#endif

int
pyperl_reference_local(PySVRV *self)
{
#ifdef USE_ITHREADS
    if (self->child)
        return !atomic_load(&self->child->closed) &&
               self->child->interpreter == pyperl_guest_perl();
    if (pyperl_guest_perl())
        return 0;
#endif
#ifdef MULTI_PERL
    return self->owned_by == get_thread_ctx()->perl;
#else
    return 1;
#endif
}

static int
check_owner(PySVRV *self)
{
    if (pyperl_reference_local(self))
        return 1;
    PyErr_SetString(PyExc_ValueError, "perl reference accessed in wrong thread");
    return 0;
}

#define CHECK_OWNED_PY do { if (!check_owner(self)) return NULL; } while (0)
#define CHECK_OWNED_INT do { if (!check_owner(self)) return -1; } while (0)

PyObject*
PySVRV_New(SV* rv)
{
	dCTXP;
    PySVRV *self;
    ASSERT_LOCK_BOTH;
    PyTypeObject *type = (PyTypeObject *)pyperl_state()->reference_type;
    self = (PySVRV *)type->tp_alloc(type, 0);
    if (self == NULL)
	return NULL;
    /* The caller may later assign another value to its Perl scalar. */
    self->rv = newRV_inc(SvRV(rv));
    self->kind = SvTYPE(SvRV(rv));
#ifdef USE_ITHREADS
    if (pyperl_guest_perl()) {
        self->child = register_child_ref(aTHX_ self->rv);
        if (!self->child) {
            SvREFCNT_dec(self->rv);
            type->tp_free((PyObject *)self);
            Py_DECREF(type);
            return NULL;
        }
    }
#endif
#ifdef MULTI_PERL
    if (!self->child) {
        self->owned_by = ctx->perl;
        ctx->perl->refcnt++;
    }
#endif
    self->methodname = NULL;
    self->gimme = G_SCALAR;
    /* printf("created svrv object %p\n", self); */
    return (PyObject*)self;
}


static void
release_ref(PySVRV *self)
{
#ifdef USE_ITHREADS
    if (self->child) {
        drop_child_ref(self->child);
        return;
    }
#endif
    dCTXP;
#ifdef MULTI_PERL
    refcounted_perl *current = ctx->perl;
    refcounted_perl *owner = self->owned_by;
    bool destroy = --owner->refcnt == 0 && owner->thread_done;
#endif

    ENTER_PERL;
    SET_CUR_PERL;
#ifdef MULTI_PERL
    ctx->perl = owner;
    my_perl = owner->my_perl;
    PERL_SET_CONTEXT(my_perl);
#endif
    SvREFCNT_dec(self->rv);
#ifdef MULTI_PERL
    if (destroy) {
        free_perl(owner->my_perl);
        PyMem_RawFree(owner);
    }
    ctx->perl = current;
    PERL_SET_CONTEXT(current->my_perl);
#endif
    ENTER_PYTHON;
}

static void
pysvrv_dealloc(PySVRV *self)
{
    release_ref(self);
    Py_XDECREF(self->methodname);
    PyTypeObject *type = Py_TYPE(self);
    type->tp_free((PyObject *)self);
    Py_DECREF(type);
}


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

static int
pysvrv_contains(PySVRV *self, PyObject *key)
{
    SV *value;
    dCTXP;

    CHECK_OWNED_INT;
    SET_CUR_PERL;
    value = SvRV(self->rv);
    if (self->kind == SVt_PVAV) {
        for (Py_ssize_t index = 0;; index++) {
            PyObject *item = PySequence_GetItem((PyObject *)self, index);
            int equal;
            if (!item) {
                if (!PyErr_ExceptionMatches(PyExc_IndexError))
                    return -1;
                PyErr_Clear();
                return 0;
            }
            equal = PyObject_RichCompareBool(item, key, Py_EQ);
            Py_DECREF(item);
            if (equal)
                return equal;
        }
    }
    if (self->kind != SVt_PVHV) {
        PyErr_SetString(PyExc_TypeError, "Perl reference is not a collection");
        return -1;
    }
    if (!hash_key_check(key))
        return -1;

    PERL_LOCK;
    SV *perl_key = pyo2sv(key);
    PYTHON_UNLOCK;
    int exists = try_hash_exists((HV *)value, perl_key);
    SvREFCNT_dec(perl_key);
    ENTER_PYTHON;
    return exists;
}

static PyObject *
pysvrv_has_key(PySVRV *self, PyObject *args)
{
    PyObject *key;
    int exists;
    if (!PyArg_ParseTuple(args, "O:has_key", &key))
        return NULL;
    exists = pysvrv_contains(self, key);
    return exists < 0 ? NULL : PyBool_FromLong(exists);
}

static PyObject *
do_hash_kv(HV *hv, bool do_keys, bool do_values)
{
    AV *entries;
    PyObject *result = NULL;
    dCTXP;

    ENTER_PERL;
    if (try_hash_entries(hv, do_values, &entries) == 0) {
        PYTHON_LOCK;
        SSize_t count = av_count(entries) / 2;
        result = PyList_New(count);
        for (SSize_t i = 0; result && i < count; i++) {
            PyObject *key = do_keys ? sv2pyo(*av_fetch(entries, 2 * i, 0)) : NULL;
            PyObject *value = do_values ? sv2pyo(*av_fetch(entries, 2 * i + 1, 0)) : NULL;
            PyObject *item;
            if (do_keys && do_values)
                item = key && value ? PyTuple_Pack(2, key, value) : NULL;
            else
                item = Py_XNewRef(do_keys ? key : value);
            Py_XDECREF(key);
            Py_XDECREF(value);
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

static PyObject*
pysvrv_keys(PySVRV *self, PyObject *args)
{
    dCTXP;
    SET_CUR_PERL;
    CHECK_OWNED_PY;

    ASSERT_LOCK_PYTHON;
    assert(self->kind == SVt_PVHV);
    return do_hash_kv((HV*)SvRV(self->rv), TRUE, FALSE);
}

static PyObject*
pysvrv_values(PySVRV *self, PyObject *args)
{ 
    dCTXP;
    SET_CUR_PERL;
    CHECK_OWNED_PY;

    ASSERT_LOCK_PYTHON;
    assert(self->kind == SVt_PVHV);
    return do_hash_kv((HV*)SvRV(self->rv), FALSE, TRUE);
}

static PyObject*
pysvrv_items(PySVRV *self, PyObject *args)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    ASSERT_LOCK_PYTHON;
    assert(self->kind == SVt_PVHV);
    return do_hash_kv((HV*)SvRV(self->rv), TRUE, TRUE);
}

static int pysvrv_ass_sub(PySVRV *, PyObject *, PyObject *);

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

    SET_CUR_PERL;
    position = 0;
    while (PyDict_Next(dict, &position, &key, &value)) {
        if (pysvrv_ass_sub(self, key, value) < 0) {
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
    if (try_hash_entries((HV *)SvRV(self->rv), true, &entries) == 0) {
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

static PyObject *
hash_get(HV *hash, PyObject *key, PyObject *fallback)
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
    return hash_get((HV *)SvRV(self->rv), key, fallback);
}

static PyObject *
array_item(AV *av, Py_ssize_t index)
{
    SV *value = NULL;
    PyObject *item = NULL;
    dCTXP;

    ENTER_PERL;
    SET_CUR_PERL;
    SSize_t size = try_array_len(av);
    if (size >= 0) {
        if (index < 0)
            index += size;
        if (index >= 0 && index < size && try_array_fetch(av, index, &value) == 0) {
            PYTHON_LOCK;
            item = value ? sv2pyo(value) : Py_NewRef(Py_None);
            PYTHON_UNLOCK;
            SvREFCNT_dec(value);
        }
    }

    ENTER_PYTHON;
    if (!item && !PyErr_Occurred())
        PyErr_SetString(PyExc_IndexError, "perl array index out of range");
    return item;
}


static int
mutate_array(PySVRV *self, Py_ssize_t offset, Py_ssize_t remove,
             PyObject *items, bool append)
{
    dCTXP;
    PERL_LOCK;
    SET_CUR_PERL;
    AV *av = (AV *)SvRV(self->rv);
    AV *replacement = newAV();
    if (items) {
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(items); i++)
            av_push(replacement, pyo2sv(PyTuple_GET_ITEM(items, i)));
    }
    PYTHON_UNLOCK;
    SSize_t size = try_array_len(av);
    int status = -1;
    if (size >= 0) {
        if (append)
            offset = size;
        if (offset < 0)
            offset += size;
        if (offset < 0 || offset > size || (offset == size && remove)) {
            PYTHON_LOCK;
            PyErr_SetString(PyExc_IndexError, "perl array index out of range");
            PYTHON_UNLOCK;
        }
        else
            status = try_array_splice(av, offset, remove, replacement);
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
    int status = mutate_array(self, 0, 0, items, true);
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
    int status = mutate_array(self, index, 0, items, false);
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
    int status = mutate_array(self, 0, 0, items, true);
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
    if (item && mutate_array(self, index, 1, NULL, false) < 0)
        Py_CLEAR(item);
    PERL_UNLOCK;
    return item;
}

static Py_ssize_t
array_find(AV *av, PyObject *value, bool count_matches)
{
    Py_ssize_t count = 0;
    for (Py_ssize_t index = 0;; index++) {
        PyObject *item = array_item(av, index);
        if (!item) {
            if (!PyErr_ExceptionMatches(PyExc_IndexError))
                return -1;
            PyErr_Clear();
            return count_matches ? count : -1;
        }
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
    int status = mutate_array(self, index, 1, NULL, false);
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
    /* Perl clamps the removal count to the remaining length. */
    int status = mutate_array(self, 0, PY_SSIZE_T_MAX, items, false);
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


static PyMethodDef hash_methods[] = {
    /* mapp_methods */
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

static PyMethodDef array_methods[] = {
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

static PyObject *
perl_class_name(pTHX_ SV *value)
{
    if (!SvOBJECT(value))
        return Py_NewRef(Py_None);
    HV *stash = SvSTASH(value);
    const char *name = HvNAME(stash);
    if (!name)
        return PyUnicode_FromString("__ANON__");
    return PyUnicode_Decode(name, HvNAMELEN(stash),
                            HvNAMEUTF8(stash) ? "utf-8" : "latin-1", "strict");
}

static PyObject *
pysvrv_getattro(PySVRV *self, PyObject *nameobj)
{
    dCTXP;
    CHECK_OWNED_PY;
    Py_ssize_t length;
    const char *name = PyUnicode_AsUTF8AndSize(nameobj, &length);
    if (!name)
        return NULL;
    if (memchr(name, '\0', length)) {
        PyErr_SetObject(PyExc_AttributeError, nameobj);
        return NULL;
    }
    PERL_LOCK;
    I32 gimme = self->gimme;
    bool bound_method = self->methodname != NULL;
    if (strEQ(name, "__wantarray__")) {
        PERL_UNLOCK;
        return gimme == G_VOID ? Py_NewRef(Py_None) : PyLong_FromLong(gimme == G_ARRAY);
    }
    if (strEQ(name, "__methodname__")) {
        PyObject *method = Py_NewRef(bound_method ? self->methodname : Py_None);
        PERL_UNLOCK;
        return method;
    }

    SET_CUR_PERL;
    SV *value = SvRV(self->rv);
    svtype type = SvTYPE(value);
    bool blessed = SvOBJECT(value);
    PyObject *result;
    if (strEQ(name, "__class__")) {
        result = perl_class_name(aTHX_ value);
    } else if (strEQ(name, "__type__")) {
        result = PyUnicode_FromString(sv_reftype(value, 0));
    } else if (strEQ(name, "__readonly__")) {
        result = PyLong_FromLong(SvREADONLY(value) != 0);
    } else if (strEQ(name, "__value__")) {
        if (type == SVt_PVAV || type == SVt_PVHV || type == SVt_PVCV) {
            PERL_UNLOCK;
            PyErr_SetObject(PyExc_AttributeError, nameobj);
            return NULL;
        }
        SV *item = NULL;
        PYTHON_UNLOCK;
        int status = try_scalar_fetch(value, &item);
        PYTHON_LOCK;
        result = status < 0 ? NULL : sv2pyo(item);
        PYTHON_UNLOCK;
        SvREFCNT_dec(item);
        ENTER_PYTHON;
        return result;
    } else if (blessed && !bound_method) {
        PySVRV *bound = (PySVRV *)PySVRV_New(self->rv);
        PERL_UNLOCK;
        if (!bound)
            return NULL;
        if (length > 6 && strEQ(name + length - 6, "_tuple")) {
            bound->methodname = PyUnicode_Substring(nameobj, 0, PyUnicode_GET_LENGTH(nameobj) - 6);
            bound->gimme = G_ARRAY;
        } else {
            bound->methodname = Py_NewRef(nameobj);
            bound->gimme = gimme;
        }
        if (!bound->methodname) {
            Py_DECREF(bound);
            return NULL;
        }
        return (PyObject *)bound;
    } else {
        PERL_UNLOCK;
        if (!bound_method && (type == SVt_PVAV || type == SVt_PVHV)) {
            PyMethodDef *methods = type == SVt_PVHV ? hash_methods : array_methods;
            for (PyMethodDef *method = methods; method->ml_name; method++) {
                if (strEQ(method->ml_name, name))
                    return PyCFunction_NewEx(method, (PyObject *)self, NULL);
            }
        }
        return PyObject_GenericGetAttr((PyObject *)self, nameobj);
    }
    PERL_UNLOCK;
    return result;
}

static int
pysvrv_setattro(PySVRV *self, PyObject *nameobj, PyObject *val)
{
    int status;
    dCTXP;
    const char *name;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_INT;
    SET_CUR_PERL;

    Py_ssize_t name_length;
    name = PyUnicode_AsUTF8AndSize(nameobj, &name_length);
    if (!name)
        return -1;
    if (memchr(name, '\0', name_length)) {
        PyErr_SetObject(PyExc_AttributeError, nameobj);
        return -1;
    }
    if (!val) {
        PyErr_SetString(PyExc_AttributeError, name);
        return -1;
    }

    if (strcmp(name, "__wantarray__") == 0) {
        int truth = PyObject_IsTrue(val);
        if (truth < 0)
            return -1;
        PERL_LOCK;
        self->gimme = val == Py_None ? G_VOID : truth ? G_ARRAY : G_SCALAR;
        PERL_UNLOCK;
        status = 0;
    }
    else if (strcmp(name, "__methodname__") == 0) {
        Py_ssize_t length;
        const char *text;
        if (!PyUnicode_Check(val)) {
            PyErr_SetString(PyExc_TypeError, "__methodname__ must be string");
            return -1;
        }
        text = PyUnicode_AsUTF8AndSize(val, &length);
        if (!text)
            return -1;
        if (memchr(text, '\0', length)) {
            PyErr_SetString(PyExc_ValueError, "Perl method name contains a null byte");
            return -1;
        }
        PERL_LOCK;
        PyObject *previous = self->methodname;
        self->methodname = Py_NewRef(val);
        PERL_UNLOCK;
        Py_XDECREF(previous);
        status = 0;
    }
    else if (strcmp(name, "__class__") == 0) {
	if (PyUnicode_Check(val)) {
            Py_ssize_t length;
            const char *name = PyUnicode_AsUTF8AndSize(val, &length);
            if (!name)
                return -1;
            if (memchr(name, '\0', length)) {
                PyErr_SetString(PyExc_ValueError, "Perl class name contains a null byte");
                return -1;
            }
	    ENTER_PERL;
            SV *package = newSVpvn_utf8(name, length, 1);
            status = try_bless(self->rv, package);
            SvREFCNT_dec(package);
	    ENTER_PYTHON;
	}
	else if (val == Py_None) {
	    /* unbless */
	    PyErr_SetString(PyExc_NotImplementedError, "unbless");
	    status = -1;
	}
	else {
	    PyErr_SetString(PyExc_TypeError, "__class__ must be string");
	    status = -1;
	}
    }
    else if (strcmp(name, "__value__") == 0) {
	SV *sv;
	SV *val_sv;
	PERL_LOCK;
	sv = SvRV(self->rv);
	switch (SvTYPE(sv)) {
	case SVt_PVAV:
	case SVt_PVHV:
	case SVt_PVCV:
	    PERL_UNLOCK;
	    PyErr_SetString(PyExc_AttributeError, name);
	    status = -1;
	    break;
	default:
	    val_sv = pyo2sv(val);
            PYTHON_UNLOCK;
            status = try_scalar_store(sv, val_sv);
            SvREFCNT_dec(val_sv);
            ENTER_PYTHON;
	}
    }
    else if (strcmp(name, "__readonly__") == 0) {
	/* to give write access to this attribute is not really a good idea,
	 * but it can be fun for experimentation.
	 */
        int truth = PyObject_IsTrue(val);
        if (truth < 0)
            return -1;
        PERL_LOCK;
        SET_CUR_PERL;
        if (truth)
            SvREADONLY_on(SvRV(self->rv));
        else
            SvREADONLY_off(SvRV(self->rv));
        PERL_UNLOCK;
	status = 0;
    }
    else {
	PyErr_SetString(PyExc_AttributeError, name);
	status = -1;
    }

    ASSERT_LOCK_PYTHON;
    return status;
}


static PyObject*
pysvrv_call(PySVRV *self, PyObject *arg, PyObject *kw)
{
    dCTX;
    PyObject *res;
    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    PERL_LOCK;
    PyObject *method = Py_XNewRef(self->methodname);
    I32 gimme = self->gimme;
    PERL_UNLOCK;
    res = call_perl(method, self->rv, gimme, arg, kw);
    Py_XDECREF(method);
    ASSERT_LOCK_PYTHON;
    return res;
}


static PyObject *
pysvrv_repr(PySVRV *self)
{
    dCTXP;
    CHECK_OWNED_PY;
    PERL_LOCK;
    SET_CUR_PERL;
    SV *value = SvRV(self->rv);
    PyObject *klass = perl_class_name(aTHX_ value);
    PyObject *description = NULL;
    if (klass) {
        const char *type = sv_reftype(value, 0);
        description = klass == Py_None
            ? PyUnicode_FromFormat("perl %s(%p) ref at %p", type, (void *)value, (void *)self)
            : PyUnicode_FromFormat("perl %U=%s(%p) ref at %p", klass, type, (void *)value, (void *)self);
        Py_DECREF(klass);
    }
    if (!description) {
        PERL_UNLOCK;
        return NULL;
    }
    PyObject *result = self->methodname
        ? PyUnicode_FromFormat("<method %U of %U>", self->methodname, description)
        : PyUnicode_FromFormat("<%U>", description);
    PERL_UNLOCK;
    Py_DECREF(description);
    return result;
}

static void
type_error(char *msg, SV* sv)
{
    SV* tmp;
    dCTXP;

    ASSERT_LOCK_PYTHON;

    ENTER_PERL;
    SET_CUR_PERL;

    tmp = newSVpvf("%s perl %s", msg, sv_reftype(sv, 0));

    ENTER_PYTHON;
    PyErr_SetString(PyExc_TypeError, SvPVX(tmp));

    PERL_LOCK;
    SvREFCNT_dec(tmp);
    PERL_UNLOCK;

    ASSERT_LOCK_PYTHON;
}


static Py_ssize_t
pysvrv_length(PySVRV *self)
{
    SV* sv;
    Py_ssize_t len;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_INT;

    ENTER_PERL;
    SET_CUR_PERL;
    sv = SvRV(self->rv);
    if (SvTYPE(sv) == SVt_PVAV) {
	len = try_array_len((AV*)sv);
    }
    else if (SvTYPE(sv) == SVt_PVHV) {
	len = try_hash_len((HV *)sv);
    }
    else {
	ENTER_PYTHON;
	type_error("Can't count", sv);
	len = -1;
	ENTER_PERL;  /* just so we can change back :-( */
    }
    ENTER_PYTHON;

    ASSERT_LOCK_PYTHON;
    return len;
}

static int
pysvrv_bool(PySVRV *self)
{
    SV* sv;
    int v;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_INT;

    ENTER_PERL;
    SET_CUR_PERL;
    sv = SvRV(self->rv);
    if (SvTYPE(sv) == SVt_PVAV) {
	SSize_t length = try_array_len((AV*)sv);
	v = length < 0 ? -1 : length != 0;
    }
    else if (SvTYPE(sv) == SVt_PVHV) {
	SSize_t length = try_hash_len((HV *)sv);
	v = length < 0 ? -1 : length != 0;
    }
    else {
	v = 1;
    }
    ENTER_PYTHON;

    ASSERT_LOCK_PYTHON;
    return v;
}


static PyObject *
pysvrv_iter(PyObject *object)
{
    PySVRV *self = (PySVRV *)object;
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    SV *value = SvRV(self->rv);
    if (self->kind == SVt_PVAV)
        return PySeqIter_New(object);
    if (self->kind == SVt_PVHV) {
        PyObject *keys = do_hash_kv((HV *)value, true, false);
        if (!keys)
            return NULL;
        PyObject *iter = PyObject_GetIter(keys);
        Py_DECREF(keys);
        return iter;
    }
    PyErr_SetString(PyExc_TypeError, "Perl reference is not iterable");
    return NULL;
}

static PyObject *
pysvrv_item(PySVRV *self, Py_ssize_t index)
{
    SV* sv;
    PyObject *item;
    dCTX;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;

    sv = SvRV(self->rv);
    if (self->kind == SVt_PVAV) {
	item = array_item((AV*)sv, index);
    }
    else {
	type_error("Can't sequence index", sv);
	item = NULL;
    }

    ASSERT_LOCK_PYTHON;
    return item;
}


static PyObject *pysvrv_slice(PySVRV *, PyObject *);
static int pysvrv_ass_slice(PySVRV *, PyObject *, PyObject *);

static Py_ssize_t
array_index_key(PyObject *key)
{
    if (!PyIndex_Check(key)) {
        PyErr_SetString(PyExc_TypeError, "perl array index must be integer");
        return -1;
    }
    return PyNumber_AsSsize_t(key, PyExc_IndexError);
}

static PyObject *
pysvrv_subscript(PySVRV *self, PyObject *key)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;

    SV *value = SvRV(self->rv);
    if (self->kind == SVt_PVAV) {
        Py_ssize_t index;
        if (PySlice_Check(key))
            return pysvrv_slice(self, key);
        index = array_index_key(key);
        if (index == -1 && PyErr_Occurred())
            return NULL;
        return array_item((AV *)value, index);
    }
    if (self->kind == SVt_PVHV)
        return hash_get((HV *)value, key, NULL);

    type_error("Can't index", value);
    return NULL;
}

static int
pysvrv_ass_sub(PySVRV *self, PyObject *key, PyObject *val)
{
    SV* sv;
    int status;  /* return value */
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_INT;
    SET_CUR_PERL;

    sv = SvRV(self->rv);
    if (self->kind == SVt_PVAV) {
        AV *av = (AV *)sv;
        Py_ssize_t index;
        if (PySlice_Check(key))
            return pysvrv_ass_slice(self, key, val);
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
    if (self->kind == SVt_PVHV) {
        HV *hv = (HV *)sv;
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

    type_error("Can't index", sv);
    status = -1;
    ASSERT_LOCK_PYTHON;
    return status;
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

static PyObject *
pysvrv_concat(PySVRV *self, PyObject *other)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;

    if (!PySVRV_Check(other)) {
        PyErr_SetString(PyExc_TypeError, "Perl array concatenation requires two Perl arrays");
        return NULL;
    }
    if (!check_owner((PySVRV *)other))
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

static PyObject *
pysvrv_repeat(PySVRV *self, Py_ssize_t count)
{
    dCTXP;
    CHECK_OWNED_PY;
    ENTER_PERL;
    SET_CUR_PERL;

    AV *source = (AV *)SvRV(self->rv);
    if (SvTYPE(source) != SVt_PVAV) {
        ENTER_PYTHON;
        type_error("Can't repeat", (SV *)source);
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
pysvrv_slice(PySVRV *self, PyObject *slice)
{
    Py_ssize_t start, stop, step;
    dCTXP;

    if (PySlice_Unpack(slice, &start, &stop, &step) < 0)
        return NULL;
    ENTER_PERL;
    AV *source = (AV *)SvRV(self->rv);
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
pysvrv_ass_slice(PySVRV *self, PyObject *slice, PyObject *value)
{
    Py_ssize_t start, stop, step;
    dCTXP;

    if (PySlice_Unpack(slice, &start, &stop, &step) < 0)
        return -1;
    PyObject *items = value ? PySequence_Tuple(value) : NULL;
    if (value && !items)
        return -1;

    ENTER_PERL;
    AV *av = (AV *)SvRV(self->rv);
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


static PyType_Slot reference_slots[] = {
    {Py_tp_dealloc, pysvrv_dealloc},
    {Py_tp_repr, pysvrv_repr},
    {Py_tp_call, pysvrv_call},
    {Py_tp_iter, pysvrv_iter},
    {Py_tp_getattro, pysvrv_getattro},
    {Py_tp_setattro, pysvrv_setattro},
    {Py_nb_bool, pysvrv_bool},
    {Py_mp_length, pysvrv_length},
    {Py_mp_subscript, pysvrv_subscript},
    {Py_mp_ass_subscript, pysvrv_ass_sub},
    {Py_sq_length, pysvrv_length},
    {Py_sq_concat, pysvrv_concat},
    {Py_sq_repeat, pysvrv_repeat},
    {Py_sq_item, pysvrv_item},
    {Py_sq_contains, pysvrv_contains},
    {0, NULL},
};

PyObject *
pyperl_reference_type(PyObject *module)
{
    static PyType_Spec spec = {
        .name = "perl.Reference",
        .basicsize = sizeof(PySVRV),
        .flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_IMMUTABLETYPE | Py_TPFLAGS_DISALLOW_INSTANTIATION,
        .slots = reference_slots,
    };
    return PyType_FromModuleAndSpec(module, &spec, NULL);
}

#ifdef __cplusplus
}
#endif

