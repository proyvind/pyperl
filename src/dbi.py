# Copyright 2000-2001 ActiveState

"""Python DBI - Interface to Perl's DBI from Python.

A connection to the database is created and returned by the connect()
function.  Example:

  dbh = dbi.connect("DBI:mysql:database=test", "username", "password"
                     RaiseError = 1,
                     PrintError = 0,
                     AutoCommit = 1,
                    )

  sth = dbh.prepare("select * from foo")
  rows = sth.execute()
  while 1:
      row = sth.fetchrow_tuple()
      if not row:
          break
      print row

The object returned by connect() is actually the Perl DBI datahandle
object.  This means that the interface provided with be exactly like
that of the Perl DBI.  Extended documentation on DBI available from
the 'perldoc DBI' command.

The dbi2 module provide an interface to Perl DBI that conforms to
Python's own DB API.
"""

import perl

def connect(data_source, username, password="", **attributes):
    """Connect using a Perl DBI data source name and optional attributes."""
    perl.require("DBI")
    return perl.callm("connect", "DBI", data_source, username, password,
                      dict2hash(attributes))


def available_drivers():
    perl.require("DBI")
    return perl.callm_tuple("available_drivers", "DBI")


def data_sources(driver):
    perl.require("DBI")
    return perl.callm_tuple("data_sources", "DBI", driver)


def trace(level, filename=None):
    perl.require("DBI")
    return perl.callm("trace", "DBI", level, filename)


def dict2hash(mapping):
    result = perl.get_ref("%")
    result.update(mapping)
    return result
