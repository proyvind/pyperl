#ifndef PYPERL_PYCOMPAT_H
#define PYPERL_PYCOMPAT_H

#include <Python.h>
#include <pythread.h>
#include <stdlib.h>

#if PY_VERSION_HEX < 0x030A0000
#error "PyPerl requires CPython 3.10 or newer"
#endif

static inline int pyperl_python_attached(void)
{
#if PY_VERSION_HEX >= 0x030D0000
    return PyThreadState_GetUnchecked() != NULL;
#else
    PyThreadState *state = _PyThreadState_UncheckedGet();
    return state && state->thread_id == PyThread_get_thread_ident();
#endif
}

#if PY_VERSION_HEX < 0x030D0000
static inline PyObject *pyperl_import_module_ref(const char *name)
{
    return Py_XNewRef(PyImport_AddModule(name));
}
#define PyImport_AddModuleRef pyperl_import_module_ref
#endif

#endif
