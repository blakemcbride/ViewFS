#!/usr/bin/env bash
# The same object is shared across views: a directory with a filter lists
# every object whose properties satisfy it, so one object surfaces in any
# view+dir whose filter it matches. A directory without a filter lists only
# the files put in it, and same-path directories in two views stay apart.
source "$(dirname "$0")/lib.sh"
init_store

"$VFS" view create alpha >/dev/null
"$VFS" view create beta  >/dev/null

# alpha:/by-author/blake  filters author=blake
"$VFS" dir mkdir alpha /by-author >/dev/null
"$VFS" dir mkdir alpha /by-author/blake >/dev/null
"$VFS" prop set author=blake alpha:/by-author/blake >/dev/null

# beta:/2024 filters year=2024 (a different view, different filter)
"$VFS" dir mkdir beta /2024 >/dev/null
"$VFS" prop set year=2024 beta:/2024 >/dev/null

# One object placed in both directories gains both filters' pairs.
echo "shared" > "$STORE/s.txt"
sid=$("$VFS" object import "$STORE/s.txt" \
        --into alpha:/by-author/blake --into beta:/2024 | awk 'END{print $1}')
props=$("$VFS" prop list "$sid")
assert_contains "$props" "author" "shared object gained alpha dir's pair"
assert_contains "$props" "year"   "shared object gained beta dir's pair"
assert_not_contains "$props" "vfs." "identity pair is hidden from prop list"

assert_contains "$("$VFS" dir ls alpha /by-author/blake)" "s.txt" \
    "object visible in alpha by author"
assert_contains "$("$VFS" dir ls beta /2024)" "s.txt" \
    "same object visible in beta by year"

# An object placed only in alpha is NOT in beta:/2024.
echo "only-author" > "$STORE/o.txt"
"$VFS" object import "$STORE/o.txt" --into alpha:/by-author/blake >/dev/null
assert_contains     "$("$VFS" dir ls alpha /by-author/blake)" "o.txt" "o in alpha"
assert_not_contains "$("$VFS" dir ls beta /2024)" "o.txt" "o not in beta"

# Upload first, organize later: an object imported with no directory at all
# appears in every filtered directory its properties come to satisfy.
echo "unplaced" > "$STORE/u.txt"
uid=$("$VFS" object import "$STORE/u.txt" | awk '{print $1}')
assert_not_contains "$("$VFS" dir ls alpha /by-author/blake)" "u.txt" "no props yet: not in alpha"
"$VFS" prop set author=blake "$uid" >/dev/null
assert_contains     "$("$VFS" dir ls alpha /by-author/blake)" "u.txt" "author set: appears in alpha"
assert_not_contains "$("$VFS" dir ls beta /2024)" "u.txt" "no year yet: not in beta"
"$VFS" prop set year=2024 "$uid" >/dev/null
assert_contains     "$("$VFS" dir ls beta /2024)" "u.txt" "year set: appears in beta"
assert_not_contains "$("$VFS" dir ls alpha /)" "u.txt" "unfiltered root does not collect it"

# import --prop sets attributes in the same step (repeatable, multi-valued).
echo "withprops" > "$STORE/w.txt"
wid=$("$VFS" object import "$STORE/w.txt" --prop author=blake --prop year=2024 \
        --prop tag=a --prop tag=b | awk '{print $1}')
wprops=$("$VFS" prop list "$wid")
assert_contains "$wprops" "author" "import --prop set author"
assert_contains "$wprops" "year"   "import --prop set year"
assert_eq "$(echo "$wprops" | grep -c 'tag ')" "2" "import --prop keeps both values of one key"
assert_contains "$("$VFS" dir ls alpha /by-author/blake)" "w.txt" "import --prop: appears in alpha"
assert_contains "$("$VFS" dir ls beta /2024)"             "w.txt" "import --prop: appears in beta"
"$VFS" object delete "$wid" >/dev/null
# A malformed or reserved --prop imports nothing.
before=$("$VFS" object list | wc -l)
expect_failure "$VFS" object import "$STORE/w.txt" --prop novalue
expect_failure "$VFS" object import "$STORE/w.txt" --prop vfs.dir=alpha:/
assert_eq "$("$VFS" object list | wc -l)" "$before" "rejected --prop imported nothing"

# A directory created AFTER the objects exist collects them just the same.
"$VFS" dir mkdir alpha /both >/dev/null
"$VFS" prop set author=blake alpha:/both >/dev/null
"$VFS" prop set year=2024 alpha:/both >/dev/null
ls_both=$("$VFS" dir ls alpha /both)
assert_contains     "$ls_both" "s.txt" "late directory collects s"
assert_contains     "$ls_both" "u.txt" "late directory collects u"
assert_not_contains "$ls_both" "o.txt" "late directory excludes o (no year)"

# Unfiltered directories with the same path in two views are different
# directories: files put in one are not listed in the other.
"$VFS" dir mkdir alpha /plain >/dev/null
"$VFS" dir mkdir beta  /plain >/dev/null
echo "plain" > "$STORE/p.txt"
"$VFS" object import "$STORE/p.txt" --into alpha:/plain >/dev/null
assert_contains     "$("$VFS" dir ls alpha /plain)" "p.txt" "file put in alpha:/plain"
assert_not_contains "$("$VFS" dir ls beta /plain)"  "p.txt" \
    "same-path dir in another view does not share files"
echo "root" > "$STORE/root.txt"
"$VFS" object import "$STORE/root.txt" --into alpha:/ >/dev/null
assert_contains     "$("$VFS" dir ls alpha /)" "root.txt" "file placed in alpha root"
assert_not_contains "$("$VFS" dir ls beta /)"  "root.txt" "beta root does not list it"

# The identity key is reserved: it cannot be set or unset by hand.
expect_failure "$VFS" prop set vfs.dir=/2024 "$uid"
expect_failure "$VFS" prop unset vfs.dir "$sid"

# Deleting the view drops its directories, not the shared object.
"$VFS" view delete beta >/dev/null
assert_contains "$("$VFS" dir ls alpha /by-author/blake)" "s.txt" \
    "shared object survives deletion of the other view"

echo "PASS: test_cross_view"
