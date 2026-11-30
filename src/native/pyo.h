#ifndef PYPERL_PYO_H
#define PYPERL_PYO_H

/* Copyright 2001 ActiveState */
#include "PerlPyErr.h"

void pyperl_route_xs(pTHX);
SV *newPerlPyObject_noinc(PyObject *object);
SV *newPerlPyObject_inc(PyObject *object);
PyObject *PerlPyObject_pyo(SV *reference);
PyObject *PerlPyObject_pyo_or_null(SV *reference);
bool PerlPyObject_uncopyable(SV *reference);
void PerlPyObject_transplant(SV *target, SV *donor);

SV *newPerlPyErr(PerlPyErr **error);
PerlPyErr *PerlPyErr_from_sv(SV *reference);

#endif
