#define PY_SSIZE_T_CLEAN
/* Copyright 2000-2001 ActiveState
 *
 * svrv_objects encapsulate a perl SvRV().
 */

#include <EXTERN.h>
#include <perl.h>
#include <Python.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "pycompat.h"
#include "thrd_ctx.h"
#include "svrv_object.h"
#include "perlmodule.h"
#include "lang_lock.h"
#include "lang_map.h"
#include "try_perlapi.h"

#ifdef MULTI_PERL
static int
owned_by(PySVRV *self, refcounted_perl *my_perl)
{
    if (self->owned_by != my_perl) {
	PyErr_SetString(PyExc_ValueError,
			"perl reference accessed in wrong thread");
	return 0;
    }
    return 1;
}

#define CHECK_OWNED(ret) do { \
                            ASSERT_LOCK_PYTHON; \
                            if (!owned_by(self, ctx->perl)) \
                                return (ret); \
                         } while (0)

#define CHECK_OWNED_PY  CHECK_OWNED((PyObject*)NULL)
#define CHECK_OWNED_INT CHECK_OWNED(-1)



#else /* MULTI_PERL */

#define CHECK_OWNED     /* empty */
#define CHECK_OWNED_PY  /* empty */
#define CHECK_OWNED_INT /* empty */

#endif /* MULTI_PERL */


PyObject*
PySVRV_New(SV* rv)
{
	dCTXP;
    PySVRV *self;
    ASSERT_LOCK_BOTH;
    self = PyObject_NEW(PySVRV, &SVRVtype);
    if (self == NULL)
	return NULL;
    self->rv = SvREFCNT_inc(rv);
#ifdef MULTI_PERL
	self->owned_by = ctx->perl;
	ctx->perl->refcnt++;
#endif
    self->methodname = NULL;
    self->gimme = G_SCALAR;
    /* printf("created svrv object %p\n", self); */
    return (PyObject*)self;
}


static void
pysvrv_dealloc(PySVRV *self)
{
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
    PyMem_Free(self->methodname);
    PyObject_Del(self);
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
    if (SvTYPE(value) == SVt_PVAV) {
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
    if (SvTYPE(value) != SVt_PVHV) {
        PyErr_SetString(PyExc_TypeError, "Perl reference is not a collection");
        return -1;
    }
    if (!hash_key_check(key))
        return -1;

    PERL_LOCK;
    SV *perl_key = pyo2sv(key);
    PYTHON_UNLOCK;
    int exists = hv_exists_ent((HV *)value, perl_key, 0);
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
    HE *entry;
    PyObject *list = PyList_New(0);
    dCTXP;

    if (!list)
        return NULL;
    PERL_LOCK;
    ENTER;
    SAVETMPS;
    hv_iterinit(hv);
    while ((entry = hv_iternext(hv))) {
        PyObject *key = do_keys ? sv2pyo(hv_iterkeysv(entry)) : NULL;
        PyObject *value = do_values ? sv2pyo(hv_iterval(hv, entry)) : NULL;
        PyObject *item = NULL;
        int status;
        if (do_keys && do_values) {
            if (key && value)
                item = PyTuple_Pack(2, key, value);
        }
        else
            item = Py_XNewRef(do_keys ? key : value);
        Py_XDECREF(key);
        Py_XDECREF(value);
        status = item ? PyList_Append(list, item) : -1;
        Py_XDECREF(item);
        if (status < 0) {
            PERL_UNLOCK;
            Py_CLEAR(list);
            PERL_LOCK;
            break;
        }
    }
    FREETMPS;
    LEAVE;
    PERL_UNLOCK;
    return list;
}

static PyObject*
pysvrv_keys(PySVRV *self, PyObject *args)
{
    dCTXP;
    SET_CUR_PERL;
    CHECK_OWNED_PY;

    ASSERT_LOCK_PYTHON;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVHV);
    return do_hash_kv((HV*)SvRV(self->rv), TRUE, FALSE);
}

static PyObject*
pysvrv_values(PySVRV *self, PyObject *args)
{ 
    dCTXP;
    SET_CUR_PERL;
    CHECK_OWNED_PY;

    ASSERT_LOCK_PYTHON;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVHV);
    return do_hash_kv((HV*)SvRV(self->rv), FALSE, TRUE);
}

static PyObject*
pysvrv_items(PySVRV *self, PyObject *args)
{
#ifdef DEBUGGING
    dCTXP;
    SET_CUR_PERL;
#endif
    ASSERT_LOCK_PYTHON;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVHV);
    return do_hash_kv((HV*)SvRV(self->rv), TRUE, TRUE);
}

static PyObject*
pysvrv_update(PySVRV *self, PyObject *args)
{
    PyObject *o;
    PyObject *items;
    int i;
    PyObject *elem;
    HV* hv;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "O:update", &o))
	goto FAIL;

    if (!PyMapping_Check(o)) {
	PyErr_SetString(PyExc_TypeError,
			"hash.update() argument must be a mapping object");
	goto FAIL;
    }

    items = PyMapping_Items(o);
    if (items == NULL)
	goto FAIL;

    if (!PyList_Check(items)) {
	Py_DECREF(items);
	PyErr_SetString(PyExc_SystemError,
			"PyMapping_Items did not return a list");
    }

    ENTER_PERL;
    SET_CUR_PERL;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVHV);

    hv = (HV*)SvRV(self->rv);
    ENTER_PYTHON;

    for (i = 0; (elem = PyList_GetItem(items, i)); i++) {
	PyObject* key;
	PyObject* val;
	SV* key_sv;
	SV* val_sv;

	ASSERT_LOCK_PYTHON;
	if (!PySequence_Check(elem))
	    continue;
	key = PySequence_GetItem(elem, 0);
	if (!key) {
	    PyErr_Clear();
	    continue;
	}
	val = PySequence_GetItem(elem, 1);
	if (!val) {
	    PyErr_Clear();
	    continue;
	}

	PERL_LOCK;
	key_sv = pyo2sv(key);
	val_sv = pyo2sv(val);
	PYTHON_UNLOCK;

	if (!hv_store_ent(hv, key_sv, val_sv, 0))
	    SvREFCNT_dec(val_sv);
	SvREFCNT_dec(key_sv);
	ENTER_PYTHON;
    }
    PyErr_Clear();  /* index error */
    Py_DECREF(items);

    ASSERT_LOCK_PYTHON;
    Py_INCREF(Py_None);
    return Py_None;

FAIL:
    ASSERT_LOCK_PYTHON;
    return NULL;
}

static PyObject*
pysvrv_clear(PySVRV *self, PyObject *args)
{
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(SvTYPE(SvRV(self->rv)) == SVt_PVHV);
    hv_clear((HV*)SvRV(self->rv));

    ENTER_PYTHON;
    Py_INCREF(Py_None);
    return Py_None;
}

static PyObject*
pysvrv_copy(PySVRV *self, PyObject *args)
{
    HV* hv;
    HV* new_hv;
    HE* entry;
    SV* sv;
    PyObject *pyo;
    dCTXP;


    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(SvTYPE(SvRV(self->rv)) == SVt_PVHV);
    hv = (HV*)SvRV(self->rv);

    new_hv = newHV();
    hv_iterinit(hv);
    while ( (entry = hv_iternext(hv))) {
	sv = newSVsv(HeVAL(entry));
	if (!hv_store_ent(new_hv, hv_iterkeysv(entry), sv, 0))
	    SvREFCNT_dec(sv);
    }

    sv = newRV_noinc((SV*)new_hv);

    ENTER_PYTHON;
    PERL_LOCK;
    pyo = PySVRV_New(sv);
    SvREFCNT_dec(sv);  /* since PySVRV_New incremented it */
    PERL_UNLOCK;

    ASSERT_LOCK_PYTHON;
    return pyo;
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
    ENTER;
    SAVETMPS;
    sv_2mortal(perl_key);
    HE *entry = hv_fetch_ent(hash, perl_key, 0, 0);
    SV *value = entry ? HeVAL(entry) : NULL;
    int status = value ? try_SvGETMAGIC(value) : 0;
    PYTHON_LOCK;
    PyObject *item = status < 0 ? NULL :
        value ? sv2pyo(value) : Py_XNewRef(fallback);
    if (!item && !PyErr_Occurred())
        PyErr_SetObject(PyExc_KeyError, key);
    PYTHON_UNLOCK;
    FREETMPS;
    LEAVE;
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

/* The following function as adapted from Larry Wall's pp_splice in
 * the perl source.  If will remove len elements at offset and
 * make room for newlen new elements by filling the space with &sv_undef.
 */
static int
array_splice(AV* av, SSize_t offset, SSize_t len, SSize_t newlen)
{
    /* This function assumes that we hold the perl lock only, when it is
     * called.  On normal return it will not change lock status, but on
     * errors it swith to python lock mode, set execption state and return -1.
     */

    SSize_t asize;
    SSize_t diff, after, i;
    SV **src;
    SV **dst;
    dCTXP;

    ASSERT_LOCK_PERL;
    SET_CUR_PERL;
/* #define SPLICE_DEBUG  */
    if (SvREADONLY((SV *)av) || SvTIED_mg((SV *)av, PERL_MAGIC_tied)) {
        ENTER_PYTHON;
        PyErr_SetString(PyExc_TypeError, "cannot splice a read-only or tied Perl array");
        return -1;
    }
    asize = av_len(av) + 1;
    if (offset < 0)
	offset += asize;
    if (offset < 0 || offset > asize) {
	ENTER_PYTHON;
	PyErr_SetString(PyExc_IndexError, "perl array index out of range");
	return -1;
    }

    if (len < 0) {
	len += asize - offset;
	if (len < 0)
	    len = 0;
    }

    if (newlen < 0) {
	ENTER_PYTHON;
	PyErr_BadInternalCall();
	return -1;
    }

    after = asize - offset - len;
    if (after < 0) {
	len += after;
	after = 0;
	if (!AvALLOC(av))
	    av_extend(av, 0);
    }
    
    diff = newlen - len;
    if (newlen && !AvREAL(av) && AvREIFY(av))
	Perl_av_reify(aTHX_ av);

#ifdef SPLICE_DEBUG
    printf("splice(offset=%d, len=%d, diff=%d, after=%d, fill=%d, max=%d, pre=%d)\n",
	   offset, len, diff, after, AvFILLp(av), AvMAX(av), AvARRAY(av) - AvALLOC(av));
#endif

    if (!len && !newlen)
        return 0;

    if (!AvALLOC(av))
        av_extend(av, 0);

    /* free old stuff */
    src = &AvARRAY(av)[offset];
    for (i = len; i; i--) {
#ifdef SPLICE_DEBUG
	printf("   free #%d\n", src - AvARRAY(av));
#endif
	SvREFCNT_dec(*src);
	*src = &PL_sv_undef;
	src++;
    }
  
    if (diff < 0) {                       /* shrinking the area */
	AvFILLp(av) += diff;
	if (offset < after) {		/* easier to pull up */
	    if (offset)			/* esp. if nothing to pull */
		Move(AvARRAY(av), AvARRAY(av)-diff, offset, SV*);
	    SvPVX(av) = (char*)(AvARRAY(av) - diff);
	    AvMAX(av) += diff;
	    dst = AvARRAY(av) + diff;
	}
	else {
	    if (after) {			/* anything to pull down? */
		src = AvARRAY(av) + offset + len;
		dst = src + diff;		/* diff is negative */
		Move(src, dst, after, SV*);
	    }
	    dst = &AvARRAY(av)[AvFILLp(av)+1];
	}
	i = -diff;
    }
    else if (diff > 0) {				/* expanding */
	/* push up or down? */
	if (offset < after && diff <= AvARRAY(av) - AvALLOC(av)) {
	    if (offset) {
		src = AvARRAY(av);
		dst = src - diff;
		Move(src, dst, offset, SV*);
	    }
	    SvPVX(av) = (char*)(AvARRAY(av) - diff);  /* diff is positive */
	    AvMAX(av) += diff;
	    AvFILLp(av) += diff;
	    dst = AvARRAY(av) + offset;
	}
	else {
	    if (AvFILLp(av) + diff > AvMAX(av))	/* oh, well */
		av_extend(av, AvFILLp(av) + diff);
	    AvFILLp(av) += diff;
	    if (after) {
		src = AvARRAY(av) + offset + len;
		dst = src + diff;
		Move(src, dst, after, SV*);
		dst = src;
	    }
	    else 
		dst = AvARRAY(av) + AvFILLp(av) + 1;
	}
	i = diff;
    }

    /* clear moved away area */
    while (i) {
	dst[--i] = &PL_sv_undef;
#ifdef SPLICE_DEBUG
	printf("   clear #%d\n", dst - AvARRAY(av) + i);
#endif
    }

#ifdef SPLICE_DEBUG
    printf("   -->(fill=%d, max=%d, pre=%d)\n",
	   AvFILLp(av), AvMAX(av), AvARRAY(av) - AvALLOC(av));
#endif

    ASSERT_LOCK_PERL;
    return 0;
}


static PyObject *
array_item(AV* av, Py_ssize_t index)
{
    /* Assumes python lock */
    SV** svp;
    SSize_t size;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    ENTER_PERL;
    SET_CUR_PERL;
    svp = av_fetch(av, index, 0);
    if (svp) {
	PyObject *tmp;
	int status = try_SvGETMAGIC(*svp);
	ENTER_PYTHON;
	if (status == -1)
	    goto FAIL;
	PERL_LOCK;
	tmp = sv2pyo(*svp);
	PERL_UNLOCK;
	ASSERT_LOCK_PYTHON;
	return tmp;
    }

    ENTER_PYTHON;
    if (PyErr_Occurred())
	goto FAIL;

    /* av_fetch also returns 0 for empty slots filled with PL_av_undef,
     * so we need to compensate for that by testing if we actually are
     * within bounds.
     */
    ENTER_PERL;
    size = try_array_len(av);

    ENTER_PYTHON;
    if (size == -1)
	goto FAIL;

    if (index < size  && index >= -size) {
	ASSERT_LOCK_PYTHON;
	return Py_BuildValue("");
    }

    PyErr_SetString(PyExc_IndexError, "perl array index out of range");
FAIL:
    ASSERT_LOCK_PYTHON;
    return NULL;
}


static PyObject*
pysvrv_append(PySVRV *self, PyObject *args)
{
    PyObject *v;
    AV* av;
    SV* sv;
    SV** svp;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "O:append", &v))
	return NULL;

    PERL_LOCK;
    SET_CUR_PERL;
    sv = pyo2sv(v);

    PYTHON_UNLOCK;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);
    svp = av_store(av, av_len(av)+1, sv);
    if (!svp) {
	SvREFCNT_dec(sv);
	ENTER_PYTHON;
	PyErr_SetString(PyExc_RuntimeError, "av_store failed");
	return NULL;
    }

    ENTER_PYTHON;
    Py_INCREF(Py_None);
    ASSERT_LOCK_PYTHON;
    return Py_None;
}

static PyObject*
pysvrv_insert(PySVRV *self, PyObject *args)
{
    int i;
    PyObject *v;
    AV* av;
    SV* sv;
    SV** svp;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "iO:insert", &i, &v))
	return NULL;

    ENTER_PERL;
    SET_CUR_PERL;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);
    if (array_splice(av, i, 0, 1) == -1) {
	ASSERT_LOCK_PYTHON;
	return NULL;
    }

    ENTER_PYTHON;
    PERL_LOCK;
    sv = pyo2sv(v);
    PYTHON_UNLOCK;

    svp = av_store(av, i, sv);
    if (!svp) {
	SvREFCNT_dec(sv);
	ENTER_PYTHON;
	PyErr_SetString(PyExc_RuntimeError, "av_store failed");
	ASSERT_LOCK_PYTHON;
	return NULL;
    }

    ENTER_PYTHON;
    Py_INCREF(Py_None);
    ASSERT_LOCK_PYTHON;
    return Py_None;
}

static PyObject*
pysvrv_extend(PySVRV *self, PyObject *args)
{
    PyObject *o;
    AV* av;
    int n;
    STRLEN size, i;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;

    if (!PyArg_ParseTuple(args, "O:extend", &o))
	goto FAIL;

    if (!PySequence_Check(o)) {
	PyErr_SetString(PyExc_TypeError,
			"array.extend() argument must be a sequence");
	goto FAIL;
    }

    n = PySequence_Length(o);
    if (n < 0)
	goto FAIL;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);
    size = av_len(av) + 1;
    if (n)
	av_extend(av, (size-1) + n);

    /* Special case for a.extend(a) */
    if (PySVRV_Check(o) && SvRV(((PySVRV*)o)->rv) == (SV*)av) {
	SV** svp;
	for (i = 0; i < size; i++) {
	    svp = av_fetch(av, i, 0);
	    if (svp) {
		if (av_store(av, size + i, *svp))
		    SvREFCNT_inc(*svp);
	    }
	}
	ENTER_PYTHON;
	goto DONE;
    }

    ENTER_PYTHON;
    for (i = 0;; i++) {
	PyObject *item;

	ASSERT_LOCK_PYTHON;
	item = PySequence_GetItem(o, i);

	if (item) {
	    SV* item_sv;
	    PERL_LOCK;
	    item_sv = pyo2sv(item);
            PERL_UNLOCK;
            Py_DECREF(item);
            PERL_LOCK;
	    PYTHON_UNLOCK;
	    if (!av_store(av, size + i, item_sv)) {
		SvREFCNT_dec(item_sv);
		ENTER_PYTHON;
		PyErr_SetString(PyExc_RuntimeError, "av_store failed");
		goto FAIL;
	    }
	    ENTER_PYTHON;
	}
	else {
	    if (PyErr_ExceptionMatches(PyExc_IndexError)) {
		PyErr_Clear();
		break;
	    }
	    /* Something else bad happened */
	    goto FAIL;
	}
    }

DONE:
    ASSERT_LOCK_PYTHON;
    Py_INCREF(Py_None);
    return Py_None;

FAIL:
    /* XXX can we undo whatever we already might have stored in av??? */
    ASSERT_LOCK_PYTHON;
    return NULL;
}

static PyObject*
pysvrv_pop(PySVRV *self, PyObject *args)
{
    AV* av;
    I32 len;
    int i = -1;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "|i:pop", &i))
	return NULL;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);
    len = av_len(av);

    if (len == -1) {
	ENTER_PYTHON;
	PyErr_SetString(PyExc_IndexError, "pop from empty list");
	ASSERT_LOCK_PYTHON;
	return NULL;
    }

    if (i == -1 || i == len) {
	SV* tmp = av_pop(av);
	PyObject *o;
	ENTER_PYTHON;
	PERL_LOCK;
	o = sv2pyo(tmp);
	PYTHON_UNLOCK;
	SvREFCNT_dec(tmp);
	ENTER_PYTHON;
	ASSERT_LOCK_PYTHON;
	return o;
    }
    else {
	PyObject* pyo;
	ENTER_PYTHON;
	pyo = array_item(av, i);
	if (!pyo) {
	    ASSERT_LOCK_PYTHON;
	    return NULL;
	}
	ENTER_PERL;
	if (array_splice(av, i, 1, 0) == -1) {
	    Py_DECREF(pyo);
	    ASSERT_LOCK_PYTHON;
	    return NULL;
	}
	ENTER_PYTHON;
	return pyo;
    }
}

static int
array_index(AV* av, PyObject *v)
{
    I32 i;
    I32 len;
    SV** svp;
    dCTXP;

    ASSERT_LOCK_PERL;
    SET_CUR_PERL;

    len = av_len(av);
    for (i = 0; i <= len; i++) {
	ASSERT_LOCK_PERL;
	svp = av_fetch(av, i, 0);
	if (svp) {
	    PyObject *x;
	    int cmp;
	    ENTER_PYTHON;
	    PERL_LOCK;
	    x = sv2pyo(*svp);
	    PERL_UNLOCK;
	    cmp = x ? PyObject_RichCompareBool(x, v, Py_EQ) : -1;
	    Py_XDECREF(x);
	    if (cmp == 1) {
		ENTER_PERL;
		return i;
	    }
	    if (cmp < 0) {
		ENTER_PERL;
		return -1;
	    }
	    ENTER_PERL;
	}
	else if (v == Py_None) {
	    ASSERT_LOCK_PERL;
	    return i;
	}
    }
    ASSERT_LOCK_PERL;
    return -1;
}

static PyObject*
pysvrv_remove(PySVRV *self, PyObject *args)
{
    AV* av;
    PyObject *v;
    int index;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "O:index", &v))
	return NULL;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);

    index = array_index(av, v);

    if (index == -1) {
	ENTER_PYTHON;
	if (!PyErr_Occurred())
	    PyErr_SetString(PyExc_ValueError,
			    "perlarray.remove(x): x not in list");
	ASSERT_LOCK_PYTHON;
	return NULL;
    }

    if (array_splice(av, index, 1, 0) < 0)
        return NULL;

    ENTER_PYTHON;
    Py_INCREF(Py_None);
    ASSERT_LOCK_PYTHON;
    return Py_None;
}

static PyObject*
pysvrv_index(PySVRV *self, PyObject *args)
{
    AV* av;
    PyObject *v;
    int index;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    if (!PyArg_ParseTuple(args, "O:index", &v))
	return NULL;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);

    index = array_index(av, v);

    ENTER_PYTHON;
    if (index == -1) {
	if (!PyErr_Occurred())
	    PyErr_SetString(PyExc_ValueError,
			    "perlarray.index(x): x not in list");
	ASSERT_LOCK_PYTHON;
	return NULL;
    }

    ASSERT_LOCK_PYTHON;
    return PyLong_FromLong((long)index);
}

static PyObject*
pysvrv_count(PySVRV *self, PyObject *args)
{
    AV* av;
    I32 len, i;
    PyObject *v;
    SV** svp;
    int count = 0;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    SET_CUR_PERL;

    if (!PyArg_ParseTuple(args, "O:count", &v))
	return NULL;

    ENTER_PERL;
    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);

    len = av_len(av);
    for (i = 0; i <= len; i++) {
	ASSERT_LOCK_PERL;
	svp = av_fetch(av, i, 0);
	if (svp) {
	    PyObject *x;
	    int cmp;
	    ENTER_PYTHON;
	    PERL_LOCK;
	    x = sv2pyo(*svp);
	    PERL_UNLOCK;
	    cmp = x ? PyObject_RichCompareBool(x, v, Py_EQ) : -1;
	    Py_XDECREF(x);
	    if (cmp == 1)
		count++;
	    if (cmp < 0) {
		ASSERT_LOCK_PYTHON;
		return NULL;
	    }
	    ENTER_PERL;
	}
	else if (v == Py_None)
	    count++;
    }
    ENTER_PYTHON;
    return PyLong_FromLong((long)count);
}

static PyObject*
pysvrv_reverse(PySVRV *self, PyObject *args)
{
    AV* av;
    I32 len, i;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;

    ENTER_PERL;
    SET_CUR_PERL;

    assert(SvTYPE(SvRV(self->rv)) == SVt_PVAV);
    av = (AV*)SvRV(self->rv);

    if (SvREADONLY(av)) {
	ENTER_PYTHON;
	PyErr_SetString(PyExc_TypeError, "read only array can be modified");
	ASSERT_LOCK_PYTHON;
	return NULL;
    }

    if (SvTIED_mg((SV*)av, 'P')) {
	ENTER_PYTHON;
	PyErr_SetString(PyExc_TypeError, "tied array");
	ASSERT_LOCK_PYTHON;
	return NULL;
    }

    len = av_len(av);
  
    if (len > 0) {
	for (i = (len-1) / 2; i >= 0; i--) {
	    SV* tmp;
	    I32 other = len - i;
	    /* swap them */
	    tmp = AvARRAY(av)[i];
	    AvARRAY(av)[i] = AvARRAY(av)[other];
	    AvARRAY(av)[other] = tmp;
	}
    }

    ENTER_PYTHON;
    Py_INCREF(Py_None);
    ASSERT_LOCK_PYTHON;
    return Py_None;
}

static PyObject*
pysvrv_sort(PySVRV *self, PyObject *args)
{
    ASSERT_LOCK_PYTHON;
    PyErr_SetString(PyExc_NotImplementedError, "array sort");
    return NULL;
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


static PyMethodDef pysvrv_methods[] = {
    /* mapp_methods */
    {"has_key",	(PyCFunction)pysvrv_has_key, METH_VARARGS},
    {"keys",	(PyCFunction)pysvrv_keys,    METH_NOARGS},
    {"items",	(PyCFunction)pysvrv_items,   METH_NOARGS},
    {"values",	(PyCFunction)pysvrv_values,  METH_NOARGS},
    {"update",	(PyCFunction)pysvrv_update,  METH_VARARGS},
    {"clear",	(PyCFunction)pysvrv_clear,   METH_NOARGS},
    {"copy",	(PyCFunction)pysvrv_copy,    METH_NOARGS},
    {"get",     (PyCFunction)pysvrv_get,     METH_VARARGS},
    /* list_methods */
    {"append",	(PyCFunction)pysvrv_append,  METH_VARARGS},
    {"insert",	(PyCFunction)pysvrv_insert,  METH_VARARGS},
    {"extend",  (PyCFunction)pysvrv_extend,  METH_VARARGS},
    {"pop",	(PyCFunction)pysvrv_pop,     METH_VARARGS},
    {"remove",	(PyCFunction)pysvrv_remove,  METH_VARARGS},
    {"index",	(PyCFunction)pysvrv_index,   METH_VARARGS},
    {"count",	(PyCFunction)pysvrv_count,   METH_VARARGS},
    {"reverse",	(PyCFunction)pysvrv_reverse, METH_NOARGS},
    {"sort",	(PyCFunction)pysvrv_sort,    METH_VARARGS},
    {"av_alloc",(PyCFunction)pysvrv_av_alloc,METH_NOARGS},
    {NULL, NULL} /* sentinel */
};

static PyObject*
pysvrv_getattro(PySVRV *self, PyObject *nameobj)
{
    PyObject *val;
    dCTXP;
    const char *name;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    SET_CUR_PERL;

    name = PyUnicode_AsUTF8(nameobj);
    if (!name)
        return NULL;

    if (strcmp(name, "__wantarray__") == 0) {
	if (self->gimme == G_VOID)
	    val = Py_BuildValue(""); /* None */
	else 
	    val = PyLong_FromLong((long)(self->gimme == G_ARRAY));
	goto success;
    }
    else if (strcmp(name, "__methodname__") == 0) {
	if (self->methodname)
	    val = PyUnicode_FromString(self->methodname);
	else
	    val = Py_BuildValue(""); /* None */
	goto success;
    }
    else if (strcmp(name, "__class__") == 0) {
	SV *sv;
	ENTER_PERL;
	sv =  SvRV(self->rv);
	if (SvOBJECT(sv)) {
	    char *klass = HvNAME(SvSTASH(sv));
	    ENTER_PYTHON;
	    val = PyUnicode_FromString(klass);
	}
	else {
	    ENTER_PYTHON;
	    val = Py_BuildValue("");
	}
	goto success;
    }
    else if (strcmp(name, "__type__") == 0) {
	const char *tmp;
	ENTER_PERL;
	tmp = sv_reftype(SvRV(self->rv), 0);
	ENTER_PYTHON;
	val = PyUnicode_FromString(tmp);
	goto success;
    }
    else if (strcmp(name, "__value__") == 0) {
	SV *sv = SvRV(self->rv);
	switch (SvTYPE(sv)) {
	case SVt_PVAV:
	case SVt_PVHV:
	case SVt_PVCV:
	    PyErr_SetString(PyExc_AttributeError, name);
	    goto error;
	    break;
	default:
	    PERL_LOCK;
	    val = sv2pyo(sv); 
	    PERL_UNLOCK;
	}
	goto success;
    }
    else if (strcmp(name, "__readonly__") == 0) {
	val = PyLong_FromLong(SvREADONLY(SvRV(self->rv)) != 0);
	goto success;
    }
    else if (self->methodname) {
	PyErr_SetString(PyExc_AttributeError, name);
	goto error;
    }
    else if (SvOBJECT(SvRV(self->rv))) {
	PySVRV *method_obj;
	size_t len = strlen(name);
	PERL_LOCK;
	method_obj = (PySVRV *)PySVRV_New(self->rv);
        PERL_UNLOCK;
        if (!method_obj)
            return NULL;
        method_obj->methodname = PyMem_Malloc(len + 1);
        if (!method_obj->methodname) {
            Py_DECREF(method_obj);
            return PyErr_NoMemory();
        }
        memcpy(method_obj->methodname, name, len + 1);

	if (len > 6 && strEQ(name+len-6, "_tuple")) {
	    method_obj->methodname[len-6] = '\0';
	    method_obj->gimme  = G_ARRAY;
	}
	else {
	    method_obj->gimme  = self->gimme;
	}
	val = (PyObject *)method_obj;
	goto success;
    }
    else if (SvTYPE(SvRV(self->rv)) == SVt_PVAV || SvTYPE(SvRV(self->rv)) == SVt_PVHV) {
        bool hash = SvTYPE(SvRV(self->rv)) == SVt_PVHV;
        for (PyMethodDef *method = pysvrv_methods; method->ml_name; method++) {
            if (strcmp(method->ml_name, "append") == 0)
                hash = !hash;
            if (strcmp(method->ml_name, name) == 0 && !hash) {
                PyErr_SetString(PyExc_AttributeError, name);
                goto error;
            }
        }
        val = PyObject_GenericGetAttr((PyObject *)self, nameobj);
        goto success;
    }
    else if (!(val = PyObject_GenericGetAttr((PyObject *)self, nameobj))) {
	if (!PyErr_ExceptionMatches(PyExc_AttributeError))
	    goto error;
	else
	    goto success;
    }
    else {
	PyErr_SetString(PyExc_AttributeError, name);
	goto error;
    }

error:
    val = NULL;
success:
    ASSERT_LOCK_PYTHON;
    return val;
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

    name = PyUnicode_AsUTF8(nameobj);
    if (!name)
        return -1;
    if (!val) {
        PyErr_SetString(PyExc_AttributeError, name);
        return -1;
    }

    if (strcmp(name, "__wantarray__") == 0) {
	if (val == Py_None)
	    self->gimme = G_VOID;
        else {
            int truth = PyObject_IsTrue(val);
            if (truth < 0)
                return -1;
            self->gimme = truth ? G_ARRAY : G_SCALAR;
        }
        status = 0;
    }
    else if (strcmp(name, "__methodname__") == 0) {
        Py_ssize_t length;
        const char *text;
        char *method;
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
        method = PyMem_Malloc(length + 1);
        if (!method) {
            PyErr_NoMemory();
            return -1;
        }
        memcpy(method, text, length + 1);
        PyMem_Free(self->methodname);
        self->methodname = method;
        status = 0;
    }
    else if (strcmp(name, "__class__") == 0) {
	if (PyUnicode_Check(val)) {
	    const char *klass = PyUnicode_AsUTF8(val);
            if (!klass)
                return -1;
	    ENTER_PERL;
	    sv_bless(self->rv, gv_stashpv(klass, 1));
	    ENTER_PYTHON;
	    status = 0;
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
	    SvSetMagicSV(sv, val_sv);
	    SvREFCNT_dec(val_sv);
	    PERL_UNLOCK;
	    status = 0;
	}
    }
    else if (strcmp(name, "__readonly__") == 0) {
	/* to give write access to this attribute is not really a good idea,
	 * but it can be fun for experimentation.
	 */
	if (PyObject_IsTrue(val))
	    SvREADONLY_on(SvRV(self->rv));
	else
	    SvREADONLY_off(SvRV(self->rv));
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
    res = call_perl(self->methodname, self->rv, self->gimme, arg, kw);
    ASSERT_LOCK_PYTHON;
    return res;
}


static PyObject*
pysvrv_repr(PySVRV *self)
{
    SV* tmp_sv;
    SV* sv;
    PyObject* o;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    ENTER_PERL;
    SET_CUR_PERL;

    tmp_sv = newSVpvn("<", 1);
    sv = SvRV(self->rv);
    if (self->methodname) {
	sv_catpvf(tmp_sv, "method %s of ", self->methodname);
    }

    sv_catpvn(tmp_sv, "perl ", 5);
    if (SvOBJECT(sv)) {
	sv_catpvf(tmp_sv, "%s=", HvNAME(SvSTASH(sv)));
    }
    sv_catpvf(tmp_sv, "%s(0x%p) ref at %p",
	      sv_reftype(sv, 0), sv, self);

#if 0
    sv_catpvf(tmp_sv, " (%s)", self->gimme == G_VOID   ? "G_VOID" :
	      self->gimme == G_SCALAR ? "G_SCALAR" :
	      self->gimme == G_ARRAY  ? "G_ARRAY"  : "?");
#endif
  
    sv_catpvn(tmp_sv, ">", 1);
    ENTER_PYTHON;

    o = PyUnicode_FromStringAndSize(SvPVX(tmp_sv), SvCUR(tmp_sv));
    SvREFCNT_dec(tmp_sv);

    ASSERT_LOCK_PYTHON;
    return o;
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
	len = HvKEYS(sv); /* XXX support tied hashes */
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
	v = HvKEYS(sv) != 0; /* XXX support tied hashes */
    }
    else {
	v = 1;
    }
    ENTER_PYTHON;

    ASSERT_LOCK_PYTHON;
    return v;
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
    if (SvTYPE(sv) == SVt_PVAV) {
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
    if (SvTYPE(value) == SVt_PVAV) {
        Py_ssize_t index;
        if (PySlice_Check(key))
            return pysvrv_slice(self, key);
        index = array_index_key(key);
        if (index == -1 && PyErr_Occurred())
            return NULL;
        return array_item((AV *)value, index);
    }
    if (SvTYPE(value) == SVt_PVHV)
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
    if (SvTYPE(sv) == SVt_PVAV) {
        AV *av = (AV *)sv;
        Py_ssize_t index;
        if (PySlice_Check(key))
            return pysvrv_ass_slice(self, key, val);
        index = array_index_key(key);
        if (index == -1 && PyErr_Occurred())
            return -1;
        ENTER_PERL;
        SSize_t size = try_array_len(av);
        ENTER_PYTHON;
        if (size < 0)
            return -1;
        if (index < 0)
            index += size;
        if (index < 0 || index >= size) {
            PyErr_SetString(PyExc_IndexError, "perl array assignment index out of range");
            return -1;
        }
        if (!val) {
            ENTER_PERL;
            status = array_splice(av, index, 1, 0);
            if (status == 0)
                ENTER_PYTHON;
            return status;
        }
        PERL_LOCK;
        SV *value = pyo2sv(val);
        PYTHON_UNLOCK;
        if (!av_store(av, index, value)) {
            SvREFCNT_dec(value);
            ENTER_PYTHON;
            PyErr_SetString(PyExc_RuntimeError, "av_store failed");
            return -1;
        }
        ENTER_PYTHON;
        return 0;
    }
    if (SvTYPE(sv) == SVt_PVHV) {
        HV *hv = (HV *)sv;
        if (!hash_key_check(key))
            return -1;
        PERL_LOCK;
        SV *perl_key = pyo2sv(key);
        SV *value = val ? pyo2sv(val) : NULL;
        PYTHON_UNLOCK;
        ENTER;
        SAVETMPS;
        sv_2mortal(perl_key);
        if (val) {
            HE *entry = hv_store_ent(hv, perl_key, value, 0);
            if (entry)
                status = try_SvSETMAGIC(HeVAL(entry));
            else {
                SvREFCNT_dec(value);
                status = -1;
            }
        }
        else
            status = hv_delete_ent(hv, perl_key, 0, 0) ? 0 : -1;
        FREETMPS;
        LEAVE;
        ENTER_PYTHON;
        if (status < 0 && !PyErr_Occurred()) {
            if (val)
                PyErr_SetString(PyExc_RuntimeError, "hv_store failed");
            else
                PyErr_SetObject(PyExc_KeyError, key);
        }
        return status;
    }

    type_error("Can't index", sv);
    status = -1;
    ASSERT_LOCK_PYTHON;
    return status;
}


static PyObject *
pysvrv_concat(PySVRV *self, PyObject *other)
{
    SV* sv1;
    PyObject *pyo_res;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    SET_CUR_PERL;

    sv1 = SvRV(self->rv);
    if (SvTYPE(sv1) == SVt_PVAV) {
	if (other && PySVRV_Check(other)) {
	    SV* sv2 = SvRV(((PySVRV*)other)->rv);
#ifdef MULTI_PERL
	    if (!owned_by((PySVRV*)other, ctx->perl)) {
		pyo_res = NULL;
		goto DONE;
	    }
#endif
	    if (SvTYPE(sv2) == SVt_PVAV) {
		AV* av1 = (AV*)sv1;
		AV* av2 = (AV*)sv2;
		AV* res;
		I32 i, len1, len2;
		SV** svp;
		SV* sv;

		ENTER_PERL;
		res = newAV();
		len1 = av_len(av1) + 1;
		len2 = av_len(av2) + 1;

		av_extend(res, len1 + len2 - 1);

		for (i = 0; i < len1; i++) {
		    svp = av_fetch(av1, i, 0);
		    if (svp) {
			sv = newSVsv(*svp);
			if (!av_store(res, i, sv))
			    SvREFCNT_dec(sv);
		    }
		}

		for (i = 0; i < len2; i++) {
		    svp = av_fetch(av2, i, 0);
		    if (svp) {
			sv = newSVsv(*svp);
			if (!av_store(res, i+len1, sv))
			    SvREFCNT_dec(sv);
		    }
		}

		sv = newRV_noinc((SV*)res);
		ENTER_PYTHON;
		PERL_LOCK;
		pyo_res = PySVRV_New(sv);
		SvREFCNT_dec(sv);  /* since PySVRV_New incremented it */
		PERL_UNLOCK;
		goto DONE;
	    }
	}
	PyErr_SetString(PyExc_TypeError,
			"illegal argument type for perl array concatenation");
	pyo_res = NULL;
    }
    else {
	type_error("Can't concat", sv1);
	pyo_res = NULL;
    }

DONE:
    ASSERT_LOCK_PYTHON;
    return pyo_res;
}


static PyObject *
pysvrv_repeat(PySVRV *self, Py_ssize_t n)
{
    SV* sv;
    PyObject *pyo_res;
    dCTXP;

    ASSERT_LOCK_PYTHON;
    CHECK_OWNED_PY;
    ENTER_PERL;
    SET_CUR_PERL;

    sv = SvRV(self->rv);
    if (SvTYPE(sv) == SVt_PVAV) {
	AV* av = (AV*)sv;
	I32 size = av_len(av)+1;
	AV* res;
	Py_ssize_t res_size;
	Py_ssize_t i, j;
	SV* sv;

	if (n < 0)
	    n = 0;
    
	if (size == 0 || n == 0) {
	    res = newAV();
	}
	else {
	    if (n > PY_SSIZE_T_MAX / size) {
		ENTER_PYTHON;
		return PyErr_NoMemory();
	    }

	    res = newAV();
	    res_size = size * n;
	    av_extend(res, res_size-1);

	    for (i = 0; i < size; i++) {
		SV** svp = av_fetch(av, i, 0);
		if (svp) {
		    for (j = 0; j < n; j++) {
			sv = newSVsv(*svp);
			if (!av_store(res, i + j*size, sv))
			    SvREFCNT_dec(sv);
		    }
		}
	    }
	}
	sv = newRV_noinc((SV*)res);
	ENTER_PYTHON;
	PERL_LOCK;
	pyo_res = PySVRV_New(sv);
	SvREFCNT_dec(sv);  /* since PySVRV_New incremented it */
	PERL_UNLOCK;
    }
    else {
	ENTER_PYTHON;
	type_error("Can't repeat", sv);
	pyo_res = NULL;
    }

    ASSERT_LOCK_PYTHON;
    return pyo_res;
}


static PyObject *
pysvrv_slice(PySVRV *self, PyObject *slice)
{
    Py_ssize_t start, stop, step, count;
    dCTXP;

    if (PySlice_Unpack(slice, &start, &stop, &step) < 0)
        return NULL;
    PERL_LOCK;
    AV *source = (AV *)SvRV(self->rv);
    count = PySlice_AdjustIndices(av_len(source) + 1, &start, &stop, step);
    AV *result = newAV();
    for (Py_ssize_t i = 0; i < count; i++, start += step) {
        SV **item = av_fetch(source, start, 0);
        av_push(result, item ? newSVsv(*item) : newSV(0));
    }
    SV *reference = newRV_noinc((SV *)result);
    PyObject *object = PySVRV_New(reference);
    SvREFCNT_dec(reference);
    PERL_UNLOCK;
    return object;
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

    PERL_LOCK;
    AV *av = (AV *)SvRV(self->rv);
    Py_ssize_t size = av_len(av) + 1;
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
    if (SvREADONLY((SV *)av) || SvTIED_mg((SV *)av, PERL_MAGIC_tied)) {
        PERL_UNLOCK;
        Py_XDECREF(items);
        PyErr_SetString(PyExc_TypeError, "cannot splice a read-only or tied Perl array");
        return -1;
    }

    AV *replacement = newAV();
    for (Py_ssize_t i = 0; i < added; i++)
        av_push(replacement, pyo2sv(PyTuple_GET_ITEM(items, i)));
    PYTHON_UNLOCK;

    if (step == 1) {
        if (array_splice(av, start, removed, added) < 0) {
            ENTER_PERL;
            SvREFCNT_dec((SV *)replacement);
            ENTER_PYTHON;
            Py_XDECREF(items);
            return -1;
        }
        for (Py_ssize_t i = 0; i < added; i++)
            av_store(av, start + i, SvREFCNT_inc(*av_fetch(replacement, i, 0)));
    }
    else if (items) {
        for (Py_ssize_t i = 0; i < added; i++, start += step)
            av_store(av, start, SvREFCNT_inc(*av_fetch(replacement, i, 0)));
    }
    else if (removed) {
        if (step > 0) {
            start += (removed - 1) * step;
            step = -step;
        }
        for (Py_ssize_t i = 0; i < removed; i++, start += step)
            array_splice(av, start, 1, 0);
    }
    SvREFCNT_dec((SV *)replacement);
    ENTER_PYTHON;
    Py_XDECREF(items);
    return 0;
}

static PyNumberMethods pysvrv_as_number = {
    .nb_bool = (inquiry)pysvrv_bool,
};

static PyMappingMethods pysvrv_as_mapping = {
    (lenfunc)pysvrv_length, /* mp_length */
    (binaryfunc)pysvrv_subscript, /* mp_subscript */
    (objobjargproc)pysvrv_ass_sub, /* mp_ass_subscript */
};

static PySequenceMethods pysvrv_as_sequence = {
    .sq_length = (lenfunc)pysvrv_length,
    .sq_concat = (binaryfunc)pysvrv_concat,
    .sq_repeat = (ssizeargfunc)pysvrv_repeat,
    .sq_item = (ssizeargfunc)pysvrv_item,
    .sq_contains = (objobjproc)pysvrv_contains,
};


//XXX must compile as a C++ file on Windows
PyTypeObject SVRVtype = {
    PyVarObject_HEAD_INIT(&PyType_Type, 0)
    .tp_name = "perl ref",
    .tp_basicsize = sizeof(PySVRV),
    .tp_dealloc = (destructor)pysvrv_dealloc,
    .tp_repr = (reprfunc)pysvrv_repr,
    .tp_as_number = &pysvrv_as_number,
    .tp_as_sequence = &pysvrv_as_sequence,
    .tp_as_mapping = &pysvrv_as_mapping,
    .tp_call = (ternaryfunc)pysvrv_call,
    .tp_getattro = (getattrofunc)pysvrv_getattro,
    .tp_setattro = (setattrofunc)pysvrv_setattro,
    .tp_methods = pysvrv_methods,
};

#ifdef __cplusplus
}
#endif

