#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

/* Append `key='value'` to dst (with a leading space if dst is non-empty),
 * escaping single quotes and backslashes for libpq's conninfo grammar.
 * Returns 0 on success, -1 if the result wouldn't fit in dstsz. */
static int append_conn_kv(char *dst, size_t dstsz,
                          const char *key, const char *value) {
    size_t pos = strlen(dst);
    int    sep = pos > 0;
    size_t need = (sep ? 1 : 0) + strlen(key) + 3 + strlen(value) * 2 + 1;
    if (pos + need >= dstsz) return -1;
    if (sep) dst[pos++] = ' ';
    size_t klen = strlen(key);
    memcpy(dst + pos, key, klen);
    pos += klen;
    dst[pos++] = '=';
    dst[pos++] = '\'';
    for (const char *p = value; *p; p++) {
        if (*p == '\'' || *p == '\\') dst[pos++] = '\\';
        dst[pos++] = *p;
    }
    dst[pos++] = '\'';
    dst[pos]   = '\0';
    return 0;
}

int cmd_init(int argc, char **argv) {
    /* argv[0]="viewfs", argv[1]="init", argv[2]=STORE_PATH, then flags */
    const char *conninfo = cli_take_flag(&argc, argv, "--pg", 0);
    const char *schema   = cli_take_flag(&argc, argv, "--schema", 0);
    const char *reinit_s = cli_take_flag(&argc, argv, "--reinit", 1);
    int reinit = reinit_s != NULL;
    const char *depth_s  = cli_take_flag(&argc, argv, "--shard-depth", 0);
    int shard_depth = -1;                      /* -1 = default */
    if (depth_s) {
        char *end = NULL;
        long v = strtol(depth_s, &end, 10);
        if (!*depth_s || *end || v < 0 || v > VFS_SHARD_DEPTH_MAX) {
            fprintf(stderr, "vfs init: --shard-depth must be 0..%d (got '%s')\n",
                    VFS_SHARD_DEPTH_MAX, depth_s);
            return 2;
        }
        shard_depth = (int)v;
    }

    const char *store_path = (argc >= 3) ? argv[2] : NULL;
    if (!store_path) {
        const char *env_store = getenv("VIEWFS_STORE");
        if (env_store && *env_store) store_path = env_store;
    }
    if (!store_path || argc > 3) {
        fprintf(stderr,
"Usage: vfs init [STORE_PATH] [--pg CONNINFO] [--schema NAME] [--reinit]\n"
"                [--shard-depth N]\n"
"\n"
"  STORE_PATH    directory to hold config + content blobs. If omitted,\n"
"                falls back to $VIEWFS_STORE.\n"
"  --pg CONNINFO libpq connection string. If omitted, the conninfo is\n"
"                built from VIEWFS_PG_USER (optional) and\n"
"                VIEWFS_PG_DATABASE (defaults to 'viewfs' if unset).\n"
"                Anything else falls through to libpq's PG* env vars /\n"
"                compiled-in defaults.\n"
"  --schema NAME Postgres schema name. Defaults to 'viewfs'.\n"
"  --reinit      allow overwriting an existing config.toml.\n"
"  --shard-depth N\n"
"                how many directory levels objects/ is split into, two hex\n"
"                characters of the object id per level (default 2 = 65,536\n"
"                directories, good for 100 million files; 1 = 256; 3 = 16.7\n"
"                million). Change it later with `vfs reshard N`.\n");
        return 2;
    }

    /* If --pg wasn't given, synthesize one from VIEWFS_PG_USER / _DATABASE.
     * Either or both may be unset, in which case libpq's own defaults apply
     * for the missing fields at open time. */
    char built[1024];
    built[0] = '\0';
    if (!conninfo) {
        const char *pg_user = getenv("VIEWFS_PG_USER");
        const char *pg_db   = getenv("VIEWFS_PG_DATABASE");
        if (!pg_db || !*pg_db) pg_db = "viewfs";  /* sensible default */
        if (pg_user && *pg_user &&
            append_conn_kv(built, sizeof built, "user", pg_user) < 0) {
            fprintf(stderr, "vfs init: VIEWFS_PG_USER too long\n");
            return 1;
        }
        if (append_conn_kv(built, sizeof built, "dbname", pg_db) < 0) {
            fprintf(stderr, "vfs init: VIEWFS_PG_DATABASE too long\n");
            return 1;
        }
        conninfo = built;
    }

    vfs_error rc = vfs_store_create_ex(store_path, conninfo, schema, reinit,
                                       shard_depth);
    if (rc == VFS_ERR_EXISTS) {
        fprintf(stderr,
            "vfs: %s already initialized "
            "(pass --reinit to overwrite config.toml)\n", store_path);
        return 1;
    }
    if (rc != VFS_OK) {
        /* vfs_store_create has already printed a detail line. */
        fprintf(stderr, "vfs init failed: %s\n", vfs_error_str(rc));
        return 1;
    }
    printf("Initialized ViewFS store at %s\n", store_path);
    return 0;
}
