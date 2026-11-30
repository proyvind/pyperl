"""Small thread and temporary-directory helpers usable by the historical TAP suite."""

from contextlib import contextmanager
import os
import shutil
import sys
import tempfile
import threading


# Emulators and instrumented interpreters can take much longer to start workers.
TEST_TIMEOUT = int(os.environ.get("PYPERL_TEST_TIMEOUT", "120"))
if TEST_TIMEOUT < 1:
    raise ValueError("PYPERL_TEST_TIMEOUT must be a positive number of seconds")


class Task:
    def __init__(self, function, args):
        self.error = None
        self.value = None

        def run():
            try:
                self.value = function(*args)
            except BaseException as error:
                self.error = error

        self.thread = threading.Thread(target=run)
        self.thread.start()

    def result(self, timeout=TEST_TIMEOUT):
        self.thread.join(timeout)
        if self.thread.is_alive():
            raise RuntimeError("worker did not finish before the timeout")
        if self.error is not None:
            raise self.error
        return self.value


def start(function, *args):
    return Task(function, args)


@contextmanager
def temporary_directory():
    path = tempfile.mkdtemp()
    try:
        yield path
    finally:
        shutil.rmtree(path)


def tap(line):
    print(line)
    sys.stdout.flush()
