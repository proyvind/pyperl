#ifndef PYPERL_PYCOMPAT_H
#define PYPERL_PYCOMPAT_H

#include <Python.h>
#include <stdlib.h>

#ifndef Py_STRINGIFY
#define PYPERL_STRINGIFY(value) #value
#define Py_STRINGIFY(value) PYPERL_STRINGIFY(value)
#endif

#if PY_VERSION_HEX < 0x030A0000
static inline PyObject *pyperl_newref(PyObject *object) { Py_INCREF(object); return object; }
static inline PyObject *pyperl_xnewref(PyObject *object) { Py_XINCREF(object); return object; }
#define Py_NewRef(o) pyperl_newref((PyObject *)(o))
#define Py_XNewRef(o) pyperl_xnewref((PyObject *)(o))
static inline int pyperl_add_object_ref(PyObject *module, const char *name, PyObject *value)
{
    Py_INCREF(value);
    int status = PyModule_AddObject(module, name, value);
    if (status < 0) {
        Py_DECREF(value);
    }
    return status;
}
#define PyModule_AddObjectRef pyperl_add_object_ref
#endif

#if PY_VERSION_HEX < 0x030D0000
static inline PyObject *pyperl_import_module_ref(const char *name)
{
    return Py_XNewRef(PyImport_AddModule(name));
}
#define PyImport_AddModuleRef pyperl_import_module_ref
#endif

#ifndef Py_XSETREF
#define Py_XSETREF(destination, source) do { \
    PyObject *old_reference = (PyObject *)(destination); \
    (destination) = (source); \
    Py_XDECREF(old_reference); \
} while (0)
#endif

#if PY_VERSION_HEX < 0x03090000
#define PyInterpreterState_Get() (PyThreadState_Get()->interp)
#define PyThreadState_GetInterpreter(state) ((state)->interp)
#define PyObject_CallOneArg(callable, argument) PyObject_CallFunctionObjArgs(callable, argument, NULL)
#endif

#if PY_VERSION_HEX < 0x03070000
static inline PyInterpreterState *pyperl_main_interpreter(void)
{
    PyInterpreterState *interp = PyInterpreterState_Head();
    while (PyInterpreterState_Next(interp))
        interp = PyInterpreterState_Next(interp);
    return interp;
}
#define PyInterpreterState_Main pyperl_main_interpreter
#endif

#if PY_VERSION_HEX < 0x03040000
#define PyMem_RawMalloc malloc
#define PyMem_RawFree free
#endif
#if PY_VERSION_HEX < 0x03050000
#define PyMem_RawCalloc calloc
#endif

#if PY_VERSION_HEX < 0x03030000
static inline const char *pyperl_utf8(PyObject *value, Py_ssize_t *length)
{
    if (!PyUnicode_Check(value)) {
        PyErr_SetString(PyExc_TypeError, "expected a Unicode string");
        return NULL;
    }
    PyObject *encoded = _PyUnicode_AsDefaultEncodedString(value, NULL);
    if (!encoded)
        return NULL;
    if (length)
        *length = PyBytes_GET_SIZE(encoded);
    return PyBytes_AS_STRING(encoded);
}
#define PyUnicode_AsUTF8AndSize pyperl_utf8
#define PyUnicode_AsUTF8(value) pyperl_utf8(value, NULL)
#define PyUnicode_GET_LENGTH PyUnicode_GET_SIZE
static inline PyObject *pyperl_substring(PyObject *value, Py_ssize_t start, Py_ssize_t end)
{
    return PySequence_GetSlice(value, start, end);
}
#define PyUnicode_Substring pyperl_substring
#endif

#if PY_VERSION_HEX < 0x03020000
#define PyUnicode_EncodeFSDefault(value) PyUnicode_AsEncodedString(value, Py_FileSystemDefaultEncoding, "strict")
static inline long long pyperl_long_overflow(PyObject *value, int *overflow)
{
    *overflow = 0;
    long long number = PyLong_AsLongLong(value);
    if (number == -1 && PyErr_ExceptionMatches(PyExc_OverflowError)) {
        PyErr_Clear();
        *overflow = Py_SIZE(value) < 0 ? -1 : 1;
    }
    return number;
}
#define PyLong_AsLongLongAndOverflow pyperl_long_overflow
#endif

#if PY_VERSION_HEX < 0x03060100
static inline int pyperl_slice_unpack(PyObject *object, Py_ssize_t *start, Py_ssize_t *stop, Py_ssize_t *step)
{
    PySliceObject *slice = (PySliceObject *)object;
    *step = 1;
    if (slice->step != Py_None && !_PyEval_SliceIndex(slice->step, step))
        return -1;
    if (!*step) {
        PyErr_SetString(PyExc_ValueError, "slice step cannot be zero");
        return -1;
    }
    if (*step < -PY_SSIZE_T_MAX)
        *step = -PY_SSIZE_T_MAX;
    *start = *step < 0 ? PY_SSIZE_T_MAX : 0;
    *stop = *step < 0 ? PY_SSIZE_T_MIN : PY_SSIZE_T_MAX;
    if ((slice->start != Py_None && !_PyEval_SliceIndex(slice->start, start)) ||
        (slice->stop != Py_None && !_PyEval_SliceIndex(slice->stop, stop)))
        return -1;
    return 0;
}
static inline Py_ssize_t pyperl_slice_adjust(Py_ssize_t length, Py_ssize_t *start,
                                             Py_ssize_t *stop, Py_ssize_t step)
{
    Py_ssize_t lower = step < 0 ? -1 : 0;
    Py_ssize_t upper = step < 0 ? length - 1 : length;
    if (*start < 0) *start += length;
    if (*stop < 0) *stop += length;
    if (*start < lower) *start = lower;
    if (*start > upper) *start = upper;
    if (*stop < lower) *stop = lower;
    if (*stop > upper) *stop = upper;
    if (step < 0 && *stop < *start)
        return (*start - *stop - 1) / (-step) + 1;
    if (step > 0 && *start < *stop)
        return (*stop - *start - 1) / step + 1;
    return 0;
}
#define PySlice_Unpack pyperl_slice_unpack
#define PySlice_AdjustIndices pyperl_slice_adjust
#endif

#endif
