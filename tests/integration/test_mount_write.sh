#!/usr/bin/env bash
# Mounted write path: create (gains dir props), cp into a dir, mkdir, mv
# (property swap), rm (deletes object), and persistence across remount.
source "$(dirname "$0")/lib.sh"
init_store

"$VFS" view create v >/dev/null
"$VFS" dir mkdir v /blake >/dev/null
"$VFS" prop set author=blake v:/blake --flow >/dev/null
"$VFS" dir mkdir v /blake/2024 >/dev/null
"$VFS" prop set year=2024 v:/blake/2024 >/dev/null

mount_view v "$MNT/v"

# create: a new file in /blake gains author=blake and appears there.
echo "hello" > "$MNT/v/blake/note.txt"
assert_contains "$(ls "$MNT/v/blake")" "note.txt" "created file appears in /blake"
assert_eq "$(cat "$MNT/v/blake/note.txt")" "hello" "created content reads back"
nid=$("$VFS" object id v /blake/note.txt)
assert_contains "$("$VFS" prop list "$nid")" "author" "created file gained author"

# cp a host file into /blake/2024 -> gains year + flowed author.
echo "ext" > "$STORE/ext.txt"
cp "$STORE/ext.txt" "$MNT/v/blake/2024/ext.txt"
eid=$("$VFS" object id v /blake/2024/ext.txt)
props=$("$VFS" prop list "$eid")
assert_contains "$props" "year"   "cp'd file has year"
assert_contains "$props" "author" "cp'd file has flowed author"

# mkdir through the mount.
mkdir "$MNT/v/blake/sub"
assert_contains "$(ls "$MNT/v/blake")" "sub" "mkdir created dir"

# A copied tree nests: its directories have no filter, so each file is
# listed only in its own directory.
mkdir -p "$STORE/tree/inner"
echo top > "$STORE/tree/top.txt"; echo deep > "$STORE/tree/inner/deep.txt"
cp -r "$STORE/tree" "$MNT/v/"
assert_eq "$(ls "$MNT/v/tree" | tr '\n' ' ')" "inner top.txt " "tree/ holds its own entries only"
assert_eq "$(ls "$MNT/v/tree/inner")" "deep.txt" "tree/inner holds its own file only"
assert_not_contains "$(ls "$MNT/v")" ".txt" "copied files do not surface in the root"

# Renaming a directory carries its files (and its subtree) with it, and a new
# directory made at the old path starts empty.
mv "$MNT/v/tree" "$MNT/v/tree2"
assert_eq "$(ls "$MNT/v/tree2" | tr '\n' ' ')" "inner top.txt " "renamed dir kept its entries"
assert_eq "$(cat "$MNT/v/tree2/inner/deep.txt")" "deep" "file in renamed subtree reads back"
mkdir "$MNT/v/tree"
assert_eq "$(ls "$MNT/v/tree")" "" "new dir at the old path is empty"

# mv note.txt /blake -> /blake/2024 : it gains year=2024.
mv "$MNT/v/blake/note.txt" "$MNT/v/blake/2024/note.txt"
assert_contains "$(ls "$MNT/v/blake/2024")" "note.txt" "moved file in dest"
assert_contains "$("$VFS" prop list "$nid")" "year" "moved file gained dest dir's year"
# note.txt still shows in /blake too: author=blake flows into /blake/2024, so
# the moved file keeps it and /blake's filter (author=blake) still matches.
assert_contains "$(ls "$MNT/v/blake")" "note.txt" "moved file still matches the parent filter"

# mv into a directory the file ALREADY appears in (it matches both filters)
# must not destroy it: it just loses the source directory's pairs.
"$VFS" dir mkdir v /drafts >/dev/null
"$VFS" prop set status=draft v:/drafts >/dev/null
echo "both" > "$MNT/v/drafts/both.txt"
bothid=$("$VFS" object id v /drafts/both.txt)
"$VFS" prop set author=blake "$bothid" >/dev/null
sleep 0.2
assert_contains "$(ls "$MNT/v/blake")" "both.txt" "file matches a second filter"
mv "$MNT/v/drafts/both.txt" "$MNT/v/blake/both.txt"
assert_eq "$(cat "$MNT/v/blake/both.txt")" "both" "file survives a move into a dir it was already in"
assert_not_contains "$(ls "$MNT/v/drafts")" "both.txt" "it left the source directory"
assert_not_contains "$("$VFS" prop list "$bothid")" "status" "it lost the source dir's pair"

# rm deletes the object outright.
rm "$MNT/v/blake/2024/ext.txt"
assert_not_contains "$(ls "$MNT/v/blake/2024")" "ext.txt" "rm removed file"
assert_eq "$("$VFS" object list | grep -c "$eid" || true)" "0" "rm deleted the object"

unmount_view "$MNT/v"

# Persistence: remount and confirm the surviving file is intact.
mount_view v "$MNT/v"
assert_eq "$(cat "$MNT/v/blake/2024/note.txt")" "hello" "content survives remount"
unmount_view "$MNT/v"

assert_contains "$("$VFS" check)" "Store is consistent." "store consistent after writes"
echo "PASS: test_mount_write"
