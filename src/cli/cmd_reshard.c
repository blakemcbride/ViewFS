/* `vfs reshard N` -- convert a store's objects/ directory to shard depth N.
 *
 * Content files are named by object id and live `depth` directory levels
 * down, one level per two leading hex characters of the id (see
 * VFS_SHARD_DEPTH in libviewfs/internal.h). This command moves every content
 * file to where depth N puts it, then records N in config.toml.
 *
 * It works from the files on disk rather than from the database, so it is
 * idempotent and can simply be run again after an interruption: a file that
 * is already in the right place is left alone, whatever depth it came from.
 * Until it completes, config.toml still names the old depth; `vfs check`
 * reports the moved files as "in the wrong directory". */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common.h"

struct reshard {
    vfs_store *store;
    int        depth;
    long long  moved, in_place, failed;
};

static int usage(void) {
    fprintf(stderr,
"Usage: vfs reshard N\n"
"  Re-split the store's objects/ directory into N levels (0..%d), two hex\n"
"  characters of the object id per level, and record N in config.toml.\n"
"    1 = 256 directories, 2 = 65,536 (the default for new stores),\n"
"    3 = 16.7 million.\n"
"  Every view must be unmounted first. Safe to re-run if interrupted.\n",
        VFS_SHARD_DEPTH_MAX);
    return 2;
}

/* mkdir -p for the directory part of `path`. */
static int make_parents(const char *path) {
    char buf[VFS_PATH_MAX];
    int n = snprintf(buf, sizeof buf, "%s", path);
    if (n < 0 || (size_t)n >= sizeof buf) return -1;
    char *slash = strrchr(buf, '/');
    if (!slash) return 0;
    *slash = '\0';
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* Move every content file under `dir` to its place for r->depth. The names
 * in one directory are read into memory before anything is moved, so files
 * arriving in directories not yet visited are simply found already in place. */
static void reshard_dir(struct reshard *r, const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    cli_strlist names = { 0 };
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (cli_strlist_add(&names, e->d_name) != 0) {
            fprintf(stderr, "vfs: out of memory\n");
            r->failed++;
            break;
        }
    }
    closedir(d);

    for (int i = 0; i < names.n; i++) {
        char path[VFS_PATH_MAX];
        int n = snprintf(path, sizeof path, "%s/%s", dir, names.v[i]);
        if (n < 0 || (size_t)n >= sizeof path) { r->failed++; continue; }
        struct stat st;
        if (lstat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { reshard_dir(r, path); continue; }
        if (!S_ISREG(st.st_mode) || !vfs_object_id_valid(names.v[i])) continue;

        vfs_object_id id;
        memcpy(id.hex, names.v[i], sizeof id.hex);
        id.hex[VFS_OID_HEX_LEN] = '\0';
        char want[VFS_PATH_MAX];
        if (vfs_content_path_at_depth(r->store, &id, r->depth,
                                      want, sizeof want) != VFS_OK) {
            r->failed++;
            continue;
        }
        if (!strcmp(want, path)) { r->in_place++; continue; }
        if (access(want, F_OK) == 0) {
            fprintf(stderr, "vfs: both %s and %s exist; left alone\n", path, want);
            r->failed++;
            continue;
        }
        if (make_parents(want) != 0 || rename(path, want) != 0) {
            fprintf(stderr, "vfs: cannot move %s to %s: %s\n",
                    path, want, strerror(errno));
            r->failed++;
            continue;
        }
        r->moved++;
    }
    cli_strlist_free(&names);
}

/* Remove directories left empty under `dir` (never `dir` itself). */
static void prune_empty(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    cli_strlist names = { 0 };
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (cli_strlist_add(&names, e->d_name) != 0) break;
    }
    closedir(d);
    for (int i = 0; i < names.n; i++) {
        char path[VFS_PATH_MAX];
        int n = snprintf(path, sizeof path, "%s/%s", dir, names.v[i]);
        if (n < 0 || (size_t)n >= sizeof path) continue;
        struct stat st;
        if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        prune_empty(path);
        (void)rmdir(path);                 /* fails harmlessly if not empty */
    }
    cli_strlist_free(&names);
}

/* Returns the number of live vfs-fuse daemons serving this store, going by
 * the pid files they keep in $STORE/daemons/. */
static int live_daemons(const char *store_path, int quiet) {
    char dir[VFS_PATH_MAX];
    snprintf(dir, sizeof dir, "%s/daemons", store_path);
    DIR *d = opendir(dir);
    if (!d) return 0;
    int live = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t len = strlen(e->d_name);
        if (len < 5 || strcmp(e->d_name + len - 4, ".pid") != 0) continue;
        char path[VFS_PATH_MAX];
        int n = snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (n < 0 || (size_t)n >= sizeof path) continue;
        FILE *f = fopen(path, "r");
        if (!f) continue;
        long pid = 0;
        if (fscanf(f, "%ld", &pid) == 1 && pid > 0 &&
            (kill((pid_t)pid, 0) == 0 || errno == EPERM)) {
            if (!quiet)
                fprintf(stderr, "vfs: view '%.*s' is mounted (daemon pid %ld)\n",
                        (int)(len - 4), e->d_name, pid);
            live++;
        }
        fclose(f);
    }
    closedir(d);
    return live;
}

int cmd_reshard(int argc, char **argv) {
    if (argc >= 3 && cli_is_help_request(argv[2])) { usage(); return 0; }

    int rc_open = 0;
    vfs_store *s = cli_open_store(&argc, argv, &rc_open);
    if (!s) return rc_open;
    if (argc != 3) { vfs_store_close(s); return usage(); }

    char *end = NULL;
    long depth = strtol(argv[2], &end, 10);
    if (!*argv[2] || *end || depth < 0 || depth > VFS_SHARD_DEPTH_MAX) {
        fprintf(stderr, "vfs: shard depth must be 0..%d (got '%s')\n",
                VFS_SHARD_DEPTH_MAX, argv[2]);
        vfs_store_close(s);
        return 2;
    }

    /* A daemon takes a moment to exit after `vfs umount` returns, so give a
     * just-unmounted view up to three seconds before refusing. */
    for (int tries = 0; tries < 30 && live_daemons(vfs_store_path(s), 1) > 0; tries++)
        usleep(100 * 1000);
    if (live_daemons(vfs_store_path(s), 0) > 0) {
        fprintf(stderr, "vfs: unmount every view of this store before resharding\n");
        vfs_store_close(s);
        return 1;
    }

    int old = vfs_store_shard_depth(s);
    char obj_dir[VFS_PATH_MAX];
    snprintf(obj_dir, sizeof obj_dir, "%s/objects", vfs_store_path(s));

    struct reshard r = { .store = s, .depth = (int)depth };
    reshard_dir(&r, obj_dir);

    if (r.failed) {
        fprintf(stderr,
            "vfs: reshard incomplete: %lld moved, %lld already in place, %lld "
            "failed.\n     config.toml still says depth %d; fix the cause and "
            "run `vfs reshard %ld` again.\n",
            r.moved, r.in_place, r.failed, old, depth);
        vfs_store_close(s);
        return 1;
    }

    /* Make the moves durable before the config starts pointing at them. */
    int fd = open(obj_dir, O_RDONLY | O_DIRECTORY);
    if (fd >= 0) { (void)syncfs(fd); close(fd); }

    vfs_error e = vfs_store_set_shard_depth(s, (int)depth);
    if (e != VFS_OK) {
        int ret = cli_perror(s, e, "reshard: writing config.toml");
        vfs_store_close(s);
        return ret;
    }
    prune_empty(obj_dir);

    printf("Resharded %s: depth %d -> %ld (%lld file(s) moved, %lld already in place)\n",
           vfs_store_path(s), old, depth, r.moved, r.in_place);
    vfs_store_close(s);
    return 0;
}
