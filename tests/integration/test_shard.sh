#!/usr/bin/env bash
# objects/ sharding: configurable depth (default 2), `vfs reshard`, and the
# guards around changing it.
source "$(dirname "$0")/lib.sh"

blob_path() {   # blob_path DEPTH ID -> expected content path
  local depth=$1 id=$2 p="$STORE/objects" i
  for (( i = 0; i < depth; i++ )); do p="$p/${id:$((2*i)):2}"; done
  echo "$p/$id"
}

# ---- a store created at depth 1 ---------------------------------------
"$VFS" init "$STORE" --pg "$PG" --schema "$TEST_SCHEMA" --shard-depth 1 >/dev/null
export VIEWFS_STORE="$STORE"
assert_contains "$("$VFS" status)" "shard depth:      1" "status reports depth 1"

ids=()
for n in 1 2 3 4 5 6; do
  echo "content $n" > "$STORE/f$n.txt"
  ids+=("$("$VFS" object import "$STORE/f$n.txt" | awk '{print $1}')")
done
for id in "${ids[@]}"; do
  [[ -f "$(blob_path 1 "$id")" ]] || { echo "FAIL: $id not at depth-1 path" >&2; exit 1; }
done

# --reinit keeps the depth; asking for a different one is refused.
"$VFS" init "$STORE" --pg "$PG" --schema "$TEST_SCHEMA" --reinit >/dev/null
assert_contains "$("$VFS" status)" "shard depth:      1" "--reinit keeps the existing depth"
expect_failure "$VFS" init "$STORE" --pg "$PG" --schema "$TEST_SCHEMA" --reinit --shard-depth 2
expect_failure "$VFS" init "$STORE.x" --pg "$PG" --schema "$TEST_SCHEMA" --shard-depth 9
assert_contains "$("$VFS" check)" "Store is consistent." "depth-1 store consistent"

# ---- reshard is refused while a view is mounted ------------------------
"$VFS" view create v >/dev/null
"$VFS" dir mkdir v /d >/dev/null
"$VFS" prop set k=v "${ids[0]}" >/dev/null
"$VFS" prop set k=v v:/d >/dev/null
mount_view v "$MNT/v"
expect_failure "$VFS" reshard 2
unmount_view "$MNT/v"

# ---- 1 -> 3 ------------------------------------------------------------
out=$("$VFS" reshard 3)
assert_contains "$out" "depth 1 -> 3" "reshard reports the change"
assert_contains "$out" "6 file(s) moved" "all six files moved"
for id in "${ids[@]}"; do
  [[ -f "$(blob_path 3 "$id")" ]] || { echo "FAIL: $id not at depth-3 path" >&2; exit 1; }
  [[ ! -e "$(blob_path 1 "$id")" ]] || { echo "FAIL: $id still at depth-1 path" >&2; exit 1; }
done
assert_contains "$("$VFS" status)" "shard depth:      3" "config updated to 3"
assert_contains "$("$VFS" check)" "Store is consistent." "consistent after 1 -> 3"
assert_eq "$(find "$STORE/objects" -type d -empty | wc -l)" "0" "no empty directories left behind"

# Content is still readable through a mount, and new files use the new depth.
mount_view v "$MNT/v"
assert_eq "$(cat "$MNT/v/d/f1.txt")" "content 1" "content readable after reshard"
echo "fresh" > "$MNT/v/d/new.txt"
unmount_view "$MNT/v"
newid=$("$VFS" object id v /d/new.txt)
[[ -f "$(blob_path 3 "$newid")" ]] || { echo "FAIL: new file not at depth-3 path" >&2; exit 1; }

# Running it again is a no-op.
assert_contains "$("$VFS" reshard 3)" "0 file(s) moved" "reshard to the same depth moves nothing"

# ---- an interrupted reshard: files moved but config not yet updated ----
# Simulate by moving two blobs to their depth-2 homes by hand.
for id in "${ids[1]}" "${ids[2]}"; do
  mkdir -p "$(dirname "$(blob_path 2 "$id")")"
  mv "$(blob_path 3 "$id")" "$(blob_path 2 "$id")"
done
set +e
out=$("$VFS" check); rc=$?
set -e
assert_eq "$rc" "1" "check fails on misplaced content"
assert_contains "$out" "content files in the wrong directory: 2" "check counts the misplaced files"
# --fix must not delete them.
"$VFS" check --fix >/dev/null 2>&1 || true
[[ -f "$(blob_path 2 "${ids[1]}")" ]] || { echo "FAIL: check --fix removed a misplaced blob" >&2; exit 1; }
# Finishing the job from this mixed state works.
out=$("$VFS" reshard 2)
assert_contains "$out" "depth 3 -> 2" "reshard completes from a mixed layout"
for id in "${ids[@]}" "$newid"; do
  [[ -f "$(blob_path 2 "$id")" ]] || { echo "FAIL: $id not at depth-2 path" >&2; exit 1; }
done
assert_contains "$("$VFS" check)" "Store is consistent." "consistent after repair"

# ---- down to 0 (flat) and bad arguments --------------------------------
"$VFS" reshard 0 >/dev/null
[[ -f "$STORE/objects/${ids[0]}" ]] || { echo "FAIL: not flat at depth 0" >&2; exit 1; }
assert_contains "$("$VFS" check)" "Store is consistent." "consistent at depth 0"
expect_failure "$VFS" reshard 9
expect_failure "$VFS" reshard two
assert_contains "$("$VFS" status)" "shard depth:      0" "bad arguments changed nothing"

echo "PASS: test_shard"
