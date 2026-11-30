#ifndef PYPERL_BRIDGE_STATE_H
#define PYPERL_BRIDGE_STATE_H

#include "pycompat.h"

#define PYPERL_STATE_KEY "_pyperl.native_module"

struct pyperl_handle;
typedef struct {
    PyObject *error;
    PyObject *reference_type;
    PyObject *binary_strings;
    PyInterpreterState *interpreter;
    struct pyperl_handle *handles;
} bridge_state;

bridge_state *pyperl_state(void);
void pyperl_clear_handles(bridge_state *state);
PyObject *pyperl_reference_type(PyObject *module);

#endif
