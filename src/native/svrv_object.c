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
#include "svrv_collections.h"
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

int
svrv_check_owner(PySVRV *self)
{
    if (pyperl_reference_local(self))
        return 1;
    PyErr_SetString(PyExc_ValueError, "perl reference accessed in wrong thread");
    return 0;
}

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
            PyMethodDef *methods = type == SVt_PVHV ? svrv_hash_methods : svrv_array_methods;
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

void
svrv_type_error(const char *msg, SV* sv)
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
reference_size(PySVRV *self, bool truth_test)
{
    dCTXP;
    CHECK_OWNED_INT;
    ENTER_PERL;
    SET_CUR_PERL;
    SV *value = SvRV(self->rv);
    Py_ssize_t size;
    switch (SvTYPE(value)) {
    case SVt_PVAV:
        size = try_array_len((AV *)value);
        break;
    case SVt_PVHV:
        size = try_hash_len((HV *)value);
        break;
    default:
        ENTER_PYTHON;
        if (truth_test)
            return 1;
        svrv_type_error("Can't count", value);
        return -1;
    }
    ENTER_PYTHON;
    return size;
}

static Py_ssize_t
pysvrv_length(PySVRV *self)
{
    return reference_size(self, false);
}

static int
pysvrv_bool(PySVRV *self)
{
    Py_ssize_t size = reference_size(self, true);
    return size < 0 ? -1 : size != 0;
}

static int
pysvrv_contains(PySVRV *self, PyObject *key)
{
    dCTXP;
    CHECK_OWNED_INT;
    SET_CUR_PERL;
    switch (self->kind) {
    case SVt_PVAV:
        return svrv_array_contains((AV *)SvRV(self->rv), key);
    case SVt_PVHV:
        return svrv_hash_contains((HV *)SvRV(self->rv), key);
    default:
        PyErr_SetString(PyExc_TypeError, "Perl reference is not a collection");
        return -1;
    }
}

static PyObject *
pysvrv_iter(PyObject *object)
{
    PySVRV *self = (PySVRV *)object;
    if (self->kind == SVt_PVHV)
        return svrv_hash_iter(self);
    CHECK_OWNED_PY;
    if (self->kind == SVt_PVAV)
        return PySeqIter_New(object);
    PyErr_SetString(PyExc_TypeError, "Perl reference is not iterable");
    return NULL;
}

static PyObject *
pysvrv_subscript(PySVRV *self, PyObject *key)
{
    dCTXP;
    CHECK_OWNED_PY;
    SET_CUR_PERL;
    switch (self->kind) {
    case SVt_PVAV:
        return svrv_array_subscript((AV *)SvRV(self->rv), key);
    case SVt_PVHV:
        return svrv_hash_get((HV *)SvRV(self->rv), key, NULL);
    default:
        svrv_type_error("Can't index", SvRV(self->rv));
        return NULL;
    }
}

static int
pysvrv_ass_sub(PySVRV *self, PyObject *key, PyObject *val)
{
    dCTXP;
    CHECK_OWNED_INT;
    SET_CUR_PERL;
    switch (self->kind) {
    case SVt_PVAV:
        return svrv_array_assign((AV *)SvRV(self->rv), key, val);
    case SVt_PVHV:
        return svrv_hash_assign((HV *)SvRV(self->rv), key, val);
    default:
        svrv_type_error("Can't index", SvRV(self->rv));
        return -1;
    }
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
    {Py_sq_concat, svrv_array_concat},
    {Py_sq_repeat, svrv_array_repeat},
    {Py_sq_item, svrv_array_item},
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
