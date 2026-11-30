#define PY_SSIZE_T_CLEAN
/* Copyright 2000-2001 ActiveState
 */

#include "../pycompat.h"
#include "EXTERN.h"
#include "perl.h"
#include "XSUB.h"

#include "PerlPyErr.h"
#include "../lang_lock.h"
#include "../lang_map.h"
#include "../thrd_ctx.h"
#include "../pyo.h"
#include "../perlmodule.h"

/* so we can use different typemaps for borrowed/owned obj refs */
typedef PyObject NewPyObject;
typedef PyObject NewPyObjectX;

static PerlPyErr *
PerlPyErr_err(SV *value)
{
    PerlPyErr *error = PerlPyErr_from_sv(value);
    if (!error)
        croak("Not a Python::Err");
    return error;
}

static void
croak_on_py_exception(void)
{
    /* Enter with python lock.
       Leave through croaking with the perl lock.
     */
    dCTX;
    SV* py_err_sv;
    PerlPyErr* py_err;
    ASSERT_LOCK_PYTHON;

    ENTER_PERL;
    py_err_sv = newPerlPyErr(&py_err);

    ENTER_PYTHON;
    PyErr_Fetch(&py_err->type, &py_err->value, &py_err->traceback);
    PyErr_NormalizeException(&py_err->type, &py_err->value, &py_err->traceback);

    ENTER_PERL;
    if (py_err->type) {
        sv_setsv(ERRSV, py_err_sv);
        SvREFCNT_dec(py_err_sv);
        ASSERT_LOCK_PERL;
        croak(Nullch);
    }
    else {
        SvREFCNT_dec(py_err_sv);
        ASSERT_LOCK_PERL;
        croak("No python exception");
    }
}

/* Enter with Perl and return with Python. Keep Perl's numeric indexing of
   lists while passing slice and __index__ objects through to CPython. */
static PyObject *
item_key(pTHX_ PyObject *owner, SV *key)
{
    dCTX;
    ENTER_PYTHON;
    if (PyList_Check(owner) || PyTuple_Check(owner)) {
        ENTER_PERL;
        if (!SvROK(key)) {
            IV index = SvIV(key);
            ENTER_PYTHON;
            return PyLong_FromLongLong(index);
        }
        ENTER_PYTHON;
    }
    PERL_LOCK;
    PyObject *converted = sv2pyo(key);
    PERL_UNLOCK;
    return converted;
}


/* Install defaults atomically when Python shares a globals dict between threads. */
static int
ensure_builtins(PyObject *globals)
{
#if PY_VERSION_HEX >= 0x03040000
    PyObject *key = PyUnicode_FromString("__builtins__");
    if (!key)
        return -1;
#if PY_VERSION_HEX >= 0x030D0000
    int status = PyDict_SetDefaultRef(globals, key, PyEval_GetBuiltins(), NULL);
#else
    int status = PyDict_SetDefault(globals, key, PyEval_GetBuiltins()) ? 0 : -1;
#endif
    Py_DECREF(key);
    return status;
#else
    if (PyDict_GetItemString(globals, "__builtins__"))
        return 0;
    return PyDict_SetItemString(globals, "__builtins__", PyEval_GetBuiltins());
#endif
}


MODULE = Python::Object        PACKAGE = Python

PROTOTYPES: DISABLE

NewPyObject *
object(sv)
     SV* sv
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     PERL_LOCK;
     RETVAL = sv2pyo(sv);
     PYTHON_UNLOCK;
     ASSERT_LOCK_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
int(sv)
     SV* sv
   PREINIT:
     long i;
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     i = SvIV(sv);
     ENTER_PYTHON;
     RETVAL = Py_BuildValue("l", i);
     ENTER_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
long(sv)
     SV* sv
   PREINIT:
     dCTX;
     STRLEN my_na;
     char *s;
   CODE:
     ASSERT_LOCK_PERL;
     s = SvPV(sv, my_na);
     ENTER_PYTHON;
     RETVAL = PyLong_FromString(s, NULL, 10);
     if (!RETVAL)
         croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
float(sv)
     SV* sv
   PREINIT:
     dCTX;
     double d;
   CODE:
     ASSERT_LOCK_PERL;
     d = SvNV(sv);
     ENTER_PYTHON;
     RETVAL = Py_BuildValue("d", d);
     ENTER_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
complex(real, imag)
     double real
     double imag
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyComplex_FromDoubles(real, imag);
     ENTER_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
list(...)
   PREINIT:
     dCTX;
     int i;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyList_New(items);
     if (!RETVAL)
         croak_on_py_exception();
     PERL_LOCK;
     for (i = 0; i < items; i++) {
    PyList_SetItem(RETVAL, i, sv2pyo(ST(i)));
     }
     PYTHON_UNLOCK;
     ASSERT_LOCK_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
tuple(...)
   PREINIT:
     dCTX;
     int i;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyTuple_New(items);
     if (!RETVAL)
         croak_on_py_exception();
     PERL_LOCK;
     for (i = 0; i < items; i++) {
    PyTuple_SetItem(RETVAL, i, sv2pyo(ST(i)));
     }
     PYTHON_UNLOCK;
     ASSERT_LOCK_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
dict(...)
   PREINIT:
     dCTX;
     int i;
   CODE:
     if (items % 2 && PL_dowarn)
         warn("Odd number of elements in dict initializer");
     ENTER_PYTHON;
     RETVAL = PyDict_New();
     if (!RETVAL)
         croak_on_py_exception();
     for (i = 0; i < items; i += 2) {
         PERL_LOCK;
         PyObject *key = sv2pyo(ST(i));
         PyObject *value = key ? (i + 1 < items ? sv2pyo(ST(i + 1)) : Py_NewRef(Py_None)) : NULL;
         PERL_UNLOCK;
         int status = value ? PyDict_SetItem(RETVAL, key, value) : -1;
         Py_XDECREF(key);
         Py_XDECREF(value);
         if (status < 0) {
             Py_DECREF(RETVAL);
             croak_on_py_exception();
         }
     }
     ENTER_PERL;
   OUTPUT:
     RETVAL

void
PyO_transplant(self, donor)
     SV* self
     SV* donor
   CODE:
     PerlPyObject_transplant(self, donor);


NewPyObjectX *
PyObject_GetAttr(o, attrname)
     PyObject *o
     SV *attrname
   PREINIT:
     dCTX;
     PyObject *py_attrname;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     PERL_LOCK;
     py_attrname = sv2pyo(attrname);
     PERL_UNLOCK;
     RETVAL = PyObject_GetAttr(o, py_attrname);
     Py_DECREF(py_attrname);
     if (!RETVAL)
         croak_on_py_exception();
   OUTPUT:
     RETVAL

int
PyObject_SetAttr(o, attrname, v)
     PyObject* o
     SV* attrname
     SV* v
   PREINIT:
     dCTX;
     PyObject *py_attrname;
     PyObject *py_v;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     PERL_LOCK;
     py_attrname = sv2pyo(attrname);
     py_v = sv2pyo(v);
     PERL_UNLOCK;
     RETVAL = PyObject_SetAttr(o, py_attrname, py_v);
     Py_DECREF(py_attrname);
     Py_DECREF(py_v);
     if (RETVAL == -1)
         croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL
     
int
PyObject_DelAttr(o, attrname)
     PyObject* o
     SV* attrname
   PREINIT:
     dCTX;
     PyObject *py_attrname;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     PERL_LOCK;
     py_attrname = sv2pyo(attrname);
     PERL_UNLOCK;
     RETVAL = PyObject_DelAttr(o, py_attrname);
     Py_DECREF(py_attrname);
     if (RETVAL == -1)
         croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL

int
PyObject_HasAttr(o, attrname)
     PyObject* o
     SV* attrname
   PREINIT:
     dCTX;
     PyObject *py_attrname;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     PERL_LOCK;
     py_attrname = sv2pyo(attrname);
     PERL_UNLOCK;
     PyObject *attribute = py_attrname ? PyObject_GetAttr(o, py_attrname) : NULL;
     Py_XDECREF(py_attrname);
     RETVAL = attribute != NULL;
     Py_XDECREF(attribute);
     if (!RETVAL) {
         if (!PyErr_ExceptionMatches(PyExc_AttributeError))
             croak_on_py_exception();
         PyErr_Clear();
     }
     ENTER_PERL;
   OUTPUT:
     RETVAL

NewPyObjectX *
PyObject_GetItem(o, key)
     PyObject *o
     SV *key
   PREINIT:
     dCTX;
     PyObject *py_key;
   CODE:
     py_key = item_key(aTHX_ o, key);
     RETVAL = py_key ? PyObject_GetItem(o, py_key) : NULL;
     Py_XDECREF(py_key);
     if (!RETVAL)
         croak_on_py_exception();
   OUTPUT:
     RETVAL

int
PyObject_SetItem(o, key, v)
     PyObject* o
     SV* key
     SV* v
   PREINIT:
     dCTX;
     PyObject *py_key;
     PyObject *py_v;
   CODE:
     py_key = item_key(aTHX_ o, key);
     PERL_LOCK;
     py_v = py_key ? sv2pyo(v) : NULL;
     PERL_UNLOCK;
     RETVAL = py_v ? PyObject_SetItem(o, py_key, py_v) : -1;
     Py_XDECREF(py_key);
     Py_XDECREF(py_v);
     if (RETVAL < 0)
         croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL

int
PySequence_Contains(o, key)
    PyObject *o
    SV *key
    PREINIT:
        dCTX;
        PyObject *py_key;
    CODE:
        PYTHON_LOCK;
        py_key = sv2pyo(key);
        PERL_UNLOCK;
        RETVAL = py_key ? PySequence_Contains(o, py_key) : -1;
        Py_XDECREF(py_key);
        if (RETVAL < 0)
            croak_on_py_exception();
        ENTER_PERL;
    OUTPUT:
        RETVAL


int
PyObject_DelItem(o, key)
     PyObject *o
     SV *key
   PREINIT:
     dCTX;
     PyObject *py_key;
   CODE:
     py_key = item_key(aTHX_ o, key);
     RETVAL = py_key ? PyObject_DelItem(o, py_key) : -1;
     Py_XDECREF(py_key);
     if (RETVAL < 0)
         croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL

int
PyObject_RichCompareBool(o1, o2, opid)
     PyObject *o1
     PyObject *o2
     int opid
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyObject_RichCompareBool(o1, o2, opid);
     if (RETVAL == -1 && PyErr_Occurred())
    croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL

int
PyObject_Compare(a, b)
    PyObject *a
    PyObject *b
    PREINIT:
        dCTX;
        int less, greater;
    CODE:
        ENTER_PYTHON;
        less = PyObject_RichCompareBool(a, b, Py_LT);
        if (less < 0)
            croak_on_py_exception();
        greater = PyObject_RichCompareBool(a, b, Py_GT);
        if (greater < 0)
            croak_on_py_exception();
        RETVAL = greater - less;
        ENTER_PERL;
    OUTPUT:
        RETVAL

IV
PyObject_Hash(o)
     PyObject *o
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyObject_Hash(o);
     if (RETVAL == -1)
    croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL

IV
id(o)
     PyObject *o
   CODE:
     ASSERT_LOCK_PERL;
     RETVAL = (IV)o;
   OUTPUT:
     RETVAL

IV
PyObject_Length(o)
     PyObject *o
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyObject_Length(o);
     if (RETVAL == -1)
    croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL


int
PyObject_IsTrue(o,...)
     PyObject *o
     # ... because bool overloading provide additional arguments
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyObject_IsTrue(o);
     if (RETVAL < 0)
         croak_on_py_exception();
     ENTER_PERL;
   OUTPUT:
     RETVAL

NewPyObject *
PyObject_Type(o)
     PyObject *o
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = PyObject_Type(o);
     ENTER_PERL;
   OUTPUT:
     RETVAL

SV*
PyObject_Str(o,...)
     PyObject *o
     # ... because stringify overloading provide additional arguments
   ALIAS:
     Python::PyObject_Str  = 1
     Python::PyObject_Repr = 2
   PREINIT:
     dCTX;
     PyObject *str_o;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     str_o = (ix == 1) ? PyObject_Str(o) : PyObject_Repr(o);
     if (!str_o)
         croak_on_py_exception();
     Py_ssize_t length;
     const char *text = PyUnicode_AsUTF8AndSize(str_o, &length);
     if (!text) {
         Py_DECREF(str_o);
         croak_on_py_exception();
     }
     PERL_LOCK;
     RETVAL = newSVpvn_utf8(text, length, 1);
     PERL_UNLOCK;
     Py_DECREF(str_o);
     ENTER_PERL;
   OUTPUT:
     RETVAL

void
PyRun_SimpleString(str)
     char* str
   PREINIT:
     dCTX;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     if (PyRun_SimpleString(str) == -1) {
    /* There is no way to get at the python exception when using
     * this entry point to the API
     */
    ENTER_PERL;
    croak("PyRun_SimpleString failed");
     }
     ENTER_PERL;

NewPyObjectX *
eval(str,...)
     char* str
   ALIAS:
     Python::eval = 1
     Python::exec = 2
   PREINIT:
     dCTX;
     PyObject *main_module = NULL;
     PyObject *globals = 0;
     PyObject *locals = 0;
   CODE:
     if (items > 3)
        croak("Too many arguments");
     if (items > 1)
        globals = PerlPyObject_pyo(ST(1));
     if (items > 2)
        locals = PerlPyObject_pyo(ST(2));
     ENTER_PYTHON;
     if (!globals) {
        main_module = PyImport_AddModuleRef("__main__");
        if (main_module == NULL)
            croak_on_py_exception();
        globals = PyModule_GetDict(main_module);
     }
     if (!locals)
        locals = globals;

     if (!PyDict_Check(locals) || !PyDict_Check(globals))
     {
        Py_XDECREF(main_module);
        ENTER_PERL;
        croak("The 2nd and 3rd argument must be dictionaries");
     }

     RETVAL = ensure_builtins(globals) < 0 ? NULL :
         PyRun_String(str, (ix == 1) ? Py_eval_input : Py_file_input, globals, locals);
     Py_XDECREF(main_module);
     if (!RETVAL)
    croak_on_py_exception();
   OUTPUT:
     RETVAL
     

NewPyObjectX *
PyObject_CallObject(o, ...)
     PyObject *o
   PREINIT:
     dCTX;
     int i;
     PyObject *args = NULL;
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     if (items > 1) {
         PERL_LOCK;
         args = PyTuple_New(items - 1);
         if (args) {
             for (i = 1; i < items; i++) {
                 PyObject *item = sv2pyo(ST(i));
                 if (!item)
                     break;
                 PyTuple_SET_ITEM(args, i - 1, item);
             }
         }
         PERL_UNLOCK;
         if (!args || i != items) {
             Py_XDECREF(args);
             croak_on_py_exception();
         }
     }
     RETVAL = PyObject_CallObject(o, args);
     Py_XDECREF(args);
     if (!RETVAL)
         croak_on_py_exception();
   OUTPUT:
     RETVAL

NewPyObjectX *
PyEval_CallObjectWithKeywords(o,...)
    PyObject *o
    PREINIT:
        dCTX;
        PyObject *alist = NULL;
        PyObject *kwdict = NULL;

        PyObject *t1 = NULL;
        PyObject *t2 = NULL;
    CODE:
        ASSERT_LOCK_PERL;
        if (items > 3) {
            croak("Too many arguments");
        }

        RETVAL = NULL;

        if (items >= 2) {
            /* make a tuple out of ST(1) */
            alist = PerlPyObject_pyo_or_null(ST(1));
            if (alist) {
                ENTER_PYTHON;
                if (!PyTuple_Check(alist)) {
                    if (!PySequence_Check(alist)) {
                        PyErr_SetString(PyExc_TypeError, "2nd argument must be a sequence");
                        goto done;
                    }
                    t1 = PySequence_Tuple(alist);
                    if (t1 == NULL)
                        goto done;
                    alist = t1;
                }
                ENTER_PERL;
            }
            else {
                SV* sv = ST(1);
                if (SvROK(sv) && SvTYPE(SvRV(sv)) == SVt_PVAV) {
                    AV* av = (AV*)SvRV(sv);
                    int alen = av_len(av) + 1;
                    int i;

                    ENTER_PYTHON;
                    t1 = PyTuple_New(alen);
                    if (t1 == NULL)
                        goto done;

                    ENTER_PERL;
                    for (i = 0; i < alen; i++) {
                        SV **svp = av_fetch(av, i, 0);
                        PyObject *item;
                        PYTHON_LOCK;
                        item = svp ? sv2pyo(*svp) : Py_NewRef(Py_None);
                        PERL_UNLOCK;
                        if (!item)
                            goto done;
                        PyTuple_SET_ITEM(t1, i, item);
                        ENTER_PERL;
                    }
                    alist = t1;
                }
                else if (SvOK(sv)) {  /* not an array */
                    ENTER_PYTHON;
                    PyErr_SetString(PyExc_TypeError, "2nd argument must be an array reference");
                    goto done;
                }
            }
        }
        if (items == 3) {
            /* make a dict out of ST(2) */
            kwdict = PerlPyObject_pyo_or_null(ST(2));
            if (kwdict) {
                ENTER_PYTHON;
                if (!PyDict_Check(kwdict)) {
                    PyErr_SetString(PyExc_TypeError, "3rd argument must be a dictionary");
                    goto done;
                }
                ENTER_PERL;
            }
            else {
                SV* sv = ST(2);
                if (SvROK(sv) && SvTYPE(SvRV(sv)) == SVt_PVHV) {
                    HV* hv = (HV*)SvRV(sv);
                    HE* entry;

                    ENTER_PYTHON;
                    t2 =  PyDict_New();
                    if (t2 == NULL)
                        goto done;

                    ENTER_PERL;
                    hv_iterinit(hv);
                    while( (entry = hv_iternext(hv))) {
                        PyObject *key;
                        PyObject *val;

                        SV *key_sv = hv_iterkeysv(entry);
                        SV *val_sv = hv_iterval(hv, entry);
                        int status;

                        PYTHON_LOCK;
                        key = sv2pyo(key_sv);
                        val = key ? sv2pyo(val_sv) : NULL;
                        PERL_UNLOCK;

                        status = val ? PyDict_SetItem(t2, key, val) : -1;
                        Py_XDECREF(key);
                        Py_XDECREF(val);
                        if (status < 0)
                            goto done;
                        ENTER_PERL;
                    }
                    kwdict = t2;
                }
                else if (SvOK(sv)) {  /* not a hash */
                    ENTER_PYTHON;
                    PyErr_SetString(PyExc_TypeError, "3rd argument must be a hash reference");
                    goto done;
                }
            }
        }

        ENTER_PYTHON;
        if (!alist)
            alist = t1 = PyTuple_New(0);
        if (alist)
            RETVAL = PyObject_Call(o, alist, kwdict);
        done:
            Py_XDECREF(t1);
            Py_XDECREF(t2);
            if (!RETVAL)
        croak_on_py_exception();
    OUTPUT:
        RETVAL

NewPyObject *
PyImport_ImportModule(name)
    char* name
    PREINIT:
        dCTX;
    CODE:
        ASSERT_LOCK_PERL;
        ENTER_PYTHON;
        RETVAL = PyImport_ImportModule(name);
        if (!RETVAL)
            croak_on_py_exception();
        ENTER_PERL;
    OUTPUT:
        RETVAL

int
PyNumber_Check(o)
     SV* o
   PREINIT:
     dCTX;
     PyObject *pyo = PerlPyObject_pyo_or_null(o);
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = pyo ? PyNumber_Check(pyo) : 0;
     ENTER_PERL;
   OUTPUT:
     RETVAL

int
PySequence_Check(o)
     SV* o
   PREINIT:
     dCTX;
     PyObject *pyo = PerlPyObject_pyo_or_null(o);
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = pyo ? PySequence_Check(pyo) : 0;
     ENTER_PERL;
   OUTPUT:
     RETVAL

int
PyMapping_Check(o)
     SV* o
   PREINIT:
     dCTX;
     PyObject *pyo = PerlPyObject_pyo_or_null(o);
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = pyo ? PyMapping_Check(pyo) : 0;
     ENTER_PERL;
   OUTPUT:
     RETVAL

int
PyCallable_Check(o)
     SV* o
   PREINIT:
     dCTX;
     PyObject *pyo = PerlPyObject_pyo_or_null(o);
   CODE:
     ASSERT_LOCK_PERL;
     ENTER_PYTHON;
     RETVAL = pyo ? PyCallable_Check(pyo) : 0;
     ENTER_PERL;
   OUTPUT:
     RETVAL


void
raise(type, value)
    SV* type
    SV* value
      PREINIT:
        dCTX;
    PyObject *type_pyo;
    PyObject *value_pyo;
      CODE:
        ASSERT_LOCK_PERL;
    PYTHON_LOCK;
    type_pyo = sv2pyo(type);
    value_pyo = sv2pyo(value);
    PERL_UNLOCK;
    if (type_pyo && value_pyo)
        PyErr_SetObject(type_pyo, value_pyo);
    Py_XDECREF(type_pyo);
    Py_XDECREF(value_pyo);
    croak_on_py_exception();

BOOT:
    pyperl_route_xs(aTHX);
    if (!Py_IsInitialized()) {
#ifdef BOOT_FROM_PERL
        pyperl_start_python(aTHX);
#else
        croak("Rebuild PyPerl with PYPERL_BOOT_FROM_PERL=1 to embed Python");
#endif
    }


MODULE = Python::Object        PACKAGE = Python::Err

NewPyObject*
type(self)
    PerlPyErr *self
      ALIAS:
    Python::Err::type      = 1
    Python::Err::value     = 2
    Python::Err::traceback = 3
      PREINIT:
        dCTX;
      CODE:
        ASSERT_LOCK_PERL;
    switch (ix) {
    case 1:    RETVAL = self->type;      break;
    case 2:    RETVAL = self->value;     break;
    case 3:    RETVAL = self->traceback; break;
    default: croak("Unknown attribute (%d)", (int)ix);
        }
        if (!RETVAL)
            XSRETURN_UNDEF;
        ENTER_PYTHON;
        Py_INCREF(RETVAL);
        ENTER_PERL;
      OUTPUT:
    RETVAL

SV*
as_string(self,...)
    PerlPyErr *self
        # ... because stringify overloading provide additional arguments
      PREINIT:
        dCTX;
    PyObject *str;
      CODE:
        ASSERT_LOCK_PERL;
        ENTER_PYTHON;
    str = PyObject_Str(self->type);
        PERL_LOCK;
    RETVAL = newSVpv("", 0);
        if (str && PyUnicode_Check(str)) {
        sv_catpv(RETVAL, "python.");
            sv_catpv(RETVAL, PyUnicode_AsUTF8(str));
        }
        else
            sv_catpv(RETVAL, "python");
        Py_XDECREF(str);
        str = 0;
        PERL_UNLOCK;

        if (self->value &&
            (str = PyObject_Str(self->value)) &&
            PyUnicode_Check(str))
        {
        PERL_LOCK;
            sv_catpv(RETVAL, ": ");
            sv_catpv(RETVAL, PyUnicode_AsUTF8(str));
            PERL_UNLOCK;
        }
        Py_XDECREF(str);
        ENTER_PERL;
    if (!SvCUR(RETVAL) || SvEND(RETVAL)[-1] != '\n')
        sv_catpvn(RETVAL, "\n", 1);
      OUTPUT:
    RETVAL

int
as_bool(self,...)
    PerlPyErr *self
        # ... because bool overloading provide additional arguments
      CODE:
        ASSERT_LOCK_PERL;
    PERL_UNUSED_VAR(self);
    RETVAL = 1;
      OUTPUT:
        RETVAL


SV*
Exception(...)
      ALIAS:
    Python::Err::Exception = 1
    Python::Err::ArithmeticError = 2
    Python::Err::LookupError = 3
    Python::Err::AssertionError = 4
    Python::Err::AttributeError = 5
    Python::Err::EOFError = 6
    Python::Err::FloatingPointError = 7
    Python::Err::EnvironmentError = 8
    Python::Err::IOError = 9
    Python::Err::OSError = 10
    Python::Err::ImportError = 11
    Python::Err::IndexError = 12
    Python::Err::KeyError = 13
    Python::Err::KeyboardInterrupt = 14
    Python::Err::MemoryError = 15
    Python::Err::NameError = 16
    Python::Err::OverflowError = 17
    Python::Err::RuntimeError = 18
    Python::Err::NotImplementedError = 19
    Python::Err::SyntaxError = 20
    Python::Err::SystemError = 21
    Python::Err::SystemExit = 22
    Python::Err::TypeError = 23
    Python::Err::UnboundLocalError = 24
    Python::Err::UnicodeError = 25
    Python::Err::ValueError = 26
    Python::Err::ZeroDivisionError = 27
      PREINIT:
        dCTX;
    PyObject* e;
      CODE:
        ASSERT_LOCK_PERL;
        if (items > 1)
        croak("Usage: Python::Err:Exception( [ OBJ ] )");
    switch (ix) {
    case  1: e = PyExc_Exception; break;
    case  2: e = PyExc_ArithmeticError; break;
    case  3: e = PyExc_LookupError; break;
    case  4: e = PyExc_AssertionError; break;
    case  5: e = PyExc_AttributeError; break;
    case  6: e = PyExc_EOFError; break;
    case  7: e = PyExc_FloatingPointError; break;
    case  8: e = PyExc_EnvironmentError; break;
    case  9: e = PyExc_IOError; break;
    case 10: e = PyExc_OSError; break;
    case 11: e = PyExc_ImportError; break;
    case 12: e = PyExc_IndexError; break;
    case 13: e = PyExc_KeyError; break;
    case 14: e = PyExc_KeyboardInterrupt; break;
    case 15: e = PyExc_MemoryError; break;
    case 16: e = PyExc_NameError; break;
    case 17: e = PyExc_OverflowError; break;
    case 18: e = PyExc_RuntimeError; break;
    case 19: e = PyExc_NotImplementedError; break;
    case 20: e = PyExc_SyntaxError; break;
    case 21: e = PyExc_SystemError; break;
    case 22: e = PyExc_SystemExit; break;
    case 23: e = PyExc_TypeError; break;
    case 24: e = PyExc_UnboundLocalError; break;
    case 25: e = PyExc_UnicodeError; break;
    case 26: e = PyExc_ValueError; break;
    case 27: e = PyExc_ZeroDivisionError; break;
    default: croak("Bad exception selector (%d)", (int)ix); break;
    }
    if (items) {
            SV* argsv = ST(0);
        PyObject* arg;
            if (SvROK(argsv) && sv_derived_from(argsv, "Python::Err")) {
            arg = PerlPyErr_err(argsv)->type;
             }
             else {
        arg = PerlPyObject_pyo_or_null(argsv);
             }
        ENTER_PYTHON;
        int matches = arg && PyErr_GivenExceptionMatches(arg, e);
        ENTER_PERL;
        RETVAL = boolSV(matches);
    }
    else {
        PYTHON_LOCK;
        RETVAL = newPerlPyObject_inc(e);
        PYTHON_UNLOCK;
        }
    ASSERT_LOCK_PERL;
      OUTPUT:
    RETVAL


MODULE = Python::Object        PACKAGE = Python::Object
