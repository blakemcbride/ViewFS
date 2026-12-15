#ifndef VIEWFS_INTERNAL_H
#define VIEWFS_INTERNAL_H

#include <libpq-fe.h>
#include <stdint.h>

#include "viewfs/viewfs.h"

#define VFS_DEFAULT_SCHEMA "viewfs"
/* Content blobs live at objects/<aa>/<bb>/.../<id>: one directory level per
 * two leading hex characters of the id, `shard_depth` levels deep. Ids are
 * uniformly random, so each level divides the files evenly by 256.
 *
 *   depth 0: objects/<id>                 1 directory
 *   depth 1: objects/aa/<id>              256 directories
 *   depth 2: objects/aa/bb/<id>           65,536 directories   (default)
 *   depth 3: objects/aa/bb/cc/<id>        16,777,216 directories
 *
 * Depth 2 keeps directories around 150 entries at 10 million objects and
 * 1,500 at 100 million. The depth is recorded in config.toml and is fixed
 * for a store; `vfs reshard` converts a store to a different depth. A config
 * with no shard_depth key is a pre-existing store and means depth 1. */
#define VFS_SHARD_DEPTH         2
#define VFS_SHARD_DEPTH_LEGACY  1

/* Reserved property-key namespace. Keys beginning with "vfs." are managed by
 * the system and rejected from user set/unset paths (CLI + xattr). The dot
 * cannot appear in a user key created via the CLI's VIEW:DIR forms, but the
 * xattr path and bare `prop set` accept arbitrary keys, so the guard is
 * enforced explicitly. See vfs_prop_key_reserved(). */
#define VFS_PROP_RESERVED_PREFIX "vfs."
/* Per-directory identity pair: every directory carries (VFS_DIR_IDENTITY_KEY,
 * "<view_name>:<dir_path>") with flow=FALSE, and every file put in a
 * directory inherits it (via apply_dir_props / import --into).
 *
 * The matching rule (vfs_dir_effective_result): a directory with NO user
 * pairs of its own requires its identity pair, so it lists only the files
 * put in it -- that is what lets a copied tree nest. A directory WITH user
 * pairs of its own is a pure filter: the identity pair is not required, so
 * it collects every matching object in the store, wherever it was put.
 *
 * The value must track the directory: it is inserted in insert_dir(), rewritten
 * (on the directory and on the objects placed in it) by vfs_dir_rename(), and
 * removed from objects by vfs_dir_remove() / vfs_view_delete(). A file move
 * swaps it like any other pair (op_rename). */
#define VFS_DIR_IDENTITY_KEY     "vfs.dir"
#define VFS_LASTERR_LEN    1024
#define VFS_CONFIG_FILE    "config.toml"
#define VFS_OBJECTS_DIR    "objects"
#define VFS_TMP_DIR        "tmp"
#define VFS_DAEMONS_DIR    "daemons"
#define VFS_LOGS_DIR       "logs"

struct vfs_store {
    char    store_path[VFS_PATH_MAX];
    char    schema[64];
    char    conninfo[1024];
    int     store_version;
    int     shard_depth;
    PGconn *pg;
    char    last_error[VFS_LASTERR_LEN];
};

/* internal: set last_error from an arbitrary printf-style message */
void vfs_seterr(vfs_store *s, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* internal: set last_error from the most recent libpq error */
void vfs_seterr_pq(vfs_store *s, const PGresult *r);

/* internal: returns 1 if name is [A-Za-z_][A-Za-z0-9_]{0,62}. */
int vfs_ident_ok(const char *s);

/* internal: timestamp in ns since the epoch (monotonic-ish CLOCK_REALTIME). */
int64_t vfs_now_ns(void);

/* internal: build "/path/to/store/objects/aa/<id>" into buf. */
vfs_error vfs_content_path_internal(const vfs_store *s, const vfs_object_id *id,
                                    char *buf, size_t bufsz);

/* internal: ensure store skeleton dirs exist on disk. */
vfs_error vfs_store_mkskel(const char *store_path);

/* internal: load config.toml into a freshly-allocated vfs_store. */
vfs_error vfs_store_load_config(vfs_store *s);

/* internal: serialize the current vfs_store config back to config.toml. */
vfs_error vfs_store_save_config(const vfs_store *s);

/* internal: apply pending migrations to the open PGconn. */
vfs_error vfs_apply_migrations(vfs_store *s);

/* internal: run a query expected to return zero rows; set last_error on
 * failure. Returns VFS_OK on PGRES_COMMAND_OK or PGRES_TUPLES_OK. */
vfs_error vfs_exec_simple(vfs_store *s, const char *sql);

/* internal: fetch the DISTINCT (key,value) set an object must hold to be a
 * member of a directory: own pairs + flowed ancestor pairs, with the identity
 * pair dropped when the directory has user pairs of its own (see
 * VFS_DIR_IDENTITY_KEY). Returned as a two-column PGresult.
 * Returns NULL on error (last_error set). Caller PQclear()s the result.
 * dir_path must be canonical ("/" for root). Used by members + find. */
PGresult *vfs_dir_effective_result(vfs_store *s, const char *view,
                                   const char *dir_path);

/* internal: count the objects matching a directory's effective set. */
vfs_error vfs_dir_member_count(vfs_store *s, const char *view,
                               const char *dir_path, int64_t *out);

#endif
