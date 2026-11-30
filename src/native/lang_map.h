/* Copyright 2000-2001 ActiveState
 */

extern PyObject* sv2pyo(SV* sv);
extern SV* pyo2sv(PyObject *o);
PyObject *pyperl_array_value(AV *array, SSize_t index);

int initialize_protocols(PyObject *module);
