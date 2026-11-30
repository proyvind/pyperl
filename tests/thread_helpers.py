"""Small thread and temporary-directory helpers usable by the historical TAP suite."""

from contextlib import contextmanager
import shutil
import sys
import tempfile
import threading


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

    def result(self, timeout=120):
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
