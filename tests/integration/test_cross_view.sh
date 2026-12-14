#!/usr/bin/env bash
# The same object is shared across views. An object is listed in a directory
# when it was placed there (it carries the directory's identity pair) and it
# satisfies the directory's filter; `object import --into` may name several
# directories, in different views, so one object surfaces in all of them.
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

# Matching a filter is not enough: an object that was never placed in a
# directory is not listed there, even with the right properties.
echo "unplaced" > "$STORE/u.txt"
uid=$("$VFS" object import "$STORE/u.txt" | awk '{print $1}')
"$VFS" prop set author=blake "$uid" >/dev/null
"$VFS" prop set year=2024 "$uid" >/dev/null
assert_not_contains "$("$VFS" dir ls alpha /by-author/blake)" "u.txt" "unplaced not in alpha"
assert_not_contains "$("$VFS" dir ls beta /2024)" "u.txt" "unplaced not in beta"
assert_contains "$("$VFS" find --prop author=blake --prop year=2024)" "u.txt" \
    "unplaced object is still found by property"

# Directories with the same path in two views are different directories.
"$VFS" dir mkdir beta /by-author/blake >/dev/null
assert_not_contains "$("$VFS" dir ls beta /by-author/blake)" "s.txt" \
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
