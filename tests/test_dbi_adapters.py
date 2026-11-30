import unittest
from tests.compat import Case, SkipTest

import dbi
import dbi2
import perl

SQLITE = "dbi:SQLite:dbname=:memory:"


class TestDBIAdapters(Case):
    def setUp(self):
        for module in ("DBI", "DBD::SQLite"):
            try:
                perl.require(module)
            except perl.PerlError as error:
                file = module.replace("::", "/") + ".pm"
                if "Can't locate %s " % file in str(error):
                    raise SkipTest("optional Perl module %s is missing" % module) from error
                raise

    def test_raw_dbi(self):
        self.assertIn("SQLite", dbi.available_drivers())
        handle = dbi.connect(SQLITE, "", RaiseError=True, PrintError=False)
        self.addCleanup(handle.disconnect)
        handle.do("CREATE TABLE sample (id INTEGER, value TEXT)")
        handle.do("INSERT INTO sample VALUES (1, 'first')")
        statement = handle.prepare("SELECT id, value FROM sample")
        statement.execute()
        self.assertEqual(statement.fetchrow_tuple(), (1, "first"))
        self.assertEqual(statement.fetchrow_tuple(), ())
        statement.finish()

    def test_dbapi_parameters_metadata_and_transactions(self):
        connection = dbi2.connect(SQLITE)
        self.addCleanup(connection.close)
        cursor = connection.cursor()
        self.addCleanup(cursor.close)
        cursor.execute("CREATE TABLE sample (id INTEGER, value TEXT)")
        self.assertIsNone(cursor.description)
        connection.commit()

        cursor.executemany("INSERT INTO sample VALUES (?, ?)", [(1, "first"), (2, None)])
        self.assertEqual(cursor.rowcount, 2)
        connection.commit()
        cursor.execute("INSERT INTO sample VALUES (?, ?)", 3, "rolled back")
        connection.rollback()

        cursor.execute("SELECT id, value FROM sample WHERE id >= ? ORDER BY id", (1,))
        self.assertEqual([(column[0], column[1]) for column in cursor.description],
                         [("id", "INTEGER"), ("value", "VARCHAR")])
        self.assertEqual(cursor.fetchmany(0), [])
        self.assertEqual(cursor.fetchone(), [1, "first"])
        self.assertEqual(cursor.fetchall(), [[2, None]])
        self.assertIsNone(cursor.fetchone())

        with self.assertRaises(dbi2.DatabaseError):
            cursor.execute("SELECT invalid_sql")
        cursor.close()
        with self.assertRaises(dbi2.InterfaceError):
            cursor.execute("SELECT 1")


if __name__ == "__main__":
    unittest.main()
