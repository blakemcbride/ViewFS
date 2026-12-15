#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>     /* getuid, getgid */

#include "common.h"

static void print_usage(FILE *out) {
    fprintf(out,
"Usage: vfs object <subcommand> [args]\n"
"  object import HOST_PATH... [--name NAME] [--prop KEY=VALUE]... [--into VIEW:DIR]...\n"
"  object show ID|PREFIX...\n"
"  object name ID|PREFIX [NEWNAME]\n"
"  object copy ID|PREFIX... VIEW:DIR\n"
"  object id VIEW VIEW_PATH\n"
"  object list [--orphaned]\n"
"  object delete ID|PREFIX...\n"
"  object delete --orphaned [--dry-run]\n"
"\n"
"  @FILE reads a list from FILE (@- = standard input):\n"
"    in place of ids          ids separated by spaces or newlines\n"
"    import @FILE             host paths to import, one per line\n"
"    --prop @FILE             KEY=VALUE attributes, one per line\n"
"  Blank lines and lines starting with # are ignored.\n");
}
static int usage(void) { print_usage(stderr); return 2; }

static const char *basename_of(const char *p) {
    if (!p) return "";
    const char *slash = strrchr(p, '/');
    if (!slash) return p;
    return slash[1] ? slash + 1 : p;
}

static void print_object_info(const vfs_object_info *o, void *ud) {
    (void)ud;
    printf("%s  %-7s  %-24s %10lld  mode=%04o\n",
           o->id.hex, o->kind, o->name[0] ? o->name : "-",
           (long long)o->size, o->mode);
}

/* Split "VIEW:DIR" into view + dir. Returns 0 on success. */
static int split_view_dir(const char *spec, char *view, size_t vsz,
                          const char **dir_out) {
    const char *colon = strchr(spec, ':');
    if (!colon || colon == spec || !colon[1]) return -1;
    size_t vlen = (size_t)(colon - spec);
    if (vlen >= vsz) return -1;
    memcpy(view, spec, vlen); view[vlen] = '\0';
    *dir_out = colon + 1;
    return 0;
}

/* Add every effective property pair of VIEW:DIR to the object. Auto-creates
 * the directory if it does not exist (mkdir -p). */
struct addprops_ctx { vfs_store *s; const vfs_object_id *id; int failed; };
static void addprop_cb(const vfs_dirprop_row *p, void *ud) {
    struct addprops_ctx *c = ud;
    if (vfs_object_prop_add(c->s, c->id, p->key, p->value) != VFS_OK) c->failed++;
}
static vfs_error assign_dir_props(vfs_store *s, const vfs_object_id *id,
                                  const char *view, const char *dir) {
    vfs_error e = vfs_dir_create(s, view, dir, 0755);
    if (e != VFS_OK && e != VFS_ERR_EXISTS) return e;
    struct addprops_ctx c = { s, id, 0 };
    e = vfs_dir_prop_list(s, view, dir, 1 /*effective*/, addprop_cb, &c);
    if (e != VFS_OK) return e;
    return c.failed ? VFS_ERR_DB : VFS_OK;
}

/* Import one host file. props holds "KEY=VALUE" strings (already checked). */
static int import_one(vfs_store *s, const char *host_path, const char *name,
                      const cli_strlist *props, const char **intos, int nintos) {
    vfs_object_id id;
    vfs_error rc = vfs_object_id_generate(&id);
    if (rc != VFS_OK) return cli_perror(s, rc, "object import");

    int64_t size = 0, mt = 0;
    int mode = 0644;
    char  checksum_hex[65];
    unsigned char checksum_state[128];
    size_t checksum_state_len = 0;
    rc = vfs_content_import_host(s, host_path, &id, &size, &mode, &mt,
                                 checksum_hex, checksum_state, &checksum_state_len);
    if (rc != VFS_OK) return cli_perror(s, rc, "object import");

    int64_t now = vfs_now_ns();
    if (!mt) mt = now;
    rc = vfs_object_insert_existing(s, &id, "file", name, mode, size,
                                    (int)getuid(), (int)getgid(),
                                    checksum_hex, checksum_state, checksum_state_len,
                                    now, mt, now, host_path);
    if (rc != VFS_OK) {
        vfs_content_unlink(s, &id);
        return cli_perror(s, rc, "object import");
    }

    int failed = 0;
    for (int i = 0; i < props->n; i++) {
        char *kv = strdup(props->v[i]);
        if (!kv) { fprintf(stderr, "vfs: out of memory\n"); failed = 1; break; }
        char *eq = strchr(kv, '=');
        *eq = '\0';
        rc = vfs_object_prop_add(s, &id, kv, eq + 1);
        if (rc != VFS_OK) {
            fprintf(stderr, "vfs: --prop %s: %s (%s)\n", props->v[i],
                    vfs_error_str(rc), vfs_store_last_error(s));
            failed = 1;
        }
        free(kv);
    }

    for (int i = 0; i < nintos; i++) {
        char view[128];
        const char *dir = NULL;
        if (split_view_dir(intos[i], view, sizeof view, &dir) != 0) {
            fprintf(stderr, "vfs: --into expects VIEW:DIR (got '%s')\n", intos[i]);
            continue;
        }
        rc = assign_dir_props(s, &id, view, dir);
        if (rc != VFS_OK)
            fprintf(stderr, "vfs: --into %s: %s (%s)\n",
                    intos[i], vfs_error_str(rc), vfs_store_last_error(s));
        else
            printf("  -> %s:%s (gained dir properties)\n", view, dir);
    }
    printf("%s  imported from %s as '%s'\n", id.hex, host_path, name);
    return failed;
}

/* object import HOST_PATH... [--name NAME] [--prop KEY=VALUE]... [--into V:D]...
 * HOST_PATH and the --prop value may each be @FILE (one entry per line). */
static int sub_import(int argc, char **argv, vfs_store *s) {
    const char *name_flag = cli_take_flag(&argc, argv, "--name", 0);
    const char *intos[16] = { NULL };
    int nintos = 0;
    for (;;) {
        const char *t = cli_take_flag(&argc, argv, "--into", 0);
        if (!t) break;
        if (nintos >= 16) {
            fprintf(stderr, "vfs: too many --into flags (max 16)\n");
            return 2;
        }
        intos[nintos++] = t;
    }

    cli_strlist props = { 0 }, paths = { 0 };
    int ret = 2;

    /* --prop KEY=VALUE | @FILE (repeatable). Everything is validated before
     * anything is imported, so a bad flag or list imports nothing. */
    for (;;) {
        const char *t = cli_take_flag(&argc, argv, "--prop", 0);
        if (!t) break;
        if (cli_add_arg_or_file(&props, t, "attribute") != 0) goto out;
    }
    for (int i = 0; i < props.n; i++) {
        const char *kv = props.v[i];
        const char *eq = strchr(kv, '=');
        if (!eq || eq == kv) {
            fprintf(stderr, "vfs: --prop expects KEY=VALUE (got '%s')\n", kv);
            goto out;
        }
        if (vfs_prop_key_reserved(kv)) {
            fprintf(stderr, "vfs: '%.*s' is a reserved key and cannot be set\n",
                    (int)(eq - kv), kv);
            goto out;
        }
    }

    if (argc < 4) { ret = usage(); goto out; }
    for (int i = 3; i < argc; i++)
        if (cli_add_arg_or_file(&paths, argv[i], "file") != 0) goto out;
    if (name_flag && paths.n > 1) {
        fprintf(stderr, "vfs: --name can only be used when importing one file\n");
        goto out;
    }
    for (int i = 0; i < paths.n; i++) {
        if (access(paths.v[i], R_OK) != 0) {
            fprintf(stderr, "vfs: cannot read '%s'%s\n", paths.v[i],
                    paths.n > 1 ? " (nothing imported)" : "");
            ret = 1; goto out;
        }
    }

    ret = 0;
    for (int i = 0; i < paths.n; i++) {
        const char *name = name_flag ? name_flag : basename_of(paths.v[i]);
        if (import_one(s, paths.v[i], name, &props, intos, nintos)) ret = 1;
    }
out:
    cli_strlist_free(&props);
    cli_strlist_free(&paths);
    return ret;
}

static int show_one(vfs_store *s, const char *arg) {
    vfs_object_id id;
    if (cli_resolve_object(s, arg, &id)) return 1;
    vfs_object_info info;
    vfs_error rc = vfs_object_get(s, &id, &info);
    if (rc != VFS_OK) return cli_perror(s, rc, "object show");
    printf("object %s\n", info.id.hex);
    printf("  name:        %s\n", info.name[0] ? info.name : "-");
    printf("  kind:        %s\n", info.kind);
    printf("  size:        %lld\n", (long long)info.size);
    printf("  mode:        %04o\n", info.mode);
    printf("  uid:         %s",  info.uid >= 0 ? "" : "-\n");
    if (info.uid >= 0) printf("%d\n", info.uid);
    printf("  gid:         %s",  info.gid >= 0 ? "" : "-\n");
    if (info.gid >= 0) printf("%d\n", info.gid);
    printf("  source_path: %s\n", info.source_path ? info.source_path : "-");
    printf("  checksum:    %s%s\n",
           info.checksum ? info.checksum : "-",
           info.has_checksum_state ? " (resumable)" : "");
    printf("  ctime_ns:    %lld\n", (long long)info.ctime_ns);
    printf("  mtime_ns:    %lld\n", (long long)info.mtime_ns);
    return 0;
}

static int sub_show(int argc, char **argv, vfs_store *s) {
    if (argc < 4) return usage();
    int rc = 0;
    for (int i = 3; i < argc; i++)
        if (show_one(s, argv[i])) rc = 1;
    return rc;
}

static int sub_name(int argc, char **argv, vfs_store *s) {
    if (argc != 4 && argc != 5) return usage();
    vfs_object_id id;
    if (cli_resolve_object(s, argv[3], &id)) return 1;
    if (argc == 4) {
        vfs_object_info info;
        vfs_error rc = vfs_object_get(s, &id, &info);
        if (rc != VFS_OK) return cli_perror(s, rc, "object name");
        printf("%s\n", info.name);
        return 0;
    }
    vfs_error rc = vfs_object_set_name(s, &id, argv[4]);
    if (rc != VFS_OK) return cli_perror(s, rc, "object name");
    printf("%s renamed to '%s'\n", id.hex, argv[4]);
    return 0;
}

struct copyprops_ctx { vfs_store *s; const vfs_object_id *dst; int failed; };
static void copyprop_cb(const vfs_prop_row *p, void *ud) {
    struct copyprops_ctx *c = ud;
    /* Reserved pairs (the directory identity) are not copied: the copy is
     * placed only in the destination directory, not beside the original. */
    if (vfs_prop_key_reserved(p->key)) return;
    if (vfs_object_prop_add(c->s, c->dst, p->key, p->value) != VFS_OK) c->failed++;
}

/* D4 copy: duplicate content into a new object, keep the source's (user)
 * properties, and additionally gain VIEW:DIR's effective property pairs. */
static int copy_one(vfs_store *s, const char *arg, const char *view, const char *dir) {
    vfs_object_id src;
    if (cli_resolve_object(s, arg, &src)) return 1;

    vfs_object_info info;
    vfs_error rc = vfs_object_get(s, &src, &info);
    if (rc != VFS_OK) return cli_perror(s, rc, "object copy");
    if (strcmp(info.kind, "file") != 0) {
        fprintf(stderr, "vfs: object copy only supports file objects\n");
        return 1;
    }
    char srcpath[VFS_PATH_MAX];
    rc = vfs_content_path(s, &src, srcpath, sizeof srcpath);
    if (rc != VFS_OK) return cli_perror(s, rc, "object copy");

    char name[VFS_NAME_MAX + 1];
    snprintf(name, sizeof name, "%s", info.name);

    vfs_object_id dst;
    rc = vfs_object_id_generate(&dst);
    if (rc != VFS_OK) return cli_perror(s, rc, "object copy");
    int64_t size = 0, mt = 0; int mode = info.mode;
    char cs_hex[65]; unsigned char cs_state[128]; size_t cs_len = 0;
    rc = vfs_content_import_host(s, srcpath, &dst, &size, &mode, &mt,
                                 cs_hex, cs_state, &cs_len);
    if (rc != VFS_OK) return cli_perror(s, rc, "object copy");
    int64_t now = vfs_now_ns();
    if (!mt) mt = now;
    rc = vfs_object_insert_existing(s, &dst, "file", name, mode, size,
                                    (int)getuid(), (int)getgid(),
                                    cs_hex, cs_state, cs_len, now, mt, now,
                                    info.source_path);
    if (rc != VFS_OK) { vfs_content_unlink(s, &dst); return cli_perror(s, rc, "object copy"); }

    /* Keep the source's properties... */
    struct copyprops_ctx cc = { s, &dst, 0 };
    rc = vfs_object_prop_list(s, &src, copyprop_cb, &cc);
    if (rc != VFS_OK) return cli_perror(s, rc, "object copy");

    /* ...and gain the destination directory's effective pairs. */
    rc = assign_dir_props(s, &dst, view, dir);
    if (rc != VFS_OK) return cli_perror(s, rc, "object copy");
    printf("%s  copied from %s into %s:%s\n", dst.hex, src.hex, view, dir);
    return 0;
}

/* object copy ID... VIEW:DIR -- the destination is the last argument. */
static int sub_copy(int argc, char **argv, vfs_store *s) {
    if (argc < 5) return usage();
    char view[128];
    const char *dir = NULL;
    if (split_view_dir(argv[argc - 1], view, sizeof view, &dir) != 0) return usage();
    int rc = 0;
    for (int i = 3; i < argc - 1; i++)
        if (copy_one(s, argv[i], view, dir)) rc = 1;
    return rc;
}

static int sub_id(int argc, char **argv, vfs_store *s) {
    if (argc != 5) return usage();
    const char *view = argv[3];
    const char *path = argv[4];
    vfs_canon_path cp;
    vfs_error rc = vfs_path_canonicalize(path, &cp);
    if (rc != VFS_OK) return cli_perror(s, rc, "object id");
    if (cp.is_root) {
        fprintf(stderr, "vfs: %s:%s is a directory\n", view, path);
        return 1;
    }
    const char *parent = cp.parent[0] ? cp.parent : "/";
    vfs_object_id id;
    rc = vfs_dir_member_by_name(s, view, parent, cp.name, &id);
    if (rc == VFS_ERR_NOTFOUND) {
        fprintf(stderr, "vfs: no file %s:%s\n", view, path);
        return 1;
    }
    if (rc == VFS_ERR_AMBIGUOUS) {
        fprintf(stderr, "vfs: %s:%s is ambiguous (multiple matches)\n", view, path);
        return 1;
    }
    if (rc != VFS_OK) return cli_perror(s, rc, "object id");
    printf("%s\n", id.hex);
    return 0;
}

static int sub_list(int argc, char **argv, vfs_store *s) {
    const char *orphaned = cli_take_flag(&argc, argv, "--orphaned", 1);
    if (argc != 3) return usage();
    vfs_error rc = orphaned
        ? vfs_object_list_orphans(s, print_object_info, NULL)
        : vfs_object_list(s, print_object_info, NULL);
    if (rc != VFS_OK) return cli_perror(s, rc, "object list");
    return 0;
}

struct orphan_delete_ctx { vfs_store *store; int dry_run; int deleted; int failed; };

static void orphan_delete_cb(const vfs_object_info *o, void *ud) {
    struct orphan_delete_ctx *c = ud;
    if (c->dry_run) {
        printf("would delete %s  (%s)\n", o->id.hex, o->name[0] ? o->name : "-");
        c->deleted++;
        return;
    }
    vfs_error rc = vfs_object_delete(c->store, &o->id);
    if (rc == VFS_OK) { printf("deleted %s\n", o->id.hex); c->deleted++; }
    else {
        fprintf(stderr, "vfs: failed to delete %s: %s (%s)\n",
                o->id.hex, vfs_error_str(rc), vfs_store_last_error(c->store));
        c->failed++;
    }
}

static int sub_delete(int argc, char **argv, vfs_store *s) {
    const char *orphaned = cli_take_flag(&argc, argv, "--orphaned", 1);
    const char *dry_run  = cli_take_flag(&argc, argv, "--dry-run",  1);

    if (orphaned) {
        if (argc != 3) {
            fprintf(stderr, "vfs: object delete --orphaned takes no id\n");
            return 2;
        }
        struct orphan_delete_ctx c = { .store = s, .dry_run = dry_run != NULL };
        vfs_error rc = vfs_object_list_orphans(s, orphan_delete_cb, &c);
        if (rc != VFS_OK) return cli_perror(s, rc, "object delete --orphaned");
        printf("%s %d orphan(s)%s\n", c.dry_run ? "would delete" : "deleted",
               c.deleted, c.failed ? " (with failures)" : "");
        return c.failed ? 1 : 0;
    }
    if (dry_run) {
        fprintf(stderr, "vfs: --dry-run only applies with --orphaned\n");
        return 2;
    }
    if (argc < 4) return usage();
    /* Resolve every id first, so a typo in the list deletes nothing. */
    int n = argc - 3;
    vfs_object_id *ids = malloc((size_t)n * sizeof *ids);
    if (!ids) { fprintf(stderr, "vfs: out of memory\n"); return 1; }
    int bad = 0;
    for (int i = 0; i < n; i++)
        if (cli_resolve_object(s, argv[3 + i], &ids[i])) bad = 1;
    if (bad) {
        if (n > 1) fprintf(stderr, "vfs: nothing deleted\n");
        free(ids);
        return 1;
    }
    int ret = 0;
    for (int i = 0; i < n; i++) {
        vfs_error rc = vfs_object_delete(s, &ids[i]);
        if (rc == VFS_ERR_NOTFOUND) continue;      /* listed twice */
        if (rc != VFS_OK) { ret = cli_perror(s, rc, "object delete"); continue; }
        printf("Deleted object %s\n", ids[i].hex);
    }
    free(ids);
    return ret;
}

int cmd_object(int argc, char **argv) {
    if (argc < 3) return usage();
    const char *sub = argv[2];
    if (cli_is_help_request(sub)) { print_usage(stdout); return 0; }

    int rc_open = 0;
    vfs_store *s = cli_open_store(&argc, argv, &rc_open);
    if (!s) return rc_open;

    int rc;
    /* "@FILE" stands for the object ids listed in FILE wherever a list of
     * ids is accepted. */
    if (!strcmp(sub, "show") || !strcmp(sub, "delete") || !strcmp(sub, "copy")) {
        if (cli_expand_id_files(&argc, &argv, 3) != 0) {
            vfs_store_close(s);
            return 2;
        }
    }
    if      (!strcmp(sub, "import")) rc = sub_import(argc, argv, s);
    else if (!strcmp(sub, "show"))   rc = sub_show  (argc, argv, s);
    else if (!strcmp(sub, "name"))   rc = sub_name  (argc, argv, s);
    else if (!strcmp(sub, "copy"))   rc = sub_copy  (argc, argv, s);
    else if (!strcmp(sub, "id"))     rc = sub_id    (argc, argv, s);
    else if (!strcmp(sub, "list"))   rc = sub_list  (argc, argv, s);
    else if (!strcmp(sub, "delete")) rc = sub_delete(argc, argv, s);
    else { vfs_store_close(s); return usage(); }

    vfs_store_close(s);
    return rc;
}
