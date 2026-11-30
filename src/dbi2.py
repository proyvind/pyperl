# Provide an interface to DBI that conforms to the Python DB API spec
# http://www.python.org/topics/database/DatabaseAPI-2.0.html
#
# Todo:
#   - get exceptions right
#   - improve efficiency
#   - give access extra DBI methods and Driver specific methods
#   - how to deal with datefields?
#
# Copyright 2001 ActiveState

"""Expose Perl's DBI though the Python DB API v2 interface.

This module exposes Perl DBI through a Python DB-API style interface:

    http://www.python.org/topics/database/DatabaseAPI-2.0.html

This module should probably not be regarded as thread safe since there
might be Perl DBI drivers that are not.  The DBI paramstyle is
'qmark'.

Example:

    import dbi2

    d = dbi2.connect("DBI:mysql:database=test", "root", "")

    c = d.cursor()

    c.execute("select * from foo")
    print("Rowcount =", c.rowcount)

    print(c.description)
    while 1:
        row = c.fetchone()
        if not row:
           break
        print(row)

    c.close()

The 'dbi' module provide an interface to the raw Perl DBI.
"""

apilevel = "2.0"  # target, but not really there yet
threadsafety = 0
paramstyle="qmark"

import perl


def connect(dsn, user=None, password=None):
    """Connect to a Perl DBI data source."""
    return connection(dsn, user, password)


class connection:
    def __init__(self, dsn, user=None, password=None):
        self.dbh = None
        perl.require("DBI")

        config = perl.get_ref("%")
        config.update({"RaiseError": 0, "PrintError": 0, "AutoCommit": 1})
        handle = perl.callm("connect", "DBI", dsn, user, password, config)
        if handle is None:
            raise OperationalError(perl.eval("$DBI::errstr"))

        handle["RaiseError"] = 1
        try:
            handle["AutoCommit"] = 0
        except perl.PerlError:
            pass
        self.autocommit = bool(handle["AutoCommit"])
        self.dbh = handle

    def _handle(self):
        if self.dbh is None:
            raise InterfaceError("connection is closed")
        return self.dbh

    def commit(self):
        self._handle().commit()

    def rollback(self):
        self._handle().rollback()

    def cursor(self):
        return cursor(self._handle())

    def close(self):
        handle = self.dbh
        if handle is None:
            return
        self.dbh = None
        try:
            if not self.autocommit:
                handle.rollback()
        finally:
            handle.disconnect()

    def __del__(self):
        try:
            self.close()
        except Exception:
            # Explicit close() reports errors to its caller.
            pass


class cursor:
    def __init__(self, dbh):
        self.dbh = dbh
        # DBD::SQLite may call sqlite3_table_column_metadata with a null
        # table name for expressions. SQLite leaves that behavior undefined.
        self._supports_nullability = dbh["Driver"]["Name"] not in ("SQLite", b"SQLite")
        self.sth = None
        self.arraysize = 1
        self.description = None
        self.types = ()
        self._batch_rows = None
        self._fetchrow = None

    def _prepare(self, operation):
        if self.dbh is None:
            raise InterfaceError("cursor is closed")
        if self.sth is not None:
            self.sth.finish()
        self.sth = None
        self._fetchrow = None
        self.description = None
        self._batch_rows = None
        self.types = ()
        self.sth = self.dbh.prepare(operation)

    def execute(self, operation, *parameters):
        if len(parameters) == 1 and isinstance(parameters[0], (tuple, list)):
            parameters = parameters[0]
        try:
            self._prepare(operation)
            self.sth.execute(*parameters)
            self._read_description()
        except perl.PerlError as error:
            raise DatabaseError(str(error)) from error

    def executemany(self, operation, parameters):
        try:
            self._prepare(operation)
            total = 0
            for row in parameters:
                self.sth.execute(*row)
                count = int(self.sth.rows())
                total = -1 if total < 0 or count < 0 else total + count
            self._batch_rows = total
            self._read_description()
        except perl.PerlError as error:
            raise DatabaseError(str(error)) from error

    @property
    def rowcount(self):
        if self._batch_rows is not None:
            return self._batch_rows
        return -1 if self.sth is None else int(self.sth.rows())

    def _read_description(self):
        names = tuple(self.sth["NAME"] or ())
        if not names:
            return
        types = tuple(self.sth["TYPE"] or ())

        def optional_metadata(attribute):
            # Some drivers raise on metadata for expressions without a source column.
            try:
                values = self.sth[attribute]
            except perl.PerlError:
                return ()
            return tuple(values or ())

        precisions = optional_metadata("PRECISION")
        scales = optional_metadata("SCALE")
        nullable = optional_metadata("NULLABLE") if self._supports_nullability else ()
        null_flags = {0: False, "0": False, "": False, 1: True, "1": True}

        def at(values, index):
            return values[index] if index < len(values) else None

        self.types = tuple(_column_type(at(types, i)) for i in range(len(names)))
        self.description = [
            (name, self.types[i][0], None, None,
             at(precisions, i), at(scales, i), null_flags.get(at(nullable, i)))
            for i, name in enumerate(names)
        ]
        self._fetchrow = self.sth.fetchrow_tuple

    def fetchone(self):
        if self._fetchrow is None:
            if self.dbh is None:
                raise InterfaceError("cursor is closed")
            if self.sth is None:
                raise ProgrammingError("no statement has been executed")
            raise ProgrammingError("the statement has no result set")
        row = self._fetchrow()
        if not row:
            return None
        return [
            converter(value) if value is not None else None
            for (_, converter), value in zip(self.types, row)
        ]

    def fetchmany(self, size=None):
        remaining = self.arraysize if size is None else size
        result = []
        for _ in range(remaining):
            row = self.fetchone()
            if row is None:
                break
            result.append(row)
        return result

    def fetchall(self):
        return list(iter(self.fetchone, None))

    def setinputsizes(self, sizes):
        pass

    def setoutputsize(self, size, column=None):
        pass

    def close(self):
        statement = self.sth
        self._fetchrow = None
        self.sth = None
        self.dbh = None
        if statement is not None:
            statement.finish()


# Type constructors
def Date(year, month, day):
    return "%04d-%02d-%02d" % (year, month, day)

def Time(hour, min, sec):
    return "%2d:%02d:%02d" % (hour, min, sec)

def Timestamp(year, month, day, hour, min, sec):
    return Date(year, month, day) + " " + Time(hour, min, sec)

import time

def DateFromTicks(ticks):
    return Date(*time.localtime(ticks)[:3])

def TimeFromTicks(ticks):
    return Time(*time.localtime(ticks)[3:6])

def TimestampFromTicks(ticks):
    return Timestamp(*time.localtime(ticks)[:6])

Binary = str

def toNum(s):
    return float(s)

TYPES = {
      1: ("CHAR", str),
      2: ("NUMERIC", toNum),
      3: ("DECIMAL", toNum),
      4: ("INTEGER", int),
      5: ("SMALLINT", int),
      6: ("FLOAT", float),
      7: ("REAL", float),
      8: ("DOUBLE", float),
      9: ("DATE", str),
     10: ("TIME", str),
     11: ("TIMESTAMP", str),
     12: ("VARCHAR", str),
     -1: ("LONGVARCHAR", str),
     -2: ("BINARY", str),
     -3: ("VARBINARY", str),
     -4: ("LONGVARBINARY", str),
     -5: ("BIGINT", int),
     -6: ("TINYINT", int),
     -7: ("BIT", int),
     -8: ("WCHAR", str),
     -9: ("WVARCHAR", str),
    -10: ("WLONGVARCHAR", str),
}

def _identity(value):
    return value


_NAMED_TYPES = {name: (name, converter) for name, converter in TYPES.values()}
_NAMED_TYPES.update({
    "INT": ("INTEGER", int),
    "TEXT": ("VARCHAR", str),
    "DOUBLE PRECISION": ("DOUBLE", float),
    "BLOB": ("BINARY", _identity),
})


def _column_type(code):
    if isinstance(code, str):
        name = code.partition("(")[0].strip().upper()
        return _NAMED_TYPES.get(name, (code, _identity))
    return TYPES.get(code, (code, _identity))


class TYPE:
    def __init__(self, *values):
        self.values = values

    def __eq__(self, other):
        if isinstance(other, TYPE):
            return self.values == other.values
        return other in self.values


STRING   = TYPE("CHAR", "VARCHAR", "LONGVARCHAR")
BINARY   = TYPE("BINARY", "VARBINARY", "LONGVARBINARY")
NUMBER   = TYPE("NUMERIC", "DECIMAL", "INTEGER", "SMALLINT",
                "FLOAT", "REAL", "DOUBLE",
                "BIGINT", "TINYINT", "BIT")
DATETIME = TYPE("DATE", "TIME", "TIMESTAMP")
ROWID    = TYPE()

## /* Standard SQL datatypes (ANSI/ODBC type numbering)            */
## #define SQL_ALL_TYPES           0
## #define SQL_CHAR                1
## #define SQL_NUMERIC             2
## #define SQL_DECIMAL             3
## #define SQL_INTEGER             4
## #define SQL_SMALLINT            5
## #define SQL_FLOAT               6
## #define SQL_REAL                7
## #define SQL_DOUBLE              8
## #define SQL_DATE                9       /* SQL_DATETIME in CLI! */
## #define SQL_TIME                10
## #define SQL_TIMESTAMP           11
## #define SQL_VARCHAR             12

## /* Other SQL datatypes (ODBC type numbering)                    */
## #define SQL_LONGVARCHAR         (-1)
## #define SQL_BINARY              (-2)
## #define SQL_VARBINARY           (-3)
## #define SQL_LONGVARBINARY       (-4)
## #define SQL_BIGINT              (-5)    /* too big for IV       */
## #define SQL_TINYINT             (-6)

## /* Support for Unicode and SQL92 */
## #define SQL_BIT                 (-7)
## #define SQL_WCHAR               (-8)
## #define SQL_WVARCHAR            (-9)
## #define SQL_WLONGVARCHAR        (-10)


# Exceptions
class Error(Exception):
    pass

class Warning(Exception):
    pass

class InterfaceError(Error):
    pass

class DatabaseError(Error):
    pass

class InternalError(DatabaseError):
    pass

class OperationalError(DatabaseError):
    pass

class ProgrammingError(DatabaseError):
    pass

class IntegrityError(DatabaseError):
    pass

class DataError(DatabaseError):
    pass

class NotSupportedError(DatabaseError):
    pass
