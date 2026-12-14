# A guided tour of ViewFS

This document walks you through ViewFS by example. Each section is
short, has commands you can paste, and shows the output you should
expect. By the end you'll have created a backing store, mounted a
view, copied a tree into it, built directories that stamp properties
onto their files, shared one file between two views, queried metadata, and used the
diagnostic tools.

Before you start, make sure you've followed `INSTALL.md` so you have:

- `vfs` and `vfs-fuse` on your `$PATH` (or in the current directory),
- a running PostgreSQL that you can connect to with a role that has
  `CREATEDB` (`vfs init` creates the `viewfs` database if it is missing),
- `VIEWFS_STORE` set to a path you don't mind clearing.

For this tutorial I'll use:

```sh
export VIEWFS_STORE=$HOME/tutorial-vfs
export VIEWFS_PG_USER=postgres
```

`vfs init` builds its libpq conninfo from `VIEWFS_PG_USER` (optional)
and `VIEWFS_PG_DATABASE` (defaults to `viewfs` if unset). The host
falls back to libpq's local Unix socket. If you need a different host,
port, password, or other libpq option, pass `--pg CONNINFO` instead.

Object IDs are random, so the IDs in the sample output will differ
from yours.

---

## 1. What's the mental model?

In ViewFS:

- **Objects** are file-shaped things with a stable 32-hex-character ID
  and a display **name**. Their content lives on disk; their metadata
  lives in PostgreSQL.
- Every object has a set of **properties** — `key=value` pairs. A key
  may hold several values.
- **Views** are named directory trees. Only the *directories* are
  stored; there is no table saying which file is in which directory.
- Every directory has a **filter**, which is also a set of `key=value`
  pairs. A file appears in a directory exactly when the file's
  properties include every pair in that directory's filter.
- Every directory's filter contains one hidden pair that is unique to
  it, its **identity pair**. A file gains that pair when it is created
  in, imported into or moved into the directory.

In practice this means:

- A file is listed in the directory it was put in, and nowhere else. A
  tree copied into a mount looks like the tree you copied.
- A file created in a directory is also given the directory's other
  filter pairs, so directories stamp properties onto their files.
- One object can be put in several directories, in several views. There
  are no copies; an edit through one is seen through all.
- A file that loses one of a directory's filter pairs stops being
  listed there. The object still exists.

The everyday workflow is: create a view, mount it, and use ordinary
tools (`cp`, `mkdir`, `mv`, redirection, …). Add filters to
directories when you want their files to carry properties you can
query and share by.

---

## 2. Initialize a backing store

```sh
vfs init "$VIEWFS_STORE"
```

Expected output:

```
Initialized ViewFS store at /home/you/tutorial-vfs
```

What just happened:

- A directory tree was created at `$VIEWFS_STORE` with `config.toml`,
  `objects/`, `tmp/`, `daemons/`, and `logs/`.
- The `viewfs` database was created if it did not exist, a PostgreSQL
  schema named `viewfs` was created in it, and the v1 schema migration
  was applied.
- The conninfo and schema name were written to `config.toml`. Every
  later command reads them from there.

Confirm everything looks healthy:

```sh
vfs status
```

```
ViewFS store: /home/you/tutorial-vfs
  schema:           viewfs
  schema_version:   1 (binary expects 1)
  conninfo:         user='postgres' dbname='viewfs'
  views:            0
  objects:          0 (propertyless: 0)
  directories:      0
  object_props:     0
  content storage:  0 file(s), 0 B (0 bytes)
```

---

## 3. Create a view

```sh
vfs view create programming 'source code'
vfs view list
```

```
Created view 'programming'
programming              source code
```

The view has one directory so far: its root, `/`.

---

## 4. Mount the view

```sh
mkdir -p ~/mnt/programming
vfs mount programming ~/mnt/programming
```

`vfs mount` spawns the `vfs-fuse` daemon, which backgrounds itself and
starts serving. Pass `--foreground` to keep it attached to your
terminal, `--verbose` for per-callback tracing (§17), or `--ro` for a
read-only mount.

`vfs mount` with no arguments lists what is mounted:

```sh
vfs mount
```

```
VIEW                 MODE   MOUNTPOINT
programming          rw     /home/you/mnt/programming
```

---

## 5. Populate the view by copying files in

The mounted view is a normal directory as far as your shell is
concerned:

```sh
echo '# README' > ~/mnt/programming/README.md

mkdir ~/mnt/programming/src
echo 'int main(void){return 0;}' > ~/mnt/programming/src/hello.c
```

To bulk-load a whole tree, `cp -r` works as you'd expect:

```sh
mkdir -p /tmp/sample-tree/utils
echo 'pi=3.14' > /tmp/sample-tree/utils/math.h
echo 'hi'      > /tmp/sample-tree/notes.txt

cp -r /tmp/sample-tree ~/mnt/programming/
ls -R ~/mnt/programming
```

```
/home/you/mnt/programming:
README.md  sample-tree  src

/home/you/mnt/programming/sample-tree:
notes.txt  utils

/home/you/mnt/programming/sample-tree/utils:
math.h

/home/you/mnt/programming/src:
hello.c
```

Each new file became one **object** on disk (under
`$VIEWFS_STORE/objects/<aa>/<id>`) carrying the identity pair of the
directory it was created in. Each `mkdir` added a directory to the
view.

---

## 6. Browse and inspect

```sh
vfs object list
vfs view show programming
vfs dir ls programming /src
```

```
2abd464eaf1d26f4b85e4ba2168c59ec  file     notes.txt                         3  mode=0644
731db43a9290bbce729aaac85b28e6cd  file     README.md                         9  mode=0644
a348696e7bbcbf99c5b09c18de114a90  file     math.h                            8  mode=0644
f0f597f5420dd27ef497ceec6a782e14  file     hello.c                          26  mode=0644
view 'programming':
/
  sample-tree/
    utils/
  src/
programming:/src
  hello.c                          f0f597f5420dd27ef497ceec6a782e14          26
```

`view show` prints only the directory tree, because that is all a view
stores. `dir ls` computes a directory's contents without needing a
mount.

You refer to objects by ID or by any unambiguous *prefix* (for example
the first 8 hex characters). To get the ID of a file from its path:

```sh
HELLO=$(vfs object id programming /src/hello.c)
vfs prop list "$HELLO"
```

```
properties of f0f597f5420dd27ef497ceec6a782e14:
```

The list is empty. The identity pair is there, but keys beginning with
`vfs.` belong to the system: they are never shown, and you cannot set
or unset them.

---

## 7. Working from inside a mount

Inside a mounted view you rarely need `VIEW:DIR` or object IDs. `prop`
and `dir` take their target from where you are standing:

- omit the target and it means the current directory;
- a file is named by its name or path;
- several targets may be given at once, like `chmod`.

```sh
cd ~/mnt/programming/src
vfs prop list                # this directory's filter
vfs prop list hello.c        # that file's properties
vfs dir ls                   # this directory's computed contents
cd
```

`prop` decides whether a target is a file or a directory from what it
names. Targets come last, so a property is always written as one
`KEY=VALUE` token. From outside a mount, a directory target is written
`VIEW:DIR`.

---

## 8. Directory filters and flow

Give a directory filter pairs and every file put there gains them. By
default a pair applies only to that directory. Mark it `--flow` and it
also applies to every directory below.

```sh
vfs dir mkdir programming /projects/compiler/tests
vfs prop set project=compiler programming:/projects/compiler --flow
vfs prop set kind=test programming:/projects/compiler/tests
vfs prop list programming:/projects/compiler/tests --effective
```

```
Created programming:/projects/compiler/tests
programming:/projects/compiler  project=compiler (flow)
programming:/projects/compiler/tests  kind=test
programming:/projects/compiler/tests effective filter:
  kind                 test                       [from /projects/compiler/tests]
  project              compiler             flow  [from /projects/compiler]
```

A directory's **effective** filter is its own pairs plus every ancestor
pair marked flow. `prop list` without `--effective` shows own pairs
only. (`dir mkdir` created the missing parents; `mkdir` in the mount
works just as well.)

Create one file at each level:

```sh
echo 'parser'     > ~/mnt/programming/projects/compiler/parse.c
echo 'assert(1);' > ~/mnt/programming/projects/compiler/tests/t1.c
ls ~/mnt/programming/projects/compiler ~/mnt/programming/projects/compiler/tests

T1=$(vfs object id programming /projects/compiler/tests/t1.c)
vfs prop list "$T1"
```

```
/home/you/mnt/programming/projects/compiler:
parse.c  tests

/home/you/mnt/programming/projects/compiler/tests:
t1.c

properties of ac5900e364f3b18c41e21ba95e71bf61:
  kind                     test
  project                  compiler
```

`t1.c` was stamped with `kind=test` and the flowed `project=compiler`.
It is listed in `tests` only, not in the parent.

A filter is also a condition. Take a required pair away from a file
and the directory stops listing it; put it back and it returns:

```sh
vfs prop unset kind=test "$T1"
ls ~/mnt/programming/projects/compiler/tests      # empty
vfs prop set kind=test "$T1"
ls ~/mnt/programming/projects/compiler/tests      # t1.c
```

For the same reason, **set a directory's filter before you fill it**.
Adding a pair to a directory that already has files hides the ones
that lack it, until you give them the pair by ID (`vfs prop set
KEY=VALUE <id>`; `vfs object list` shows the IDs).

---

## 9. Sharing one file across views

One object can be put in more than one directory, in more than one
view. Create a second view:

```sh
vfs view create writing 'docs and notes'
vfs dir mkdir writing /by-author/blake
vfs prop set author=blake writing:/by-author/blake

mkdir -p ~/mnt/writing
vfs mount writing ~/mnt/writing
```

`vfs object import` reads a host file into the store, and
`--into VIEW:DIR` puts it in a directory. Repeat `--into` to put the
same object in several:

```sh
echo '# Project Notes' > /tmp/notes.md

vfs object import /tmp/notes.md \
    --into programming:/src \
    --into writing:/by-author/blake
```

```
  -> programming:/src (gained dir properties)
  -> writing:/by-author/blake (gained dir properties)
a8d48fa75a9bc7360f58542f5aa05326  imported from /tmp/notes.md as 'notes.md'
```

The object gained `author=blake` from the second directory, and it is
listed in both. Edit it through one mount and read it through the
other:

```sh
echo 'EDITED THROUGH PROGRAMMING' > ~/mnt/programming/src/notes.md
cat ~/mnt/writing/by-author/blake/notes.md
```

```
EDITED THROUGH PROGRAMMING
```

Views are separate trees. The root of `writing` does not show the
files in the root of `programming`, and directories with the same path
in two views are different directories.

Other options on import: `--name NAME` sets a display name other than
the file's basename. Without `--into` the object is in no directory;
you can still find it by ID, with `vfs find`, or with
`vfs object list --orphaned`.

---

## 10. Moving and renaming

`mv` of a file inside a mount keeps the same object. It removes the
source directory's effective pairs, adds the destination's, and sets
the new name. Other properties are kept.

```sh
NOTES=$(vfs object id programming /src/notes.md)
mv ~/mnt/programming/src/notes.md ~/mnt/programming/projects/compiler/notes.md
vfs prop list "$NOTES"
ls ~/mnt/writing/by-author/blake
```

```
properties of a8d48fa75a9bc7360f58542f5aa05326:
  author                   blake
  project                  compiler
notes.md
```

The file left `/src`, gained `project=compiler`, and is still in the
`writing` view: only the source directory's hold on it was swapped. A
name belongs to the object, so renaming a shared file renames it
everywhere.

`mv` of a directory carries its files and subdirectories with it:

```sh
mv ~/mnt/programming/sample-tree ~/mnt/programming/samples
ls -R ~/mnt/programming/samples
```

```
/home/you/mnt/programming/samples:
notes.txt  utils

/home/you/mnt/programming/samples/utils:
math.h
```

A move between two different mounts is not a rename; the shell falls
back to copy-and-delete, which creates a new object.

---

## 11. Copying, and files with the same name

There are two kinds of copy:

- `cp` through a mount creates a **new object** that has only the
  destination directory's effective pairs.
- `vfs object copy ID VIEW:DIR` creates a new object that keeps the
  source's properties and also gains the destination directory's. The
  copy is placed in the destination only.

```sh
vfs object copy "$HELLO" programming:/src
ls ~/mnt/programming/src
```

```
87dff8addce7c7248bd286b3edc7e36e  copied from f0f597f5420dd27ef497ceec6a782e14 into programming:/src
hello.c~87df  hello.c~f0f5
```

Copying into the directory the original is in leaves two objects named
`hello.c` there. When two objects in one directory share a name, each
is listed as `name~<id-prefix>` and can be opened by that name. Give
one a different name and both are shown plainly again:

```sh
vfs object name 87df hello-copy.c
ls ~/mnt/programming/src
```

```
87dff8addce7c7248bd286b3edc7e36e renamed to 'hello-copy.c'
hello.c  hello-copy.c
```

`vfs object name ID` with no new name prints the current one.

---

## 12. Removing things

**`rm` deletes the object.** Its content is removed and it disappears
from every directory and view it was in. To take a file out of one
directory while keeping it elsewhere, `mv` it, or unset one of that
directory's filter pairs on it (§8).

`rmdir` refuses a directory that has subdirectories or lists any file:

```sh
rmdir ~/mnt/programming/src
```

```
rmdir: failed to remove '/home/you/mnt/programming/src': Directory not empty
```

---

## 13. Properties, find and xattrs

Properties are multi-valued. A "tag" is simply a property whose key is
`tag`.

```sh
vfs prop set   author=jane "$NOTES"     # a second value for the same key
vfs prop list  "$NOTES"
vfs prop unset author=jane "$NOTES"     # drop just that value
vfs prop unset project "$T1"            # a bare KEY drops every value
vfs prop set   project=compiler "$T1"
```

`find` queries the whole store, whatever directory the objects are in.
Several `--prop` flags are ANDed, and a bare `KEY` matches any value:

```sh
vfs find --prop project=compiler
vfs find --prop author
```

```
a8d48fa75a9bc7360f58542f5aa05326  file     notes.md                         27
29bb974d6e7a679fb53549e736601403  file     parse.c                           7
ac5900e364f3b18c41e21ba95e71bf61  file     t1.c                             11
a8d48fa75a9bc7360f58542f5aa05326  file     notes.md                         27
```

The same properties are visible as extended attributes under
`user.viewfs.<key>`:

```sh
setfattr -n user.viewfs.reviewed -v yes ~/mnt/programming/projects/compiler/parse.c
getfattr -d ~/mnt/programming/projects/compiler/parse.c
setfattr -x user.viewfs.reviewed ~/mnt/programming/projects/compiler/parse.c
```

```
# file: home/you/mnt/programming/projects/compiler/parse.c
user.viewfs.project="compiler"
user.viewfs.reviewed="yes"
```

Through xattrs a key is single-valued: `setfattr` replaces every value
of the key. Use `vfs prop set` to add a second value. Only the
`user.viewfs.` prefix is honored; other xattr names return `ENOTSUP`,
and the reserved `vfs.` keys are hidden and cannot be set.

Because a directory's filter is a condition, changing a property with
`setfattr` can de-list a file exactly as `vfs prop unset` does.

---

## 14. Symbolic links

```sh
ln -s parse.c ~/mnt/programming/projects/compiler/parse-link
ls -l ~/mnt/programming/projects/compiler/parse-link
readlink ~/mnt/programming/projects/compiler/parse-link
```

```
lrwxrwxrwx 1 you you 7 ... parse-link -> parse.c
parse.c
```

A symlink is an object of kind `symlink`, and like a file it is given
the properties of the directory it is created in. The target is stored
as an opaque string. **The kernel resolves the link in your filesystem
namespace, so an absolute target like `/etc/passwd` escapes the view**
— this is the same as any other FUSE filesystem. If hard isolation
matters, run ViewFS inside a mount namespace or container.

---

## 15. Checking for inconsistencies

```sh
vfs check
```

```
[1/3] DB integrity:
  objects with no properties:         0
  directories with a missing parent:  0
  directories with bad name/parent:   0
  object_props with no object:        0
[2/3] Content <-> object cross-check:
  objects with missing content file:  0
  objects with size mismatch:         0
  content files with no object row:   0
[3/3] Schema version:
  DB schema version:   1
  Binary expects:      1
  OK
[4/4] Checksum coverage:
  file objects:                       8
  with checksum:                      8
  without checksum:                   0

Store is consistent.
```

"Objects with no properties" is informational, not an error: such an
object is in no directory. Everything else (missing
content files, size mismatches, content files with no DB row, broken
directory rows) means something has gone wrong, usually because someone
touched the backing store or the database directly.

To simulate a problem, plant a stray file under `objects/`:

```sh
mkdir -p $VIEWFS_STORE/objects/00
echo junk > $VIEWFS_STORE/objects/00/00000000000000000000000000000001
vfs check
```

```
...
  content files with no object row:   1
...
Found 1 issue class(es). See above.
```

`--fix` removes only that kind of unambiguous garbage:

```sh
vfs check --fix
```

```
    FIXED: removed orphan file /home/you/tutorial-vfs/objects/00/00000000000000000000000000000001
```

It never deletes objects or changes properties. `vfs check --verbose`
lists every offending row or file.

### Checksum maintenance

Every file object has a SHA-256 in the `checksum` column. The daemon
tries to keep it correct without re-hashing the whole file on every
close:

- **Pure-append writes update the hash incrementally.** When you open
  a file for write and only ever write at the current end of file,
  the daemon advances a live SHA-256 stream and persists the new
  digest (plus a 112-byte resumable state) when you `close(2)`. The
  next open re-loads that state from the DB, so a
  `for i in …; do echo $i >> log; done` loop maintains the hash at
  O(bytes appended) total cost, not O(file × iterations).
- **Random writes and truncates null the column.** Anything that isn't
  a pure append loses the running hash; the daemon clears both
  `checksum` and `checksum_state` on close so the column doesn't lie.
- **`vfs object show <id>`** prints the current checksum, with the
  marker `(resumable)` when the intermediate state is also stored.

Two flags repair after the fact:

```sh
vfs check --fill-checksums      # compute hash + state for every NULL one
vfs check --verify-checksums    # re-hash every non-NULL and report mismatches
```

`--verify-checksums` adds two lines to the phase-4 output, `verified ok`
and `mismatches`. A non-zero mismatch count is reported as an issue.

---

## 16. Unmounting and deleting

```sh
vfs umount ~/mnt/programming
vfs umount ~/mnt/writing
```

`vfs umount` is a thin wrapper around `fusermount3 -u`. After it
returns, the daemon has exited and its `daemons/<view>.pid` file is
gone. Views, directories, filters, objects and properties all persist
in the store, ready for the next mount.

Deleting a view removes its directories and their filters. The objects
are kept, minus their place in that view:

```sh
vfs view delete writing
```

Deleting objects is separate:

```sh
vfs object delete "$HELLO"                  # delete one by id/prefix
vfs object list --orphaned                  # objects with no properties
vfs object delete --orphaned --dry-run      # preview a bulk cleanup
vfs object delete --orphaned                # delete every such object
```

Here "orphaned" means **has no properties at all**, which also means
the object is in no directory: something imported without `--into`, or
left behind when its only view was deleted. An object that has user
properties but is in no directory is not counted; find those with
`vfs find`.

---

## 17. Diagnostics during operation

If something is misbehaving, mount the view with `--foreground
--verbose` to see every callback as it happens:

```sh
vfs mount programming ~/mnt/programming --foreground --verbose
```

Each line shows the callback, its input path, key state, and outcome.
Ctrl-C in this terminal unmounts and exits.

---

## 18. Inspecting from the outside

You can look at the PostgreSQL schema directly:

```sh
psql -U "$VIEWFS_PG_USER" -d "${VIEWFS_PG_DATABASE:-viewfs}" <<'SQL'
SET search_path TO viewfs;
SELECT view_name, dir_path FROM view_dirs ORDER BY view_name, dir_path;
SELECT view_name, dir_path, key, value, flow FROM view_dir_props ORDER BY 1, 2, 3;
SELECT object_id, name, kind, size FROM objects;
SELECT key, value, count(*) FROM object_props GROUP BY key, value ORDER BY 1, 2;
SQL
```

Treat this as read-only. There is no table that says which file is in
which directory, because that is computed; the `vfs.dir` rows you will
see in both property tables are the identity pairs. Modifying the DB
directly is a way to break things that `vfs check` will then report.

---

## 19. A scripted end-to-end demo

If you'd rather watch than type, the project ships a demonstration:

```sh
./examples/demo.sh              # interactive — pauses between steps
./examples/demo.sh --unattended # CI-style — runs straight through
```

The demo uses its own schema and scratch directory, so it never
conflicts with your tutorial store.

---

## 20. Cleaning up after the tutorial

```sh
vfs umount ~/mnt/programming  2>/dev/null
vfs umount ~/mnt/writing      2>/dev/null

# Drop the PG schema (the CLI has no command for this):
psql -U "$VIEWFS_PG_USER" -d "${VIEWFS_PG_DATABASE:-viewfs}" -c 'DROP SCHEMA IF EXISTS viewfs CASCADE'

# Remove the backing store:
rm -rf "$VIEWFS_STORE"
rmdir ~/mnt/programming ~/mnt/writing
```

`DestroyAll.sh` does a heavier version of this: it unmounts every
ViewFS mount, drops the whole database and deletes `$VIEWFS_STORE`.

---

## Where to go next

- `README.md` — top-level overview, status, build basics.
- `Design.md` — the property-driven model in full: schema, path
  resolution, FUSE semantics (authoritative).
- `Rationale.md` — why property-driven views.
- `EnvironmentVariables.md` — every variable the tools read.
- `vfs --help` and each `vfs <subcommand> --help` — full CLI reference.
- `vfs-fuse --help` — daemon-side options (`--ro`, `--verbose`,
  `--foreground`, …).
