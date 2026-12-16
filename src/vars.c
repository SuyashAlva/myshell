/* vars.c - local (unexported) shell variables plus the environment. */
#include "vars.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

typedef struct Var {
    char *name;
    char *value;
    struct Var *next;
} Var;

static Var *locals;

static Var **find_local(const char *name) {
    Var **pp = &locals;
    while (*pp && strcmp((*pp)->name, name) != 0)
        pp = &(*pp)->next;
    return pp;
}

static void remove_local(const char *name) {
    Var **pp = find_local(name);
    if (*pp) {
        Var *v = *pp;
        *pp = v->next;
        free(v->name);
        free(v->value);
        free(v);
    }
}

const char *var_get(const char *name) {
    Var **pp = find_local(name);
    if (*pp)
        return (*pp)->value;
    return getenv(name);
}

void var_set(const char *name, const char *value) {
    if (getenv(name)) {
        setenv(name, value, 1);
        return;
    }
    Var **pp = find_local(name);
    if (*pp) {
        free((*pp)->value);
        (*pp)->value = xstrdup(value);
        return;
    }
    Var *v = xmalloc(sizeof(Var));
    v->name = xstrdup(name);
    v->value = xstrdup(value);
    v->next = NULL;
    *pp = v;
}

int var_export(const char *name, const char *value) {
    if (value) {
        remove_local(name); /* a stale local copy would shadow it */
        return setenv(name, value, 1);
    }
    Var **pp = find_local(name);
    if (*pp) {
        int r = setenv(name, (*pp)->value, 1);
        remove_local(name);
        return r;
    }
    return 0; /* `export NAME` of an unset name: nothing to export yet */
}

void var_unset(const char *name) {
    remove_local(name);
    unsetenv(name);
}

void vars_free(void) {
    while (locals)
        remove_local(locals->name);
}
