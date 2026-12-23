# SQLite amalgamation

Version 3.55.0, from <https://sqlite.org/2026/sqlite-amalgamation-3550000.zip>
(SHA3-256 `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214`, as published on
sqlite.org/download.html). Only `sqlite3.c` and `sqlite3.h` are kept. Public domain.

Rechecked 2026-12-11: the zip's SHA3-256 matches the line above and sqlite.org, and both files are
byte-identical to the ones in the zip.

Compile flags are in the Makefile (`SQLITE_FLAGS`). To upgrade, replace both files and update this README.
