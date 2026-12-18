#define _GNU_SOURCE
#include "gdb_internal.h"

#include <ctype.h>

static int is_ident_start(int c) { return isalpha(c) || c == '_'; }
static int is_ident_char(int c) { return isalnum(c) || c == '_'; }

static void lex_push(lexer_t *lx, tok_t t) {
    if (lx->n == lx->cap) {
        int nc = lx->cap ? lx->cap * 2 : 32;
        tok_t *nt = realloc(lx->toks, (size_t)nc * sizeof(tok_t));
        if (!nt) { lx->had_err = 1; snprintf(lx->err, sizeof lx->err, "out of memory"); return; }
        lx->toks = nt;
        lx->cap = nc;
    }
    lx->toks[lx->n++] = t;
}

static void lex_err(lexer_t *lx, const char *msg) {
    if (!lx->had_err) {
        lx->had_err = 1;
        snprintf(lx->err, sizeof lx->err, "%s", msg);
    }
}

int gdb_lex(const char *input, lexer_t *lx) {
    memset(lx, 0, sizeof *lx);
    const char *p = input;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') p++;
            continue;
        }
        if (p[0] == '-' && p[1] == '-') {
            while (*p && *p != '\n') p++;
            continue;
        }
        tok_t t;
        memset(&t, 0, sizeof t);
        unsigned char c = (unsigned char)*p;
        if (is_ident_start(c)) {
            size_t o = 0;
            while (is_ident_char((unsigned char)*p) && o + 1 < sizeof t.text) t.text[o++] = *p++;
            t.text[o] = 0;
            t.kind = T_IDENT;
            lex_push(lx, t);
            continue;
        }
        if (isdigit(c) || (c == '-' && isdigit((unsigned char)p[1]))) {
            /* a '-' directly after an identifier, number, ')' or ']' is an
             * operator; here it only reaches us in prefix position */
            const char *q = p + (c == '-');
            char *end = NULL;
            long long v = strtoll(q, &end, 10);
            if (!end || end == q || (end && *end == '.')) {
                lex_err(lx, "invalid number");
                break;
            }
            t.kind = T_INT;
            t.num = v;
            snprintf(t.text, sizeof t.text, "%.*s", (int)(end - p), p);
            p = end;
            lex_push(lx, t);
            continue;
        }
        if (c == '\'' || c == '"') {
            char q = (char)c;
            p++;
            size_t o = 0;
            int closed = 0;
            while (*p) {
                if (*p == '\\' && p[1]) {
                    p++;
                    char x = *p++;
                    if (o + 1 >= sizeof t.text) { lex_err(lx, "string literal too long"); break; }
                    t.text[o++] = x == 'n' ? '\n' : x == 't' ? '\t' : x;
                } else if (*p == q) {
                    p++;
                    closed = 1;
                    break;
                } else {
                    if (o + 1 >= sizeof t.text) { lex_err(lx, "string literal too long"); break; }
                    t.text[o++] = *p++;
                }
            }
            if (lx->had_err) break;
            if (!closed) { lex_err(lx, "unterminated string literal"); break; }
            t.text[o] = 0;
            t.kind = T_STRING;
            lex_push(lx, t);
            continue;
        }
        /* two-character symbols */
        if (p[0] == '-' && p[1] == '>') { t.kind = T_SYM; strcpy(t.text, "->"); p += 2; lex_push(lx, t); continue; }
        if (p[0] == '<' && p[1] == '-') { t.kind = T_SYM; strcpy(t.text, "<-"); p += 2; lex_push(lx, t); continue; }
        if ((p[0] == '<' && p[1] == '>') || (p[0] == '!' && p[1] == '=')) {
            t.kind = T_SYM;
            strcpy(t.text, "<>");
            p += 2;
            lex_push(lx, t);
            continue;
        }
        if ((p[0] == '<' && p[1] == '=') || (p[0] == '>' && p[1] == '=')) {
            t.kind = T_SYM;
            t.text[0] = p[0];
            t.text[1] = '=';
            p += 2;
            lex_push(lx, t);
            continue;
        }
        if (strchr("(){}[],:.;*+-/<>=", (int)c)) {
            t.kind = T_SYM;
            t.text[0] = (char)c;
            p++;
            lex_push(lx, t);
            continue;
        }
        char msg[64];
        snprintf(msg, sizeof msg, "unexpected character '%c'", (char)c);
        lex_err(lx, msg);
        break;
    }
    if (!lx->had_err) {
        tok_t eof;
        memset(&eof, 0, sizeof eof);
        eof.kind = T_EOF;
        lex_push(lx, eof);
    }
    return lx->had_err ? -1 : 0;
}

void gdb_lex_free(lexer_t *lx) {
    free(lx->toks);
    lx->toks = NULL;
    lx->n = lx->cap = 0;
}
