# ISO 8583 - Week 10 Day 4 - Student starter

This is the **complete Day 3 TCP gateway and 57-DE NIBSS parser**, extended with an
**unfinished Day 4 SQLite RAII wrapper**. You must implement the wrapper and use it
to persist financial operations. The TCP gateway remains a transparent proxy;
it must not fabricate responses, apply merchant authorization rules, or change
forwarded data. See `../worksheet/DAY04_START_HERE.md` and the PDF worksheet
in that same directory.

## What's provided

- Fully working `gateway`, `session`, `logger`, `iso8583_parser` modules
- `include/database.hpp`, `src/database.cpp` with method bodies marked TODO
- `schema.sql` plus `tools/init_database.py` to provision a test database
- Public TCP and persistence acceptance suites
- Worksheet with general SQL questions and an SQLite C API quick reference

## Start

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build -j2
ctest --test-dir build --output-on-failure
python3 tools/init_database.py --db /tmp/day04.sqlite --reset
ISO8583_DB_PATH=/tmp/day04.sqlite ./build/gateway 127.0.0.1:8500 127.0.0.1:8501
```

Run the existing gateway regression:

```sh
python3 tests/test_gateway_integration.py --gateway ./build/gateway
```

Run the **Day 4** acceptance suite once you have implemented persistence:

```sh
python3 tests/public/test_persistence.py --gateway ./build/gateway
```

**Expected starter condition:** build and Day 3 tests pass; the Day 4 tests **fail**
until the SQLite wrapper and gateway persistence integration are implemented.

## Operating constraints

Each worker must use a separate SQLite connection to the same database file
selected via `ISO8583_DB_PATH`. Keep binding placeholders named (`:stan`, `:rrn`,
`:day`); positional bind arguments must use per-statement constants, not magic
numeric literals. Use the schema and correlation contract specified in the PDF.

All testing uses synthetic data. Never persist raw ISO messages or full PAN,
Track 2, PIN blocks or DE55 contents.


##  Questions 
1.  SQL injections happens when untrusted input is glued directly into a SQL string and treated as SQL commands instead of plain data.
The SQL statement is the query structure itself like SELECT or UPDATE while bound parameters are the actual values attached through parameter binding APIs
Parameterized queries protect against SQL injection because the database prepares the SQL structure first and treats bound values strictly as data never as executable SQL syntax.

2. A primary key uniquely identifies each row in a table so no two records share the same main identity. In a transaction system could be the transactionId A foreign key links a column in one table to a primary key in another table to keep data consistent across tables, for example a table could use transactionId foreign key pointing to transactionsId so every related record belongs to a real transaction

3. Atomicity means a database transaction is an all-or-nothing unit of work: either every step succeeds together, or none of the changes stay.
COMMIT saves all changes from the transaction permanently once every step finishes without errors. If a later update fails, ROLLBACK cancels and undoes the earlier changes so the database goes back to a clean state

4. A lost update happens when two clients read the same row at around the same time, make changes, and write back causing the second write to overwrite the first client's change. The ways to prevent it are an atomic update with a condition and checking how many rows changed, other way is locking son only one writer can work on the row at a time 

5. When a table has millions of rows, an index keeps sorted references to matching rows so the database can jump straight to the right range instead of scanning every single row in the table. One cost of maintaining indexes is extra write overhead and disk space: every INSERT, UPDATE, or DELETE on the table also has to update the index, which adds extra work during heavy write traffic.
