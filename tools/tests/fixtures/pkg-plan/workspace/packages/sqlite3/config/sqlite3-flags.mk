# config/sqlite3/sqlite3-flags.mk — shared OS01 compile-time configuration for
# SQLite3 (libsqlite3.a staged in sysroot + /bin/sqlite3 static-PIE CLI).
#
# Notes:
#   - SQLITE_OS_UNIX=1 uses OS01's POSIX unix VFS including advisory byte-range
#     locking (fcntl F_GETLK/F_SETLK/F_SETLKW).
#   - SQLITE_MAX_MMAP_SIZE=0 disables file mmap I/O (not needed for unix VFS).
#   - SQLITE_OMIT_LOAD_EXTENSION=1 matches OS01's static-PIE build (no dlopen).
#   - SQLITE_TEMP_STORE=2 keeps temp databases in memory by default.
#   - HAVE_UTIME is intentionally NOT defined (SQLite checks #ifdef HAVE_UTIME).
#   - FTS5 is omitted because OS01's libm subset does not yet provide log().

SQLITE3_PUBLIC_HEADERS := sqlite3.h sqlite3ext.h

SQLITE3_FEATURE_DEFS := \
	-DNDEBUG \
	-DSQLITE_OS_UNIX=1 \
	-DSQLITE_THREADSAFE=1 \
	-DSQLITE_OMIT_LOAD_EXTENSION=1 \
	-DSQLITE_DEFAULT_MEMSTATUS=0 \
	-DSQLITE_MAX_MMAP_SIZE=0 \
	-DSQLITE_TEMP_STORE=2 \
	-DSQLITE_ENABLE_JSON1 \
	-DSQLITE_ENABLE_RTREE \
	-DHAVE_USLEEP=0 \
	-DHAVE_FDATASYNC=0 \
	-DHAVE_POSIX_FALLOCATE=0 \
	-DHAVE_MALLOC_USABLE_SIZE=0 \
	-DHAVE_LOCALTIME_R=1 \
	-DHAVE_GMTIME_R=1
