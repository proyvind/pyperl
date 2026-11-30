#ifndef PYPERL_SVRV_COLLECTIONS_H
#define PYPERL_SVRV_COLLECTIONS_H

/* Private to the perl.Reference implementation. */
int svrv_check_owner(PySVRV *self);
void svrv_type_error(const char *message, SV *value);

#define CHECK_OWNED_PY do { if (!svrv_check_owner(self)) return NULL; } while (0)
#define CHECK_OWNED_INT do { if (!svrv_check_owner(self)) return -1; } while (0)

extern PyMethodDef svrv_array_methods[];
extern PyMethodDef svrv_hash_methods[];

/* Collection dispatch checks ownership and selects the current Perl VM
   before passing a referent to these functions. */
int svrv_array_contains(AV *array, PyObject *value);
PyObject *svrv_array_subscript(AV *array, PyObject *key);
int svrv_array_assign(AV *array, PyObject *key, PyObject *value);
int svrv_hash_contains(HV *hash, PyObject *key);
PyObject *svrv_hash_get(HV *hash, PyObject *key, PyObject *fallback);
int svrv_hash_assign(HV *hash, PyObject *key, PyObject *value);

/* Direct slot implementations check ownership themselves. */
PyObject *svrv_array_item(PySVRV *self, Py_ssize_t index);
PyObject *svrv_array_concat(PySVRV *self, PyObject *other);
PyObject *svrv_array_repeat(PySVRV *self, Py_ssize_t count);
PyObject *svrv_hash_iter(PySVRV *self);

#endif
