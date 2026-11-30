#ifndef PYPERL_PERLPYERR_H
#define PYPERL_PERLPYERR_H

/* Copyright 2000-2001 ActiveState
 */

typedef
struct {
    PyObject *type;
    PyObject *value;
    PyObject *traceback;
} PerlPyErr;

#endif
