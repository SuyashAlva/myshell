/* complete.c - command and path completion. */
#include "complete.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "builtins.h"
#include "vars.h"

#define WORD_BREAKS " \t|;&<>"
#define ESCAPE_CHARS " \t\\'\"()&;|<>$`*?[]!#{}"

static int has_prefix(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static void add_if_prefix(StrVec *out, const char *cand, const char *prefix) {
    if (has_prefix(cand, prefix))
        sv_push(out, xstrdup(cand));
}

static void complete_commands(const char *prefix, StrVec *out) {
    const char *name;
    for (int i = 0; (name = builtin_name_at(i)) != NULL; i++)
        add_if_prefix(out, name, prefix);
    for (int i = 0; (name = alias_name_at(i)) != NULL; i++)
        add_if_prefix(out, name, prefix);

    const char *path = var_get("PATH");
    if (!path)
        return;
    char *copy = xstrdup(path);
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir;
         dir = strtok_r(NULL, ":", &save)) {
        DIR *d = opendir(dir);
        if (!d)
            continue;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.' || !has_prefix(e->d_name, prefix))
                continue;
            StrBuf full;
            sb_init(&full);
            sb_puts(&full, dir);
            sb_putc(&full, '/');
            sb_puts(&full, e->d_name);
            struct stat st;
            if (stat(full.data, &st) == 0 && S_ISREG(st.st_mode) &&
                access(full.data, X_OK) == 0)
                sv_push(out, xstrdup(e->d_name));
            sb_free(&full);
        }
        closedir(d);
    }
    free(copy);
}

static void complete_files(const char *word, StrVec *out) {
    const char *slash = strrchr(word, '/');
    char *dirpart = slash ? xstrndup(word, (size_t)(slash - word + 1)) : xstrdup("");
    const char *base = slash ? slash + 1 : word;

    /* Directory to scan, with a leading ~ expanded. */
    StrBuf scan;
    sb_init(&scan);
    if (dirpart[0] == '~' && (dirpart[1] == '/' || dirpart[1] == '\0')) {
        const char *home = var_get("HOME");
        sb_puts(&scan, home ? home : "");
        sb_puts(&scan, dirpart + 1);
    } else {
        sb_puts(&scan, dirpart[0] ? dirpart : "./");
    }

    DIR *d = opendir(scan.data);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
                continue;
            if (e->d_name[0] == '.' && base[0] != '.')
                continue;
            if (!has_prefix(e->d_name, base))
                continue;
            StrBuf full;
            sb_init(&full);
            sb_puts(&full, scan.data);
            if (scan.len && scan.data[scan.len - 1] != '/')
                sb_putc(&full, '/');
            sb_puts(&full, e->d_name);
            struct stat st;
            int is_dir = stat(full.data, &st) == 0 && S_ISDIR(st.st_mode);
            sb_free(&full);

            StrBuf cand;
            sb_init(&cand);
            sb_puts(&cand, dirpart);
            sb_puts(&cand, e->d_name);
            if (is_dir)
                sb_putc(&cand, '/');
            sv_push(out, sb_take(&cand));
            sb_free(&cand);
        }
        closedir(d);
    }
    sb_free(&scan);
    free(dirpart);
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

void complete_candidates(const char *line, size_t pos, size_t *word_start,
                         StrVec *out) {
    /* Walk back to the start of the word (honouring "\ " escapes). */
    size_t ws = pos;
    while (ws > 0) {
        char c = line[ws - 1];
        if (strchr(WORD_BREAKS, c) && !(ws >= 2 && line[ws - 2] == '\\'))
            break;
        ws--;
    }
    *word_start = ws;

    /* Unescape the word for matching. */
    StrBuf word;
    sb_init(&word);
    for (size_t i = ws; i < pos; i++) {
        if (line[i] == '\\' && i + 1 < pos)
            i++;
        else if ((line[i] == '"' || line[i] == '\'') && i == ws)
            continue;
        sb_putc(&word, line[i]);
    }

    /* Command position: preceded only by blanks after |, ;, & or start. */
    size_t k = ws;
    while (k > 0 && (line[k - 1] == ' ' || line[k - 1] == '\t'))
        k--;
    int cmdpos = (k == 0 || strchr("|;&", line[k - 1]) != NULL);

    sv_init(out);
    if (cmdpos && !strchr(word.data, '/'))
        complete_commands(word.data, out);
    else
        complete_files(word.data, out);
    sb_free(&word);

    if (out->len > 1) {
        qsort(out->items, out->len, sizeof(char *), cmp_str);
        size_t w = 1;
        for (size_t r = 1; r < out->len; r++) {
            if (strcmp(out->items[r], out->items[w - 1]) == 0)
                free(out->items[r]);
            else
                out->items[w++] = out->items[r];
        }
        out->len = w;
        out->items[w] = NULL;
    }
}

char *complete_escape(const char *word) {
    StrBuf sb;
    sb_init(&sb);
    for (const char *p = word; *p; p++) {
        if (strchr(ESCAPE_CHARS, *p))
            sb_putc(&sb, '\\');
        sb_putc(&sb, *p);
    }
    char *r = sb_take(&sb);
    sb_free(&sb);
    return r;
}
