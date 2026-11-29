/* Perl's dynamically loaded XS modules need the bridge's symbols globally. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <Python.h>
#include <dlfcn.h>

#ifndef EXT_SUFFIX
#define EXT_SUFFIX ".so"
#endif

PyMODINIT_FUNC
PyInit_perl(void)
{
    Dl_info location;
    const char *basename;
    size_t directory_length;
    char *path;
    void *handle;
    PyObject *(*initialize)(void);

    if (!dladdr((void *)PyInit_perl, &location)) {
        PyErr_SetString(PyExc_ImportError, "Cannot locate the PyPerl extension");
        return NULL;
    }
    basename = strrchr(location.dli_fname, '/');
    directory_length = basename ? (size_t)(basename + 1 - location.dli_fname) : 0;
    path = PyMem_Malloc(directory_length + sizeof("perl2" EXT_SUFFIX));
    if (!path)
        return PyErr_NoMemory();
    memcpy(path, location.dli_fname, directory_length);
    memcpy(path + directory_length, "perl2" EXT_SUFFIX, sizeof("perl2" EXT_SUFFIX));

    handle = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    PyMem_Free(path);
    if (!handle) {
        PyErr_SetString(PyExc_ImportError, dlerror());
        return NULL;
    }
    initialize = (PyObject *(*)(void))dlsym(handle, "PyInit_perl2");
    if (!initialize) {
        PyErr_SetString(PyExc_ImportError, dlerror());
        dlclose(handle);
        return NULL;
    }
    /* Keep the bridge loaded for the lifetime of the process. */
    return initialize();
}
