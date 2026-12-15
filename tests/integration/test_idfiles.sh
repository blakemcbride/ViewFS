#!/usr/bin/env bash
# "@FILE" lists: @FILE stands for a list read from FILE --
#   object ids (separated by spaces or newlines) wherever several are accepted,
#   KEY=VALUE attributes (one per line) in prop set/unset, --prop, find --prop,
#   host paths (one per line) in object import.
source "$(dirname "$0")/lib.sh"
init_store

ids=()
for f in a b c d; do
  echo "$f" > "$STORE/$f.txt"
  ids+=("$("$VFS" object import "$STORE/$f.txt" | awk '{print $1}')")
done

# A list mixing spaces, newlines, blank lines, a prefix and comments.
LIST="$STORE/ids.lst"
{
  echo "# three of the four objects"
  echo "${ids[0]} ${ids[1]}"
  echo
  echo "  ${ids[2]:0:12}   # a unique prefix works too"
} > "$LIST"

# prop set on every id in the file.
"$VFS" prop set author=blake "@$LIST" >/dev/null
found=$("$VFS" find --prop author=blake)
assert_contains     "$found" "a.txt" "set via @file: a"
assert_contains     "$found" "b.txt" "set via @file: b"
assert_contains     "$found" "c.txt" "set via @file: c (by prefix)"
assert_not_contains "$found" "d.txt" "d was not in the list"

# @file can be mixed with plain ids; prop list shows each.
"$VFS" prop set year=2024 "@$LIST" "${ids[3]}" >/dev/null
assert_eq "$("$VFS" find --prop year=2024 | wc -l)" "4" "@file plus a plain id"
assert_eq "$("$VFS" prop list "@$LIST" | grep -c '^properties of')" "3" "prop list @file"

# prop unset on every id in the file.
"$VFS" prop unset author "@$LIST" >/dev/null
assert_eq "$("$VFS" find --prop author | wc -l)" "0" "unset via @file"

# @- reads the list from standard input.
printf '%s\n%s\n' "${ids[0]}" "${ids[3]}" | "$VFS" prop set tag=piped @- >/dev/null
assert_eq "$("$VFS" find --prop tag=piped | wc -l)" "2" "@- reads stdin"

# ---- attribute lists -------------------------------------------------
ATTRS="$STORE/attrs.lst"
{
  echo "# attributes, one per line"
  echo "project=compiler"
  echo
  echo "  title=The Big Report  "      # value with spaces; outer blanks trimmed
  echo "lang=c"
} > "$ATTRS"

# prop set @attrs @ids : every attribute on every listed object.
"$VFS" prop set "@$ATTRS" "@$LIST" >/dev/null
assert_eq "$("$VFS" find --prop project=compiler --prop lang=c | wc -l)" "3" \
    "prop set @attrs @ids set all pairs on all three"
assert_contains "$("$VFS" prop list "${ids[0]}")" "The Big Report" \
    "a value containing spaces survives"

# find --prop @attrs ANDs every pair in the file.
assert_eq "$("$VFS" find --prop "@$ATTRS" | wc -l)" "3" "find --prop @attrs"

# prop unset @file : bare KEY and KEY=VALUE lines.
printf 'lang\ntitle=The Big Report\n' > "$STORE/unset.lst"
"$VFS" prop unset "@$STORE/unset.lst" "@$LIST" >/dev/null
assert_eq "$("$VFS" find --prop lang | wc -l)"  "0" "unset @file removed lang"
assert_eq "$("$VFS" find --prop title | wc -l)" "0" "unset @file removed title"
assert_eq "$("$VFS" find --prop project=compiler | wc -l)" "3" "unset @file left project"

# A bad attribute list changes nothing (checked before anything is applied).
printf 'good=1\nnovalue\n' > "$STORE/badattrs.lst"
printf 'good=1\nvfs.dir=x:/\n' > "$STORE/reserved.lst"
expect_failure "$VFS" prop set "@$STORE/badattrs.lst" "@$LIST"
expect_failure "$VFS" prop set "@$STORE/reserved.lst" "@$LIST"
expect_failure "$VFS" prop set "@$STORE/empty-does-not-exist.lst" "@$LIST"
assert_eq "$("$VFS" find --prop good | wc -l)" "0" "bad attribute list set nothing"

# ---- import: several paths, a path list, an attribute list -----------
for f in p q r; do echo "$f" > "$STORE/$f.dat"; done
printf '%s\n' "$STORE/q.dat" "$STORE/r.dat" > "$STORE/paths.lst"
"$VFS" object import "$STORE/p.dat" "@$STORE/paths.lst" --prop "@$ATTRS" --prop batch=1 >/dev/null
imported=$("$VFS" find --prop batch=1 --prop project=compiler --prop lang=c)
assert_eq "$(echo "$imported" | wc -l)" "3" "import of 3 paths with @attrs + inline --prop"
assert_contains "$imported" "q.dat" "path from the list was imported"

# One unreadable path in the list imports nothing.
printf '%s\n' "$STORE/p.dat" "$STORE/no-such-file" > "$STORE/badpaths.lst"
before=$("$VFS" object list | wc -l)
expect_failure "$VFS" object import "@$STORE/badpaths.lst"
assert_eq "$("$VFS" object list | wc -l)" "$before" "bad path list imported nothing"
expect_failure "$VFS" object import "$STORE/p.dat" "$STORE/q.dat" --name one.dat
"$VFS" find --prop batch=1 | awk '{print $1}' | "$VFS" object delete @- >/dev/null
assert_eq "$("$VFS" object list | wc -l)" "4" "piped delete removed the batch"

# ---- object copy takes a list ----------------------------------------
"$VFS" view create v >/dev/null
"$VFS" dir mkdir v /copies >/dev/null
"$VFS" object copy "@$LIST" v:/copies >/dev/null
assert_eq "$("$VFS" dir ls v /copies | grep -c '\.txt')" "3" "object copy @file made three copies"
"$VFS" dir ls v /copies | awk 'NR>1{print $2}' | "$VFS" object delete @- >/dev/null
assert_eq "$("$VFS" object list | wc -l)" "4" "copies removed again"

# object show takes a list.
assert_eq "$("$VFS" object show "@$LIST" | grep -c '^object ')" "3" "object show @file"

# Bad lists change nothing: a non-id word, an empty file, a missing file.
echo "${ids[0]} not-an-id" > "$STORE/bad.lst"
: > "$STORE/empty.lst"
expect_failure "$VFS" prop set x=1 "@$STORE/bad.lst"
expect_failure "$VFS" prop set x=1 "@$STORE/empty.lst"
expect_failure "$VFS" prop set x=1 "@$STORE/missing.lst"
assert_eq "$("$VFS" find --prop x | wc -l)" "0" "rejected lists set nothing"

# object delete: one unknown id in the list deletes nothing at all.
echo "${ids[0]} ffffffffffffffffffffffffffffffff" > "$STORE/typo.lst"
expect_failure "$VFS" object delete "@$STORE/typo.lst"
assert_eq "$("$VFS" object list | wc -l)" "4" "bad id in list: nothing deleted"

# object delete on a good list.
"$VFS" object delete "@$LIST" >/dev/null
left=$("$VFS" object list)
assert_eq "$(echo "$left" | wc -l)" "1" "delete via @file removed three"
assert_contains "$left" "d.txt" "the unlisted object survives"

assert_contains "$("$VFS" check)" "Store is consistent." "store consistent"
echo "PASS: test_idfiles"
