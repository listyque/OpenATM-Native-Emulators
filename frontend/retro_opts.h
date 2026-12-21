#ifndef OPENATM_RETRO_OPTS_H
#define OPENATM_RETRO_OPTS_H

#include "libretro.h"
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RETRO_MAX_OPTS = 192, RETRO_MAX_CHOICES = 48 };

struct retro_core_opt {
    char key[96];
    char val[96];
    char desc[96];
    char choices[RETRO_MAX_CHOICES][64];
    int choice_count;
    int choice_idx;
};

struct retro_opt_store {
    struct retro_core_opt items[RETRO_MAX_OPTS];
    int count;
    bool updated;
    char path[512];
};

static inline char *retro_trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
        s[n - 1] = '\0';
        ++s;
    }
    return s;
}

static inline struct retro_core_opt *retro_opt_find(struct retro_opt_store *s, const char *key)
{
    if (!key) return NULL;
    for (int i = 0; i < s->count; ++i) {
        if (strcmp(s->items[i].key, key) == 0) return &s->items[i];
    }
    return NULL;
}

static inline struct retro_core_opt *retro_opt_upsert(struct retro_opt_store *s, const char *key, const char *val)
{
    if (!key || !*key) return NULL;
    struct retro_core_opt *o = retro_opt_find(s, key);
    if (!o) {
        if (s->count >= RETRO_MAX_OPTS) return NULL;
        o = &s->items[s->count++];
        memset(o, 0, sizeof(*o));
        snprintf(o->key, sizeof(o->key), "%s", key);
        snprintf(o->desc, sizeof(o->desc), "%s", key);
    }
    if (val) {
        snprintf(o->val, sizeof(o->val), "%s", val);
        for (int i = 0; i < o->choice_count; ++i) {
            if (strcmp(o->choices[i], o->val) == 0) { o->choice_idx = i; break; }
        }
    }
    return o;
}

static inline void retro_opt_load_file(struct retro_opt_store *s, const char *path)
{
    if (!path || !*path) return;
    snprintf(s->path, sizeof(s->path), "%s", path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = retro_trim(line);
        char *v = retro_trim(eq + 1);
        if (*k && k[0] != '#') retro_opt_upsert(s, k, v);
    }
    fclose(f);
}

static inline bool retro_opt_save_file(const struct retro_opt_store *s, const char *path)
{
    const char *target = (path && *path) ? path : s->path;
    if (!target || !*target) return false;
    char tmp[528];
    snprintf(tmp, sizeof(tmp), "%s.tmp", target);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    bool ok = true;
    for (int i = 0; i < s->count && ok; ++i)
        ok = fprintf(f, "%s = \"%s\"\n", s->items[i].key, s->items[i].val) >= 0;
    if (fclose(f) != 0 || !ok) { remove(tmp); return false; }
    if (rename(tmp, target) != 0) { remove(tmp); return false; }
    return true;
}

static inline void retro_opt_register_v1(struct retro_opt_store *s, const struct retro_variable *vars)
{
    if (!vars) return;
    for (; vars->key && vars->value; ++vars) {
        struct retro_core_opt *existing = retro_opt_find(s, vars->key);
        const char *semi = strstr(vars->value, "; ");
        const char *opts = semi ? semi + 2 : vars->value;
        char first[64] = {0};
        struct retro_core_opt *o = retro_opt_upsert(s, vars->key, NULL);
        if (!o) continue;
        if (semi && semi > vars->value) {
            size_t dlen = (size_t)(semi - vars->value);
            if (dlen >= sizeof(o->desc)) dlen = sizeof(o->desc) - 1;
            memcpy(o->desc, vars->value, dlen);
            o->desc[dlen] = '\0';
        }
        o->choice_count = 0;
        const char *p = opts;
        while (*p && o->choice_count < RETRO_MAX_CHOICES) {
            const char *bar = strchr(p, '|');
            size_t n = bar ? (size_t)(bar - p) : strlen(p);
            if (n >= sizeof(o->choices[0])) n = sizeof(o->choices[0]) - 1;
            memcpy(o->choices[o->choice_count], p, n);
            o->choices[o->choice_count][n] = '\0';
            if (o->choice_count == 0) snprintf(first, sizeof(first), "%s", o->choices[0]);
            ++o->choice_count;
            if (!bar) break;
            p = bar + 1;
        }
        if (!existing && first[0]) snprintf(o->val, sizeof(o->val), "%s", first);
        for (int i = 0; i < o->choice_count; ++i) {
            if (strcmp(o->choices[i], o->val) == 0) { o->choice_idx = i; break; }
        }
    }
}

static inline void retro_opt_register_definitions(struct retro_opt_store *s,
                                                   const struct retro_core_option_definition *d)
{
    if (!d) return;
    for (; d->key; ++d) {
        struct retro_core_opt *o = retro_opt_upsert(s, d->key, NULL);
        if (!o) continue;
        snprintf(o->desc, sizeof(o->desc), "%s", d->desc ? d->desc : d->key);
        o->choice_count = 0;
        for (int i = 0; i < RETRO_NUM_CORE_OPTION_VALUES_MAX && i < RETRO_MAX_CHOICES && d->values[i].value; ++i)
            snprintf(o->choices[o->choice_count++], sizeof(o->choices[0]), "%s", d->values[i].value);
        const char *def = d->default_value ? d->default_value : (o->choice_count ? o->choices[0] : "");
        if (!o->val[0]) snprintf(o->val, sizeof(o->val), "%s", def);
        for (int i = 0; i < o->choice_count; ++i)
            if (!strcmp(o->choices[i], o->val)) { o->choice_idx = i; break; }
    }
}

static inline void retro_opt_register_v2(struct retro_opt_store *s, const struct retro_core_options_v2 *v2)
{
    if (!v2 || !v2->definitions) return;
    for (const struct retro_core_option_v2_definition *d = v2->definitions; d->key; ++d) {
        struct retro_core_opt *existing = retro_opt_find(s, d->key);
        struct retro_core_opt *o = retro_opt_upsert(s, d->key, NULL);
        if (!o) continue;
        const char *label = d->desc_categorized && *d->desc_categorized ? d->desc_categorized : d->desc;
        if (label && *label) snprintf(o->desc, sizeof(o->desc), "%s", label);
        o->choice_count = 0;
        for (int i = 0; i < RETRO_NUM_CORE_OPTION_VALUES_MAX && i < RETRO_MAX_CHOICES && d->values[i].value; ++i)
            snprintf(o->choices[o->choice_count++], sizeof(o->choices[0]), "%s", d->values[i].value);
        const char *defv = d->default_value ? d->default_value : (o->choice_count ? o->choices[0] : "");
        if (!existing && *defv) snprintf(o->val, sizeof(o->val), "%s", defv);
        for (int i = 0; i < o->choice_count; ++i) {
            if (strcmp(o->choices[i], o->val) == 0) { o->choice_idx = i; break; }
        }
    }
}

static inline void retro_opt_cycle(struct retro_opt_store *s, struct retro_core_opt *o, int dir)
{
    if (!o || o->choice_count <= 0) return;
    o->choice_idx = (o->choice_idx + dir + o->choice_count) % o->choice_count;
    snprintf(o->val, sizeof(o->val), "%s", o->choices[o->choice_idx]);
    s->updated = true;
}

#endif
