/* gport: the Android payload's Python interpreter: python.org's Android build is an embeddable
 * libpython3.x.so without an executable, so this is the whole program (as CPython's own
 * Programs/python.c). run-bionic.sh sets PYTHONHOME to the bundled standard library. */
#include <Python.h>

int main(int argc, char **argv) {
    return Py_BytesMain(argc, argv);
}
