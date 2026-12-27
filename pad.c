#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <ncurses.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_HISTORY 64

typedef struct {
    char **lines;
    size_t count;
    size_t cy, cx;
} Snapshot;

typedef struct {
    char **lines;
    size_t count;
    size_t cap;
    size_t cy, cx;
    size_t top, left;
    int dirty;
    int sel_active;
    size_t sy, sx;
    char *clipboard;
    char filename[512];
    char status[256];

    Snapshot undo_stack[MAX_HISTORY];
    int undo_len;
    Snapshot redo_stack[MAX_HISTORY];
    int redo_len;
} Editor;

enum {
    COL_NORMAL = 1,
    COL_KEYWORD,
    COL_TYPE,
    COL_STRING,
    COL_COMMENT,
    COL_NUMBER,
    COL_FUNC,
    COL_PREPROC
};

static void die(const char *msg) {
    printf("\033[?1002l");
    fflush(stdout);
    endwin();
    perror(msg);
    exit(1);
}

static char *xstrdup(const char *s) {
    size_t len = strlen(s);
    char *p = malloc(len + 1);
    if (!p) die("malloc");
    memcpy(p, s, len + 1);
    return p;
}

static void editor_set_status(Editor *e, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(e->status, sizeof(e->status), fmt, args);
    va_end(args);
}

/* ---------- Undo / Redo ---------- */

static void free_snapshot(Snapshot *s) {
    if (!s->lines) return;
    for (size_t i = 0; i < s->count; i++) free(s->lines[i]);
    free(s->lines);
    s->lines = NULL;
    s->count = 0;
}

static Snapshot take_snapshot(const Editor *e) {
    Snapshot s;
    s.count = e->count;
    s.cy = e->cy;
    s.cx = e->cx;
    s.lines = malloc(e->count * sizeof(char *));
    if (!s.lines) die("malloc");
    for (size_t i = 0; i < e->count; i++) {
        s.lines[i] = xstrdup(e->lines[i]);
    }
    return s;
}

static void ensure_line_cap(Editor *e, size_t need) {
    if (need <= e->cap) return;
    size_t ncap = e->cap ? e->cap * 2 : 64;
    while (ncap < need) ncap *= 2;
    char **nlines = realloc(e->lines, ncap * sizeof(char *));
    if (!nlines) die("realloc");
    e->lines = nlines;
    e->cap = ncap;
}

static void apply_snapshot(Editor *e, const Snapshot *s) {
    for (size_t i = 0; i < e->count; i++) free(e->lines[i]);
    ensure_line_cap(e, s->count);
    for (size_t i = 0; i < s->count; i++) {
        e->lines[i] = xstrdup(s->lines[i]);
    }
    e->count = s->count;
    e->cy = s->cy;
    e->cx = s->cx;
    if (e->cy >= e->count) e->cy = e->count ? e->count - 1 : 0;
    size_t len = strlen(e->lines[e->cy]);
    if (e->cx > len) e->cx = len;
    e->sel_active = 0;
    e->dirty = 1;
}

static void clear_redo(Editor *e) {
    for (int i = 0; i < e->redo_len; i++) free_snapshot(&e->redo_stack[i]);
    e->redo_len = 0;
}

static void push_undo(Editor *e) {
    clear_redo(e);
    if (e->undo_len == MAX_HISTORY) {
        free_snapshot(&e->undo_stack[0]);
        memmove(&e->undo_stack[0], &e->undo_stack[1], (MAX_HISTORY - 1) * sizeof(Snapshot));
        e->undo_len--;
    }
    e->undo_stack[e->undo_len++] = take_snapshot(e);
}

static void do_undo(Editor *e) {
    if (e->undo_len == 0) {
        editor_set_status(e, "Nothing to undo");
        return;
    }
    if (e->redo_len < MAX_HISTORY) {
        e->redo_stack[e->redo_len++] = take_snapshot(e);
    }
    Snapshot s = e->undo_stack[--e->undo_len];
    apply_snapshot(e, &s);
    free_snapshot(&s);
    editor_set_status(e, "Undo");
}

static void do_redo(Editor *e) {
    if (e->redo_len == 0) {
        editor_set_status(e, "Nothing to redo");
        return;
    }
    if (e->undo_len < MAX_HISTORY) {
        e->undo_stack[e->undo_len++] = take_snapshot(e);
    }
    Snapshot s = e->redo_stack[--e->redo_len];
    apply_snapshot(e, &s);
    free_snapshot(&s);
    editor_set_status(e, "Redo");
}

/* ---------- Buffer ops ---------- */

static void insert_line(Editor *e, size_t idx, const char *text) {
    ensure_line_cap(e, e->count + 1);
    memmove(&e->lines[idx + 1], &e->lines[idx], (e->count - idx) * sizeof(char *));
    e->lines[idx] = xstrdup(text);
    e->count++;
}

static void delete_line(Editor *e, size_t idx) {
    free(e->lines[idx]);
    memmove(&e->lines[idx], &e->lines[idx + 1], (e->count - idx - 1) * sizeof(char *));
    e->count--;
}

static void editor_load(Editor *e, const char *path) {
    snprintf(e->filename, sizeof(e->filename), "%s", path);
    FILE *f = fopen(path, "r");
    if (!f) {
        insert_line(e, 0, "");
        return;
    }
    char *buf = NULL;
    size_t cap = 0;
    ssize_t nread;
    while ((nread = getline(&buf, &cap, f)) != -1) {
        while (nread > 0 && (buf[nread - 1] == '\n' || buf[nread - 1] == '\r')) {
            buf[--nread] = '\0';
        }
        insert_line(e, e->count, buf);
    }
    free(buf);
    fclose(f);
    if (e->count == 0) insert_line(e, 0, "");
}

static int editor_save(Editor *e) {
    if (e->filename[0] == '\0') {
        editor_set_status(e, "No filename: run pad <file>");
        return 0;
    }
    FILE *f = fopen(e->filename, "w");
    if (!f) {
        editor_set_status(e, "Save failed!");
        return 0;
    }
    for (size_t i = 0; i < e->count; i++) {
        fputs(e->lines[i], f);
        fputc('\n', f);
    }
    fclose(f);
    e->dirty = 0;
    editor_set_status(e, "Saved %s", e->filename);
    return 1;
}

static int pos_cmp(size_t y1, size_t x1, size_t y2, size_t x2) {
    if (y1 != y2) return (y1 < y2) ? -1 : 1;
    if (x1 != x2) return (x1 < x2) ? -1 : 1;
    return 0;
}

static void get_sel_range(const Editor *e, size_t *y1, size_t *x1, size_t *y2, size_t *x2) {
    if (pos_cmp(e->sy, e->sx, e->cy, e->cx) <= 0) {
        *y1 = e->sy; *x1 = e->sx; *y2 = e->cy; *x2 = e->cx;
    } else {
        *y1 = e->cy; *x1 = e->cx; *y2 = e->sy; *x2 = e->sx;
    }
}

static void start_or_keep_selection(Editor *e) {
    if (!e->sel_active) {
        e->sel_active = 1;
        e->sy = e->cy;
        e->sx = e->cx;
    }
}

static void clear_selection(Editor *e) {
    e->sel_active = 0;
}

static void move_up(Editor *e) {
    if (e->cy > 0) {
        e->cy--;
        size_t len = strlen(e->lines[e->cy]);
        if (e->cx > len) e->cx = len;
    }
}

static void move_down(Editor *e) {
    if (e->cy + 1 < e->count) {
        e->cy++;
        size_t len = strlen(e->lines[e->cy]);
        if (e->cx > len) e->cx = len;
    }
}

static void move_left(Editor *e) {
    if (e->cx > 0) e->cx--;
    else if (e->cy > 0) { e->cy--; e->cx = strlen(e->lines[e->cy]); }
}

static void move_right(Editor *e) {
    size_t len = strlen(e->lines[e->cy]);
    if (e->cx < len) e->cx++;
    else if (e->cy + 1 < e->count) { e->cy++; e->cx = 0; }
}

static void move_home(Editor *e) {
    e->cx = 0;
}

static void move_end(Editor *e) {
    e->cx = strlen(e->lines[e->cy]);
}

static char *copy_selection_str(const Editor *e) {
    size_t y1, x1, y2, x2;
    get_sel_range(e, &y1, &x1, &y2, &x2);
    size_t total = 1;
    if (y1 == y2) {
        size_t len = strlen(e->lines[y1]);
        if (x1 > len) x1 = len;
        if (x2 > len) x2 = len;
        size_t n = (x2 > x1) ? (x2 - x1) : 0;
        char *out = malloc(n + 1);
        if (!out) die("malloc");
        memcpy(out, e->lines[y1] + x1, n);
        out[n] = '\0';
        return out;
    }
    for (size_t y = y1; y <= y2; y++) total += strlen(e->lines[y]) + 1;
    char *out = malloc(total);
    if (!out) die("malloc");
    size_t cur = 0;
    for (size_t y = y1; y <= y2; y++) {
        const char *l = e->lines[y];
        size_t len = strlen(l);
        if (y == y1) {
            size_t s = (x1 < len) ? x1 : len;
            size_t n = len - s;
            memcpy(out + cur, l + s, n);
            cur += n;
            out[cur++] = '\n';
        } else if (y == y2) {
            size_t n = (x2 < len) ? x2 : len;
            memcpy(out + cur, l, n);
            cur += n;
        } else {
            memcpy(out + cur, l, len);
            cur += len;
            out[cur++] = '\n';
        }
    }
    out[cur] = '\0';
    return out;
}

static void delete_selection_raw(Editor *e) {
    if (!e->sel_active) return;
    size_t y1, x1, y2, x2;
    get_sel_range(e, &y1, &x1, &y2, &x2);
    size_t len1 = strlen(e->lines[y1]);
    size_t len2 = strlen(e->lines[y2]);
    if (x1 > len1) x1 = len1;
    if (x2 > len2) x2 = len2;

    if (y1 == y2) {
        if (x2 > x1) {
            memmove(e->lines[y1] + x1, e->lines[y1] + x2, len1 - x2 + 1);
            e->dirty = 1;
        }
    } else {
        char *merged = malloc(x1 + (len2 - x2) + 1);
        if (!merged) die("malloc");
        memcpy(merged, e->lines[y1], x1);
        memcpy(merged + x1, e->lines[y2] + x2, len2 - x2 + 1);
        free(e->lines[y1]);
        e->lines[y1] = merged;
        for (size_t y = y2; y > y1; y--) delete_line(e, y);
        e->dirty = 1;
    }
    e->cy = y1;
    e->cx = x1;
    e->sel_active = 0;
}

static void insert_char_raw(Editor *e, int ch) {
    char *line = e->lines[e->cy];
    size_t len = strlen(line);
    if (e->cx > len) e->cx = len;
    char *nline = realloc(line, len + 2);
    if (!nline) die("realloc");
    memmove(nline + e->cx + 1, nline + e->cx, len - e->cx + 1);
    nline[e->cx] = (char)ch;
    e->lines[e->cy] = nline;
    e->cx++;
    e->dirty = 1;
}

static void insert_newline_raw(Editor *e) {
    char *line = e->lines[e->cy];
    size_t len = strlen(line);
    if (e->cx > len) e->cx = len;
    char *right = xstrdup(line + e->cx);
    line[e->cx] = '\0';
    insert_line(e, e->cy + 1, right);
    free(right);
    e->cy++;
    e->cx = 0;
    e->dirty = 1;
}

static void paste_clipboard(Editor *e) {
    if (!e->clipboard || !e->clipboard[0]) return;
    push_undo(e);
    if (e->sel_active) delete_selection_raw(e);
    const char *p = e->clipboard;
    while (*p) {
        if (*p == '\n') insert_newline_raw(e);
        else insert_char_raw(e, (unsigned char)*p);
        p++;
    }
    editor_set_status(e, "Pasted");
}

static int read_shift_esc_seq(void) {
    nodelay(stdscr, TRUE);
    char seq[16];
    int n = 0;
    int c;
    while (n < (int)sizeof(seq) - 1 && (c = getch()) != ERR) {
        seq[n++] = (char)c;
        if (c == 'A' || c == 'B' || c == 'C' || c == 'D' || c == 'H' || c == 'F' || c == '~') {
            break;
        }
    }
    seq[n] = '\0';
    nodelay(stdscr, FALSE);

    if (strcmp(seq, "[1;2A") == 0) return KEY_SR;
    if (strcmp(seq, "[1;2B") == 0) return KEY_SF;
    if (strcmp(seq, "[1;2C") == 0) return KEY_SRIGHT;
    if (strcmp(seq, "[1;2D") == 0) return KEY_SLEFT;
    if (strcmp(seq, "[1;2H") == 0) return KEY_SHOME;
    if (strcmp(seq, "[1;2F") == 0) return KEY_SEND;
    return 0;
}

/* ---------- Syntax Highlighting ---------- */

static int is_ident_char(int c) {
    return isalnum((unsigned char)c) || c == '_';
}

static int in_word_list(const char *w, size_t len, const char *const *list) {
    for (int i = 0; list[i]; i++) {
        if (strlen(list[i]) == len && strncmp(w, list[i], len) == 0) return 1;
    }
    return 0;
}

static void highlight_line(const char *line, size_t len, unsigned char *colors, int *in_block_comment) {
    static const char *const KEYWORDS[] = {
        "if", "else", "for", "while", "do", "switch", "case", "default",
        "break", "continue", "return", "goto", "sizeof", "typedef",
        "elif", "in", "not", "and", "or", "try", "except", "finally",
        "import", "from", "as", "with", "yield", "lambda", "pass", "raise",
        "true", "false", "NULL", "None", "True", "False", NULL
    };
    static const char *const TYPES[] = {
        "void", "char", "short", "int", "long", "float", "double",
        "signed", "unsigned", "static", "const", "volatile", "extern",
        "struct", "enum", "union", "size_t", "ssize_t", "FILE", "bool",
        "def", "class", "function", "var", "let", "async", "await", NULL
    };

    memset(colors, COL_NORMAL, len);
    size_t i = 0;

    if (*in_block_comment) {
        while (i < len) {
            colors[i] = COL_COMMENT;
            if (line[i] == '*' && i + 1 < len && line[i + 1] == '/') {
                colors[i + 1] = COL_COMMENT;
                i += 2;
                *in_block_comment = 0;
                break;
            }
            i++;
        }
    }

    size_t lead = 0;
    while (lead < len && (line[lead] == ' ' || line[lead] == '\t')) lead++;
    if (!*in_block_comment && i == 0 && lead < len && line[lead] == '#') {
        unsigned char c = (lead + 1 < len && isalpha((unsigned char)line[lead + 1])) ? COL_PREPROC : COL_COMMENT;
        for (size_t k = lead; k < len; k++) colors[k] = c;
        return;
    }

    while (i < len) {
        if (line[i] == '/' && i + 1 < len && line[i + 1] == '/') {
            for (size_t k = i; k < len; k++) colors[k] = COL_COMMENT;
            return;
        }
        if (line[i] == '/' && i + 1 < len && line[i + 1] == '*') {
            *in_block_comment = 1;
            colors[i] = COL_COMMENT;
            colors[i + 1] = COL_COMMENT;
            i += 2;
            while (i < len) {
                colors[i] = COL_COMMENT;
                if (line[i] == '*' && i + 1 < len && line[i + 1] == '/') {
                    colors[i + 1] = COL_COMMENT;
                    i += 2;
                    *in_block_comment = 0;
                    break;
                }
                i++;
            }
            continue;
        }
        if (line[i] == '"' || line[i] == '\'') {
            char q = line[i];
            colors[i++] = COL_STRING;
            while (i < len) {
                colors[i] = COL_STRING;
                if (line[i] == '\\' && i + 1 < len) {
                    colors[i + 1] = COL_STRING;
                    i += 2;
                    continue;
                }
                if (line[i] == q) {
                    i++;
                    break;
                }
                i++;
            }
            continue;
        }
        if (isdigit((unsigned char)line[i])) {
            while (i < len && (isalnum((unsigned char)line[i]) || line[i] == '.' || line[i] == '_')) {
                colors[i++] = COL_NUMBER;
            }
            continue;
        }
        if (isalpha((unsigned char)line[i]) || line[i] == '_') {
            size_t start = i;
            while (i < len && is_ident_char(line[i])) i++;
            size_t wlen = i - start;
            unsigned char col = COL_NORMAL;
            if (in_word_list(line + start, wlen, KEYWORDS)) {
                col = COL_KEYWORD;
            } else if (in_word_list(line + start, wlen, TYPES)) {
                col = COL_TYPE;
            } else if (i < len && line[i] == '(') {
                col = COL_FUNC;
            }
            for (size_t k = start; k < i; k++) colors[k] = col;
            continue;
        }
        i++;
    }
}

static void draw(Editor *e) {
    erase();
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    int text_h = rows - 1;
    int gutter = 6;
    int text_w = (cols > gutter) ? (cols - gutter) : 1;

    if (e->cy < e->top) e->top = e->cy;
    if (e->cy >= e->top + (size_t)text_h) e->top = e->cy - (size_t)text_h + 1;
    if (e->cx < e->left) e->left = e->cx;
    if (e->cx >= e->left + (size_t)text_w) e->left = e->cx - (size_t)text_w + 1;

    size_t y1 = 0, x1 = 0, y2 = 0, x2 = 0;
    if (e->sel_active) get_sel_range(e, &y1, &x1, &y2, &x2);

    int in_block_comment = 0;
    for (size_t k = 0; k < e->top && k < e->count; k++) {
        size_t l = strlen(e->lines[k]);
        for (size_t j = 0; j + 1 < l; j++) {
            if (!in_block_comment && e->lines[k][j] == '/' && e->lines[k][j + 1] == '*') {
                in_block_comment = 1;
                j++;
            } else if (in_block_comment && e->lines[k][j] == '*' && e->lines[k][j + 1] == '/') {
                in_block_comment = 0;
                j++;
            }
        }
    }

    int use_colors = has_colors();

    for (int r = 0; r < text_h; r++) {
        size_t idx = e->top + (size_t)r;
        if (idx >= e->count) break;
        attron(A_DIM);
        mvprintw(r, 0, "%4zu  ", idx + 1);
        attroff(A_DIM);

        const char *line = e->lines[idx];
        size_t len = strlen(line);
        unsigned char *hl = NULL;
        if (use_colors && len > 0) {
            hl = malloc(len);
            if (!hl) die("malloc");
            highlight_line(line, len, hl, &in_block_comment);
        }

        for (int c = 0; c < text_w; c++) {
            size_t x = e->left + (size_t)c;
            char ch = (x < len) ? line[x] : ' ';
            int selected = 0;
            if (e->sel_active && x < len) {
                if (idx > y1 && idx < y2) selected = 1;
                else if (y1 == y2 && idx == y1 && x >= x1 && x < x2) selected = 1;
                else if (idx == y1 && y1 != y2 && x >= x1) selected = 1;
                else if (idx == y2 && y1 != y2 && x < x2) selected = 1;
            }

            if (selected) {
                attron(A_REVERSE);
                mvaddch(r, gutter + c, (unsigned char)ch);
                attroff(A_REVERSE);
            } else if (use_colors && x < len && hl[x] != COL_NORMAL) {
                attr_t extra = 0;
                if (hl[x] == COL_FUNC || hl[x] == COL_KEYWORD) extra = A_BOLD;
                else if (hl[x] == COL_COMMENT) extra = A_DIM;
                attron(COLOR_PAIR(hl[x]) | extra);
                mvaddch(r, gutter + c, (unsigned char)ch);
                attroff(COLOR_PAIR(hl[x]) | extra);
            } else {
                mvaddch(r, gutter + c, (unsigned char)ch);
            }
        }
        free(hl);
    }

    attron(A_REVERSE);
    for (int c = 0; c < cols; c++) mvaddch(rows - 1, c, ' ');
    mvprintw(rows - 1, 0, " %s%s | %zu:%zu | %s",
             e->filename[0] ? e->filename : "[new]",
             e->dirty ? "*" : "",
             e->cy + 1, e->cx + 1, e->status);
    attroff(A_REVERSE);

    int cur_y = (int)(e->cy - e->top);
    int cur_x = gutter + (int)(e->cx - e->left);
    if (cur_y >= 0 && cur_y < text_h && cur_x >= gutter && cur_x < cols) {
        move(cur_y, cur_x);
    }
    refresh();
}

int main(int argc, char **argv) {
    Editor e = {0};
    editor_set_status(&e, "^Z:undo ^Y:redo ^K:copy ^X:cut ^V:paste ^O:save ^Q:quit");
    if (argc > 1) editor_load(&e, argv[1]);
    else insert_line(&e, 0, "");

    initscr();
    raw();
    noecho();
    keypad(stdscr, TRUE);
    set_escdelay(25);

    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(COL_NORMAL, -1, -1);
        init_pair(COL_KEYWORD, COLOR_YELLOW, -1);
        init_pair(COL_TYPE, COLOR_CYAN, -1);
        init_pair(COL_STRING, COLOR_GREEN, -1);
        init_pair(COL_COMMENT, COLOR_WHITE, -1);
        init_pair(COL_NUMBER, COLOR_MAGENTA, -1);
        init_pair(COL_FUNC, COLOR_BLUE, -1);
        init_pair(COL_PREPROC, COLOR_RED, -1);
    }

    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    printf("\033[?1002h");
    fflush(stdout);

    int ch;
    while (1) {
        draw(&e);
        ch = getch();
        if (ch == 17) break; /* Ctrl+Q */

        if (ch == 27) {
            int mapped = read_shift_esc_seq();
            if (mapped != 0) ch = mapped;
        }

        if (ch == 26) { /* Ctrl+Z */
            do_undo(&e);
        } else if (ch == 25) { /* Ctrl+Y */
            do_redo(&e);
        } else if (ch == 15) { /* Ctrl+O */
            editor_save(&e);
        } else if (ch == 2) { /* Ctrl+B */
            if (!e.sel_active) {
                start_or_keep_selection(&e);
                editor_set_status(&e, "Selection ON");
            } else {
                clear_selection(&e);
                editor_set_status(&e, "Selection OFF");
            }
        } else if (ch == 11) { /* Ctrl+K */
            free(e.clipboard);
            if (e.sel_active) {
                e.clipboard = copy_selection_str(&e);
                clear_selection(&e);
                editor_set_status(&e, "Copied selection");
            } else {
                size_t l = strlen(e.lines[e.cy]);
                e.clipboard = malloc(l + 2);
                if (!e.clipboard) die("malloc");
                memcpy(e.clipboard, e.lines[e.cy], l);
                e.clipboard[l] = '\n';
                e.clipboard[l + 1] = '\0';
                editor_set_status(&e, "Copied line");
            }
        } else if (ch == 24) { /* Ctrl+X */
            push_undo(&e);
            free(e.clipboard);
            if (e.sel_active) {
                e.clipboard = copy_selection_str(&e);
                delete_selection_raw(&e);
                editor_set_status(&e, "Cut selection");
            } else {
                size_t l = strlen(e.lines[e.cy]);
                e.clipboard = malloc(l + 2);
                if (!e.clipboard) die("malloc");
                memcpy(e.clipboard, e.lines[e.cy], l);
                e.clipboard[l] = '\n';
                e.clipboard[l + 1] = '\0';
                if (e.count > 1) {
                    delete_line(&e, e.cy);
                    if (e.cy >= e.count) e.cy = e.count - 1;
                } else {
                    free(e.lines[0]);
                    e.lines[0] = xstrdup("");
                }
                e.dirty = 1;
                editor_set_status(&e, "Cut line");
            }
        } else if (ch == 22) { /* Ctrl+V */
            paste_clipboard(&e);
        } else if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (ev.bstate & BUTTON4_PRESSED) {
                clear_selection(&e);
                for (int i = 0; i < 3; i++) move_up(&e);
                editor_set_status(&e, "Scroll up");
            } else if (ev.bstate & BUTTON5_PRESSED) {
                clear_selection(&e);
                for (int i = 0; i < 3; i++) move_down(&e);
                editor_set_status(&e, "Scroll down");
            }
            if (getmouse(&ev) == OK) {
                size_t ty = e.top + (size_t)ev.y;
                size_t tx = (ev.x > 6) ? (e.left + (size_t)(ev.x - 6)) : 0;
                if (ty >= e.count) ty = e.count - 1;
                size_t len = strlen(e.lines[ty]);
                if (tx > len) tx = len;

                if (ev.bstate & BUTTON1_PRESSED) {
                    e.cy = ty;
                    e.cx = tx;
                    e.sy = ty;
                    e.sx = tx;
                    e.sel_active = 1;
                    editor_set_status(&e, "Selecting...");
                } else if (ev.bstate & REPORT_MOUSE_POSITION) {
                    e.cy = ty;
                    e.cx = tx;
                } else if (ev.bstate & BUTTON1_RELEASED) {
                    e.cy = ty;
                    e.cx = tx;
                    if (e.sy == e.cy && e.sx == e.cx) {
                        clear_selection(&e);
                        editor_set_status(&e, "Cursor moved");
                    } else {
                        editor_set_status(&e, "Selected (Ctrl+K copy, Ctrl+X cut)");
                    }
                } else if (ev.bstate & (BUTTON1_CLICKED | BUTTON1_DOUBLE_CLICKED)) {
                    e.cy = ty;
                    e.cx = tx;
                    clear_selection(&e);
                }
            }
        } else if (ch == KEY_SR) {
            start_or_keep_selection(&e);
            move_up(&e);
            editor_set_status(&e, "Selecting...");
        } else if (ch == KEY_SF) {
            start_or_keep_selection(&e);
            move_down(&e);
            editor_set_status(&e, "Selecting...");
        } else if (ch == KEY_SLEFT) {
            start_or_keep_selection(&e);
            move_left(&e);
            editor_set_status(&e, "Selecting...");
        } else if (ch == KEY_SRIGHT) {
            start_or_keep_selection(&e);
            move_right(&e);
            editor_set_status(&e, "Selecting...");
        } else if (ch == KEY_SHOME) {
            start_or_keep_selection(&e);
            move_home(&e);
            editor_set_status(&e, "Selecting...");
        } else if (ch == KEY_SEND) {
            start_or_keep_selection(&e);
            move_end(&e);
            editor_set_status(&e, "Selecting...");
        } else if (ch == KEY_UP) {
            clear_selection(&e);
            move_up(&e);
        } else if (ch == KEY_DOWN) {
            clear_selection(&e);
            move_down(&e);
        } else if (ch == KEY_LEFT) {
            clear_selection(&e);
            move_left(&e);
        } else if (ch == KEY_RIGHT) {
            clear_selection(&e);
            move_right(&e);
        } else if (ch == KEY_HOME) {
            clear_selection(&e);
            move_home(&e);
        } else if (ch == KEY_END) {
            clear_selection(&e);
            move_end(&e);
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            push_undo(&e);
            if (e.sel_active) delete_selection_raw(&e);
            insert_newline_raw(&e);
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (e.sel_active || e.cx > 0 || e.cy > 0) {
                push_undo(&e);
                if (e.sel_active) {
                    delete_selection_raw(&e);
                } else if (e.cx > 0) {
                    char *l = e.lines[e.cy];
                    size_t len = strlen(l);
                    memmove(l + e.cx - 1, l + e.cx, len - e.cx + 1);
                    e.cx--;
                    e.dirty = 1;
                } else if (e.cy > 0) {
                    size_t prev_len = strlen(e.lines[e.cy - 1]);
                    size_t cur_len = strlen(e.lines[e.cy]);
                    char *m = realloc(e.lines[e.cy - 1], prev_len + cur_len + 1);
                    if (!m) die("realloc");
                    memcpy(m + prev_len, e.lines[e.cy], cur_len + 1);
                    e.lines[e.cy - 1] = m;
                    delete_line(&e, e.cy);
                    e.cy--;
                    e.cx = prev_len;
                    e.dirty = 1;
                }
            }
        } else if (ch >= 32 && ch < 127) {
            push_undo(&e);
            if (e.sel_active) delete_selection_raw(&e);
            insert_char_raw(&e, ch);
        }
    }

    printf("\033[?1002l");
    fflush(stdout);
    endwin();
    for (int i = 0; i < e.undo_len; i++) free_snapshot(&e.undo_stack[i]);
    clear_redo(&e);
    for (size_t i = 0; i < e.count; i++) free(e.lines[i]);
    free(e.lines);
    free(e.clipboard);
    return 0;
}