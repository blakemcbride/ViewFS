/* `vfs find --prop KEY[=VALUE] ...` -- objects matching ALL pairs (AND).
 * A bare KEY matches any value of that key. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

static int usage(void) {
    fprintf(stderr,
"Usage: vfs find --prop KEY[=VALUE] [--prop KEY[=VALUE]]...\n"
"  Lists objects whose properties satisfy every --prop pair.\n"
"  A bare KEY (no =VALUE) matches any value of that key.\n"
"  --prop @FILE reads pairs from FILE, one per line (@- = standard input).\n");
    return 2;
}

static void print_object(const vfs_object_info *o, void *ud) {
    (void)ud;
    printf("%s  %-7s  %-24s %10lld\n",
           o->id.hex, o->kind, o->name[0] ? o->name : "-", (long long)o->size);
}

int cmd_find(int argc, char **argv) {
    /* Collect every --prop occurrence (each may be @FILE). */
    cli_strlist specs = { 0 };
    for (;;) {
        const char *p = cli_take_flag(&argc, argv, "--prop", 0);
        if (!p) break;
        if (cli_add_arg_or_file(&specs, p, "attribute") != 0) {
            cli_strlist_free(&specs);
            return 2;
        }
    }
    if (specs.n == 0) return usage();

    int rc_open = 0;
    vfs_store *s = cli_open_store(&argc, argv, &rc_open);
    if (!s) { cli_strlist_free(&specs); return rc_open; }

    if (argc != 2) {
        cli_strlist_free(&specs);
        vfs_store_close(s);
        return usage();
    }

    vfs_prop_pair *pairs = malloc((size_t)specs.n * sizeof *pairs);
    if (!pairs) {
        fprintf(stderr, "vfs: out of memory\n");
        cli_strlist_free(&specs);
        vfs_store_close(s);
        return 1;
    }
    for (int i = 0; i < specs.n; i++) {
        char *eq = strchr(specs.v[i], '=');
        if (eq) { *eq = '\0'; pairs[i].key = specs.v[i]; pairs[i].value = eq + 1; }
        else    { pairs[i].key = specs.v[i]; pairs[i].value = NULL; }
    }

    vfs_error e = vfs_find_by_props(s, pairs, specs.n, print_object, NULL);
    int rc = (e == VFS_OK) ? 0 : cli_perror(s, e, "find");

    free(pairs);
    cli_strlist_free(&specs);
    vfs_store_close(s);
    return rc;
}
