/* Copyright 2000-2001 ActiveState
 */

#include <XSUB.h>
#include "bridge_state.h"

typedef struct {
    PyObject_HEAD
    SV* rv;               /* owned reference scalar with an immutable referent */
#ifdef USE_ITHREADS
    struct child_reference *child;
#endif
    svtype kind;          /* collection dispatch never changes when a referent is blessed */
#ifdef MULTI_PERL
    /* We want to prevent SV* to leak between interpreters */
    refcounted_perl *owned_by;
#endif
    PyObject *methodname;     /* when set, we are a method object */
    I32  gimme;           /* GIMME_V, aka wantarray */
} PySVRV;

#define PySVRV_Check(v) (Py_TYPE(v) == (PyTypeObject *)pyperl_state()->reference_type)
#define PySVRV_RV(v)     (((PySVRV*)(v))->rv)

PyObject* PySVRV_New(SV* rv);

int pyperl_reference_local(PySVRV *self);
