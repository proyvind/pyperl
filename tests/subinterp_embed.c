/* CPython 3.0 and 3.1 expose subinterpreters through the C API. */
#include <Python.h>

int
main(void)
{
    Py_Initialize();
    PyEval_InitThreads();
    PyThreadState *parent = PyThreadState_Get();
    int failed = PyRun_SimpleString("import perl; perl.eval('$main::embedded_total = 21')");
    PyThreadState *child = Py_NewInterpreter();
    if (!child)
        return 1;
    if (PyRun_SimpleString("import perl; assert perl.eval('$main::embedded_total *= 2') == 42"))
        failed = 1;
    Py_EndInterpreter(child);
    PyThreadState_Swap(parent);
    if (PyRun_SimpleString("assert perl.eval('$main::embedded_total') == 42"))
        failed = 1;
    Py_Finalize();
    return failed != 0;
}
