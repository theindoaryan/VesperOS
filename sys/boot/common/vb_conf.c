// SPDX-License-Identifier: BSD-3-Clause
#include "vb.h"
#include "../../kernel/rcconf.h"

static rc_conf_t rc;

void vb_conf_defaults(vb_config_t *c) {
    memset(c, 0, sizeof *c);
    c->timeout = 5; c->def = 0; c->n = 1;
    k_strcpy(c->e[0].title, "VesperOS 1 Aether");
    k_strcpy(c->e[0].kernel, "/BOOT/vesperkrnl/vesperkrnl");
}

static int num(const char *v, int dflt) {
    int neg = 0, x = 0;
    if (*v == '-') { neg = 1; v++; }
    if (!*v) return dflt;
    for (; *v; v++) { if (*v < '0' || *v > '9') return dflt; x = x * 10 + (*v - '0'); if (x > 100000) return dflt; }
    return neg ? -x : x;
}

// timeout="5"        seconds before the default entry boots, -1 waits for a key
// default="1"        which entry (1 = the first)
// entry1_title="..." entry1_kernel="/BOOT/vesperkrnl/vesperkrnl" entry1_args="..."
int vb_conf_parse(vb_config_t *c, const char *text) {
    vb_config_t out;
    memset(&out, 0, sizeof out);
    out.timeout = 5;
    rc_parse(&rc, text, NULL);
    const rc_entry_t *e;
    if ((e = rc_find(&rc, "timeout"))) out.timeout = num(e->val, 5);
    int def = 1;
    if ((e = rc_find(&rc, "default"))) def = num(e->val, 1);
    for (int i = 1; i <= VB_MAX_ENTRIES; i++) {
        char key[24] = "entryN_kernel";
        key[5] = (char)('0' + i);
        const rc_entry_t *k = rc_find(&rc, key);
        if (!k || !k->val[0]) continue;
        vb_entry_t *en = &out.e[out.n];
        k_strcpy(en->kernel, k->val);
        k_strcpy(key + 6, "_title");
        const rc_entry_t *t = rc_find(&rc, key);
        k_strcpy(en->title, t && t->val[0] ? t->val : k->val);
        k_strcpy(key + 6, "_args");
        const rc_entry_t *a = rc_find(&rc, key);
        if (a) k_strcpy(en->args, a->val);
        k_strcpy(key + 6, "_modules");
        const rc_entry_t *m = rc_find(&rc, key);
        if (m) en->modules = rc_bool(m->val) == 1;
        if (i == def) out.def = out.n;
        out.n++;
    }
    for (int i = 1; i <= VB_MAX_MODULES; i++) {                // module_M="name=/path/in/the/boot/volume"
        char key[16] = "module_N";
        key[7] = (char)('0' + i);
        const rc_entry_t *mo = rc_find(&rc, key);
        if (!mo) continue;
        const char *eq = mo->val; while (*eq && *eq != '=') eq++;
        if (*eq != '=' || eq == mo->val || eq - mo->val >= (int)sizeof out.mod_name[0] || !eq[1]) continue;
        k_memcpy(out.mod_name[out.nmods], mo->val, (size_t)(eq - mo->val)); out.mod_name[out.nmods][eq - mo->val] = 0;
        k_strcpy(out.mod_path[out.nmods], eq + 1);
        out.nmods++;
    }
    if (out.n == 0) return 0;                          // nothing usable: the caller keeps its defaults
    *c = out;
    return out.n;
}
