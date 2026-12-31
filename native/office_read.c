#include "seed.h"
#include "miniz.h"

/* Read a small, fixed subset of OOXML. All paths below are ZIP member
   names, never filesystem paths. No URLs, DTDs or formula evaluation. */
#define XML_LIMIT (512u * 1024)
#define TEXT_LIMIT (24u * 1024)
#define MAX_PARTS 4096
enum { WORD_DOC, SLIDE, BOOK, RELS, STRINGS, SHEET };
typedef struct {
    char *name, *ref, *type, *id, *target, *mode;
} Tag;
typedef struct {
    mz_zip_archive zip;
    unsigned budget;
    char *out, *pool, **strings;
    unsigned used, nstrings, maxstrings, pooled, poolsize;
    char rid[96], sheet[160];
} Reader;
typedef struct {
    int kind, paragraph, phonetic, cell, shared;
    unsigned row, col, start;
} Part;

static int space(char c) { return c == ' ' || c == '\r' || c == '\n' || c == '\t'; }
static char *skip_space(char *p) { while (space(*p)) ++p; return p; }

static int number(const char **p, unsigned base, unsigned *result)
{
    const char *s = *p;
    unsigned n = 0, digit;
    for (;;) {
        if (*s >= '0' && *s <= '9') digit = *s - '0';
        else if (base == 16 && *s >= 'a' && *s <= 'f') digit = *s - 'a' + 10;
        else if (base == 16 && *s >= 'A' && *s <= 'F') digit = *s - 'A' + 10;
        else break;
        n = n * base + digit;
        if (n > 0x10ffff) return 0;
        ++s;
    }
    if (s == *p) return 0;
    *p = s; *result = n;
    return 1;
}

/* In-place, single-pass decoding. Every replacement is shorter than the
   corresponding reference and cannot introduce another entity or tag. */
static int unescape(char *text)
{
    const char *s = text;
    char *d = text;
    while (*s) {
        unsigned n, base = 10;
        if (*s != '&') {
            if ((unsigned char)*s < 32 && !space(*s)) return 0;
            *d++ = *s++;
            continue;
        }
        ++s;
        if (!strncmp(s, "amp;", 4)) { *d++ = '&'; s += 4; }
        else if (!strncmp(s, "lt;", 3)) { *d++ = '<'; s += 3; }
        else if (!strncmp(s, "gt;", 3)) { *d++ = '>'; s += 3; }
        else if (!strncmp(s, "quot;", 5)) { *d++ = '"'; s += 5; }
        else if (!strncmp(s, "apos;", 5)) { *d++ = '\''; s += 5; }
        else if (*s == '#') {
            ++s;
            if (*s == 'x') { base = 16; ++s; }
            if (!number(&s, base, &n) || *s++ != ';' ||
                (n < 32 && !space((char)n)) || (n >= 0xd800 && n <= 0xdfff) ||
                n == 0xfffe || n == 0xffff) return 0;
            if (n < 128) { *d++ = (char)n; continue; }
            if (n >= 0x10000) {
                *d++ = (char)(0xf0 | (n >> 18));
                *d++ = (char)(0x80 | ((n >> 12) & 63));
            } else if (n >= 0x800) *d++ = (char)(0xe0 | (n >> 12));
            *d++ = (char)((n < 0x800 ? 0xc0 : 0x80) | ((n >> 6) & 63));
            *d++ = (char)(0x80 | (n & 63));
        } else return 0;
    }
    *d = 0;
    return 1;
}

static char *name_end(char *p)
{
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
           (*p >= '0' && *p <= '9') || *p == ':' || *p == '_' || *p == '.' || *p == '-') ++p;
    return p;
}

static char *local_name(char *s)
{
    char *p = strchr(s, ':');
    return p ? p + 1 : s;
}

static char *read_tag(char *p, Tag *tag, int *empty)
{
    char *k, *v, quote, sep;
    tag->name = p; p = name_end(p);
    if (p == tag->name || !*p) return NULL;
    sep = *p; *p++ = 0;
    while (space(sep)) {
        p = skip_space(p);
        if (*p == '/' || *p == '>') { sep = *p++; break; }
        k = p; p = name_end(p);
        if (p == k || !*p) return NULL;
        v = skip_space(p);
        if (*v != '=') return NULL;
        *p = 0; p = skip_space(v + 1);
        if (*p != '"' && *p != '\'') return NULL;
        quote = *p++; v = p; p = strchr(p, quote);
        if (!p || !p[1]) return NULL;
        *p++ = 0;
        if (strchr(v, '<') || !unescape(v)) return NULL;
        if (!strcmp(k, "r")) tag->ref = v;
        else if (!strcmp(k, "t")) tag->type = v;
        else if (!strcmp(k, "Id") || !strcmp(local_name(k), "id")) tag->id = v;
        else if (!strcmp(k, "Target")) tag->target = v;
        else if (!strcmp(k, "TargetMode")) tag->mode = v;
        sep = *p++;
    }
    *empty = sep == '/';
    if (*empty) sep = *p++;
    return sep == '>' ? p : NULL;
}

static int repeat(Reader *r, char c, unsigned count)
{
    if (count > TEXT_LIMIT - r->used) return 0;
    memset(r->out + r->used, c, count);
    r->used += count; r->out[r->used] = 0;
    return 1;
}

static int append(Reader *r, const char *text)
{
    size_t n = strlen(text);
    if (n > TEXT_LIMIT - r->used) return 0;
    memcpy(r->out + r->used, text, n + 1);
    r->used += (unsigned)n;
    return 1;
}

static int text_node(Reader *r, Part *part, const char *name, char *text)
{
    char *s;
    size_t n;
    if (!*text || part->phonetic || (strcmp(name, "t") &&
        (part->kind != SHEET || strcmp(name, "v")))) return 1;
    if (part->kind == WORD_DOC || part->kind == SLIDE) return append(r, text);
    if (!part->cell) return 1;
    /* Keep TSV cells on one line, including inline and shared rich text. */
    for (s = text; *s; ++s) if (*s == '\r' || *s == '\n' || *s == '\t') *s = ' ';
    if (part->kind == SHEET) return append(r, text);
    n = strlen(text);
    if (n >= r->poolsize - r->pooled) return 0;
    memcpy(r->pool + r->pooled, text, n);
    r->pooled += (unsigned)n;
    return 1;
}

static int sheet_event(Reader *r, Part *p, const char *name, Tag *tag)
{
    const char *ref = tag ? tag->ref : NULL;
    unsigned n, row;
    if (tag && !strcmp(name, "row")) {
        n = p->row + 1;
        if (ref && (!number(&ref, 10, &n) || *ref)) return 0;
        if (n <= p->row || !repeat(r, '\n', n - (p->row ? p->row : 1))) return 0;
        p->row = n; p->col = 0;
    } else if (!strcmp(name, "c")) {
        if (tag) {
            if (!p->row || p->cell) return 0;
            n = p->col + 1;
            if (ref) {
                n = 0;
                while (*ref >= 'A' && *ref <= 'Z') {
                    n = n * 26 + (*ref++ - 'A' + 1);
                    if (n > 16384) return 0;
                }
                if (!number(&ref, 10, &row) || *ref || row != p->row) return 0;
            }
            if (n <= p->col || !repeat(r, '\t', n - (p->col ? p->col : 1))) return 0;
            p->col = n; p->start = r->used; p->cell = 1;
            p->shared = tag->type && !strcmp(tag->type, "s");
        } else {
            p->cell = 0;
            if (p->shared && r->used > p->start) {
                ref = r->out + p->start;
                if (!number(&ref, 10, &n) || *ref || n >= r->nstrings) return 0;
                r->used = p->start;
                return append(r, r->strings[n]);
            }
        }
    }
    return 1;
}

/* Only a direct workbook relationship to a conventional internal worksheet
   can select a part. Reject absolute URLs, traversal and external targets. */
static int select_sheet(Reader *r, Tag *tag)
{
    const char *s = tag->target, *file;
    size_t len;
    if (!s || *r->sheet || (tag->mode && strcmp(tag->mode, "Internal"))) return 0;
    if (!strncmp(s, "/xl/", 4)) s += 4;
    if (strncmp(s, "worksheets/", 11) || strlen(s) >= sizeof(r->sheet) - 3) return 0;
    file = s + 11; len = strlen(file);
    if (len < 5 || strcmp(file + len - 4, ".xml") || *name_end((char *)file) ||
        strchr(file, ':') || strstr(file, "..")) return 0;
    strcpy(r->sheet, "xl/"); strcat(r->sheet, s);
    return 1;
}

static int event(Reader *r, Part *p, const char *name, Tag *tag)
{
    if (p->kind == WORD_DOC || p->kind == SLIDE) {
        if (!tag) return 1;
        if (!strcmp(name, "p")) return !p->paragraph++ || repeat(r, '\n', 1);
        if (!strcmp(name, "br") || !strcmp(name, "cr")) return repeat(r, '\n', 1);
        if (!strcmp(name, "tab")) return repeat(r, '\t', 1);
    } else if (p->kind == BOOK && tag && !*r->rid && !strcmp(name, "sheet")) {
        if (!tag->id || !*tag->id || strlen(tag->id) >= sizeof(r->rid)) return 0;
        strcpy(r->rid, tag->id);
    } else if (p->kind == RELS && tag && !strcmp(name, "Relationship") &&
               tag->id && !strcmp(r->rid, tag->id)) return select_sheet(r, tag);
    else if (!strcmp(name, "rPh")) p->phonetic += tag ? 1 : -1;
    else if (p->kind == STRINGS && !strcmp(name, "si")) {
        if (tag) {
            if (p->cell || r->nstrings >= r->maxstrings) return 0;
            r->strings[r->nstrings++] = r->pool + r->pooled;
            p->cell = 1;
        } else {
            if (r->pooled >= r->poolsize) return 0;
            r->pool[r->pooled++] = 0; p->cell = 0;
        }
    } else if (p->kind == SHEET) return sheet_event(r, p, name, tag);
    return 1;
}

/* Tokenize within one mutable, UTF-8 validated and NUL-terminated part.
   Names on the stack point into the same buffer. A NULL Tag means close. */
static int parse(Reader *r, int kind, char *p)
{
    static const char *roots[] = {"document", "sld", "workbook", "Relationships", "sst", "worksheet"};
    Part part = {0};
    char *stack[64], *q;
    int depth = 0, seen = 0;
    part.kind = kind;
    if (!strncmp(p, "\xef\xbb\xbf", 3)) p += 3;
    while ((q = strchr(p, '<')) != NULL) {
        Tag tag = {0};
        int closing, empty;
        *q++ = 0;
        if (depth) {
            if (!unescape(p) || !text_node(r, &part, local_name(stack[depth-1]), p)) return 0;
        } else if (*skip_space(p)) return 0;
        if (!strncmp(q, "!--", 3)) {
            p = strstr(q + 3, "-->"); if (!p) return 0;
            p += 3; continue;
        }
        if (*q == '?') {
            p = strstr(q + 1, "?>"); if (!p) return 0;
            p += 2; continue;
        }
        if (!strncmp(q, "![CDATA[", 8)) {
            q += 8; p = strstr(q, "]]>"); if (!depth || !p) return 0;
            *p = 0;
            if (!text_node(r, &part, local_name(stack[depth-1]), q)) return 0;
            p += 3; continue;
        }
        if (*q == '!') return 0;
        closing = *q == '/';
        p = read_tag(q + closing, &tag, &empty);
        if (!p) return 0;
        if (closing) {
            if (empty || !depth || strcmp(stack[--depth], tag.name)) return 0;
        } else {
            if (!depth && (seen++ || strcmp(local_name(tag.name), roots[kind]))) return 0;
            if (depth >= 64 || !event(r, &part, local_name(tag.name), &tag)) return 0;
            if (!empty) stack[depth++] = tag.name;
        }
        if ((empty || closing) && !event(r, &part, local_name(tag.name), NULL)) return 0;
    }
    return seen && !depth && !*skip_space(p);
}

static int find_part(Reader *r, const char *name)
{
    return mz_zip_reader_locate_file(&r->zip, name, NULL, MZ_ZIP_FLAG_CASE_SENSITIVE);
}

static int read_part(Reader *r, int kind, int index)
{
    mz_zip_archive_file_stat st;
    unsigned limit = (kind == SHEET || kind == WORD_DOC) ? 2 * XML_LIMIT : XML_LIMIT;
    unsigned n;
    char *xml;
    int ok;
    if (index < 0 || !mz_zip_reader_file_stat(&r->zip, index, &st) ||
        !st.m_is_supported || st.m_is_directory || !st.m_uncomp_size ||
        st.m_uncomp_size > limit || st.m_uncomp_size > r->budget) return 0;
    n = (unsigned)st.m_uncomp_size;
    r->budget -= n;
    if (kind == STRINGS) {
        r->poolsize = n + 1; r->maxstrings = n / 5 + 1;
        r->pool = malloc(r->poolsize);
        r->strings = calloc(r->maxstrings, sizeof(char *));
        if (!r->pool || !r->strings) return 0;
    }
    xml = malloc(n + 1);
    if (!xml) return 0;
    xml[n] = 0;
    ok = mz_zip_reader_extract_to_mem(&r->zip, index, xml, n, 0) &&
        utf8_valid(xml, (int)n) && parse(r, kind, xml);
    free(xml);
    return ok;
}

static int workbook(Reader *r)
{
    int book = find_part(r, "xl/workbook.xml");
    int rels = find_part(r, "xl/_rels/workbook.xml.rels");
    int strings = find_part(r, "xl/sharedStrings.xml");
    if (book >= 0 && rels >= 0) {
        if (!read_part(r, BOOK, book) || !*r->rid || !read_part(r, RELS, rels) || !*r->sheet) return 0;
    } else strcpy(r->sheet, "xl/worksheets/sheet1.xml");
    if (strings >= 0 && !read_part(r, STRINGS, strings)) return 0;
    return read_part(r, SHEET, find_part(r, r->sheet));
}

static int slides(Reader *r)
{
    char path[80];
    const char *s;
    unsigned i, n, count = 0, total = mz_zip_reader_get_num_files(&r->zip);
    int *ids = calloc(MAX_PARTS, sizeof(int)), ok = 0;
    if (!ids) return 0;
    for (i = 0; i < total; ++i) {
        if (!mz_zip_reader_get_filename(&r->zip, i, path, sizeof(path)) ||
            strncmp(path, "ppt/slides/slide", 16)) continue;
        s = path + 16;
        if (!number(&s, 10, &n) || strcmp(s, ".xml")) continue;
        if (!n || n > MAX_PARTS || ids[n-1]) goto done;
        ids[n-1] = (int)i + 1;
    }
    for (i = 0; i < MAX_PARTS; ++i) if (ids[i]) {
        if ((count++ && !append(r, "\n---\n")) || !read_part(r, SLIDE, ids[i] - 1)) goto done;
    }
    ok = count != 0;
done:
    free(ids);
    return ok;
}

char *office_read(const char *kind, const void *data, size_t size)
{
    Reader r = {0};
    int ok = 0;
    if (!kind || !data || !size ||
        !mz_zip_reader_init_mem(&r.zip, data, size, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) return NULL;
    r.budget = 4u * 1024 * 1024;
    if (mz_zip_reader_get_num_files(&r.zip) <= MAX_PARTS && (r.out = calloc(TEXT_LIMIT + 1, 1)) != NULL) {
        if (!strcmp(kind, "docx")) ok = read_part(&r, WORD_DOC, find_part(&r, "word/document.xml"));
        else if (!strcmp(kind, "xlsx")) ok = workbook(&r);
        else if (!strcmp(kind, "pptx")) ok = slides(&r);
    }
    mz_zip_reader_end(&r.zip);
    free(r.pool); free(r.strings);
    if (!ok) { free(r.out); return NULL; }
    return r.out;
}
