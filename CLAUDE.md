# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

ViewFS is a Linux FUSE 3 prototype of a view-based filesystem, written in C11
on libfuse3 + libpq + PostgreSQL. `Design.md` is the authoritative description
of the model; read the relevant section before changing behavior.
`RUNNING.md` is the hands-on tutorial for the same model.

## Commands

```sh
make                 # builds ./vfs (CLI) and ./vfs-fuse (daemon) in the repo root
make test            # unit + integration
make unit-test       # C unit tests only
make int-test        # integration suite only (needs built binaries)
make clean
```

Run one unit test (binaries land in `build/tests/`):

```sh
make build/tests/test_props && build/tests/test_props
```

Run one integration test (each script is self-contained via `lib.sh`):

```sh
make && bash tests/integration/test_mount_write.sh
```

`tests/integration/run.sh` writes per-test logs to `tests/integration/.logs/`
and prints the logs of failures.

Building needs `fuse3-devel` and `libpq-devel` (found via `pkg-config`).
Test prerequisites: a reachable local PostgreSQL, `psql`, and `fusermount3`.
The default conninfo is `host=/var/run/postgresql user=postgres dbname=viewfs`;
override with `VIEWFS_TEST_PG`. Each integration test creates its own schema
(`viewfs_test_<pid>_<rand>`) and temp store and drops both on exit, so tests
do not touch a real store. `test_props` (DB-backed unit test) skips if
Postgres is unreachable.

`examples/demo.sh` is an end-to-end demo. `DestroyAll.sh` drops the whole
database and deletes `$VIEWFS_STORE` — it is destructive; do not run it
unasked. All environment variables are documented in `EnvironmentVariables.md`.

## Architecture

Two binaries share one static library:

- `src/libviewfs/` → `build/libviewfs.a`. The only code that knows the SQL
  schema and the on-disk store layout. Public API is
  `include/viewfs/viewfs.h`; `internal.h` is library-private.
- `src/cli/` → `vfs`, a short-lived admin tool. One `cmd_*.c` per subcommand,
  dispatched from `main.c`; shared argument/target helpers in `common.c`.
- `src/fuse/` → `vfs-fuse`, one daemon process per mounted view, spawned by
  `vfs mount`. Nearly all FUSE callbacks are in `ops.c`.

Metadata lives entirely in PostgreSQL (schema `viewfs` by default). The store
directory holds only `config.toml` (conninfo + schema name, written by
`vfs init` and read by everything afterward) and content blobs at
`objects/<aa>/<bb>/<object_id>`: one directory level per two leading hex
chars of the id, `shard_depth` levels (default 2, stored in `config.toml`;
a config without the key is a legacy depth-1 store). Never build a content
path by hand — use `vfs_content_path()` / `vfs_content_path_at_depth()`.
`vfs reshard N` converts a store; `init --reinit` must never change the depth.

### Membership is computed, never stored

This is the central idea and most code follows from it:

- A view is a tree of directories (`view_dirs`). Only directories are rows;
  there is no table placing files in directories.
- Each directory has `(key, value, flow)` pairs (`view_dir_props`). Its
  *effective* set is its own pairs plus ancestor pairs with `flow=true`.
- An object (`objects` + `object_props`, multi-valued) appears in a directory
  iff its properties are a superset of that directory's required set.
- The membership query is a relational division over `object_props`
  (`members.c`, Design.md §3.4). It is the system's hot query.

### The matching rule: filters vs plain folders

Every directory, root included, carries a hidden non-flowing identity pair
`vfs.dir = "<view>:<dir_path>"`, inserted by `insert_dir()` in `view_dirs.c`,
and every file put in a directory gains it (Design.md §3.5).

- A directory with **user pairs of its own** is a filter. Its identity pair
  is not required, so it lists every matching object in the store, including
  objects loaded before the directory existed.
- A directory with **no user pairs of its own** is a plain folder. Its
  identity pair is required, so it lists only files put in it; a copied tree
  nests. Inheriting a flowed pair does not make a directory a filter.

The rule lives in one place, `vfs_dir_effective_result()`. Do not reintroduce
"empty filter matches everything", and do not make filtered directories
require the identity pair: both were tried and rejected.

The value must track the directory. Anything that renames or removes
directories has to keep it in step: `vfs_dir_rename()` rewrites it on the
directories and on the objects holding it; `vfs_dir_remove()` and
`vfs_view_delete()` delete it from objects.

Keys starting with `vfs.` are reserved (`vfs_prop_key_reserved()`). They are
hidden from listings (CLI `prop`, `listxattr`, `getxattr`), rejected from user
set/unset paths (CLI and `setxattr`), and not copied by `object copy`. Any new
entry point that reads or writes properties needs the same guard. The library
functions themselves do not enforce it.

Consequences that shape the FUSE ops:

- `create` gives the new object the parent directory's effective pairs.
- `rename` of a file rewrites its properties: remove the source directory's
  effective pairs, add the destination's, set the new `name`. Content is
  untouched. Directory rename is a prefix rewrite of `view_dirs` plus the
  identity-pair rewrite.
- A file can already appear in the directory it is being moved to (it
  matches both). `op_rename` must not treat that as a file to replace.
- `unlink` deletes the object and its blob, so it disappears from every
  directory and view it was in. `rm -r` on a filtered directory therefore
  deletes every matching object.
- An object's display `name` is an attribute of the object. Two members with
  the same name in one directory are shown as `name~<idprefix>`; lookup tries
  the bare name first, then that form.
- Object properties are exposed through xattrs under `user.viewfs.`.

### Schema

The schema is defined twice: `src/libviewfs/migrations/0001_init.sql` and an
embedded C string copy in `store.c` that is what actually runs. Change both
together. `VIEWFS_SCHEMA_VERSION` is what `vfs status` / `vfs check` compare
against `schema_migrations`.

Timestamps are `BIGINT` nanoseconds since the epoch, not `TIMESTAMPTZ`.

### Connections and threads

A `PGconn` is not thread-safe. The CLI uses the single connection in
`vfs_store`. The daemon keeps one `PGconn` per FUSE worker thread
(`conn_pool.c`, thread-local, opened lazily), plus a dedicated listener
connection. Every connection sets `search_path` to the configured schema at
open; the schema name is validated before being interpolated into SQL.

### Cache invalidation

Any mutation that changes membership must issue `NOTIFY viewfs_change` with
payload `<view>\t<parent_path>` after commit (`libviewfs/notify.c`). The
daemon's listener thread (`fuse/notify.c`) invalidates the kernel cache for
that directory. A property change has no single parent directory, so it
invalidates the whole view. New mutating code paths in either binary must
send the notification, or running mounts will show stale contents.

### Durability and checksums

`op_flush` fsyncs the blob and updates size/mtime/checksum in the DB, so
writes are durable once `close(2)` returns 0; unclosed writes are not. The
SHA-256 is maintained incrementally for pure appends (state saved in
`objects.checksum_state`); a non-append write or truncate nulls the checksum,
and `vfs check --fill-checksums` recomputes it. See Design.md §5.6 before
touching the write path.

### Paths

Every path entering libviewfs goes through `canonicalize.c`, which rejects
relative paths and `..` escapes with an error rather than returning something
approximate. Do not build or compare view paths without it.
