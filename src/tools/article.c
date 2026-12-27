#define _GNU_SOURCE
#include "article.h"
#include <ctype.h>
#include <json-c/json.h>
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <utf8proc.h>

enum {
    SECTION_BYTES = 2048,
    HEADING_BYTES = 1024
};

typedef struct {
    size_t heading, body;
    uint64_t title_hits, text_hits;
    double score;
} Section;

typedef struct {
    char *text;
    size_t used, capacity, heading, body;
    Section *sections;
    size_t count, allocated;
    int failed, last_math;
} Article;

static void put(Article *a, char c) {
    if (a->used < a->capacity) {
        a->text[a->used++] = c;
    } else {
        a->failed = 1;
    }
}

static void append(Article *a, const char *s) {
    for (; s && *s; s++) {
        if (!isspace((unsigned char)*s)) {
            put(a, *s);
        } else if (a->used && a->text[a->used - 1] &&
                   !isspace((unsigned char)a->text[a->used - 1])) {
            put(a, ' ');
        }
    }
}

static void trim(Article *a) {
    while (a->used && isspace((unsigned char)a->text[a->used - 1])) {
        a->used--;
    }
}

static void finish_section(Article *a) {
    trim(a);
    if (a->used <= a->body) {
        return;
    }
    if (a->count == a->allocated) {
        size_t n = a->allocated ? 2 * a->allocated : 32;
        Section *p = realloc(a->sections, n * sizeof *p);
        if (!p) {
            a->failed = 1;
            return;
        }
        a->sections = p;
        a->allocated = n;
    }
    a->sections[a->count++] = (Section){.heading = a->heading, .body = a->body};
    put(a, 0);
    a->body = a->used;
}

static void paragraph(Article *a) {
    trim(a);
    a->last_math = 0;
    // Split long sections at block boundaries, retaining the same heading.
    if (a->used - a->body >= SECTION_BYTES) {
        finish_section(a);
    } else if (a->used > a->body) {
        put(a, '\n');
    }
}

static int tag(xmlNode *node, const char *name) {
    return !xmlStrcasecmp(node->name, BAD_CAST name);
}

static xmlChar *annotation(xmlNode *node) {
    for (; node; node = node->next) {
        if (node->type != XML_ELEMENT_NODE) {
            continue;
        }
        if (tag(node, "annotation")) {
            xmlChar *enc = xmlGetProp(node, BAD_CAST "encoding");
            int tex = enc && (!xmlStrcasecmp(enc, BAD_CAST "application/x-tex") ||
                              !xmlStrcasecmp(enc, BAD_CAST "application/x-latex") ||
                              !xmlStrcasecmp(enc, BAD_CAST "text/tex") ||
                              !xmlStrcasecmp(enc, BAD_CAST "TeX") ||
                              !xmlStrcasecmp(enc, BAD_CAST "LaTeX"));
            xmlFree(enc);
            if (tex) {
                return xmlNodeGetContent(node);
            }
        } else {
            xmlChar *s = annotation(node->children);
            if (s) {
                return s;
            }
        }
    }
    return NULL;
}

// Read one source representation. Flattening presentation MathML loses
// fractions, superscripts and case boundaries.
static xmlChar *formula(xmlNode *node) {
    xmlChar *tex = annotation(node->children);
    if (!tex) {
        xmlChar *mw = xmlGetProp(node, BAD_CAST "data-mw");
        if (mw) {
            struct json_object *meta = json_tokener_parse((char *)mw);
            struct json_object *body = json_object_object_get(meta, "body");
            struct json_object *src = json_object_object_get(body, "extsrc");
            if (json_object_is_type(src, json_type_string)) {
                tex = xmlStrdup(BAD_CAST json_object_get_string(src));
            }
            json_object_put(meta);
            xmlFree(mw);
        }
    }
    return tex ? tex : xmlGetProp(node, BAD_CAST "alttext");
}

static void walk(Article *a, xmlNode *node) {
    for (; node && !a->failed; node = node->next) {
        if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
            const char *s = (const char *)node->content;
            if (s && s[strspn(s, " \t\r\n")]) {
                a->last_math = 0;
            }
            // Even a page with no block markup can have relevant text near
            // its end. Split prose on whitespace, never inside extracted TeX.
            for (; s && *s; s++) {
                if (!isspace((unsigned char)*s)) {
                    put(a, *s);
                } else if (a->used - a->body >= SECTION_BYTES) {
                    finish_section(a);
                } else {
                    append(a, " ");
                }
            }
            continue;
        }
        if (node->type != XML_ELEMENT_NODE || tag(node, "head") || tag(node, "script") ||
            tag(node, "style") || tag(node, "nav") || tag(node, "svg") || tag(node, "noscript") ||
            tag(node, "template") || tag(node, "footer") || tag(node, "aside")) {
            continue;
        }

        xmlChar *cls = xmlGetProp(node, BAD_CAST "class");
        int skip = cls && strstr((char *)cls, "mw-editsection");
        int fallback = cls && strstr((char *)cls, "math-fallback");
        int math_image =
            cls && (strcasestr((char *)cls, "math") || strcasestr((char *)cls, "latex") ||
                    !strcasecmp((char *)cls, "tex"));
        xmlFree(cls);
        if (skip) {
            continue;
        }
        if (tag(node, "math") || tag(node, "img")) {
            int image = tag(node, "img");
            xmlChar *tex = image ? xmlGetProp(node, BAD_CAST "alt") : formula(node);
            if (tex && *tex && !(image && fallback && a->last_math) &&
                (!image || math_image || strpbrk((char *)tex, "\\^=") || *tex == '$')) {
                int delimited = *tex == '$' && tex[xmlStrlen(tex) - 1] == '$';
                append(a, delimited ? " " : " $");
                append(a, (char *)tex);
                trim(a);
                append(a, delimited ? " " : "$ ");
                a->last_math = !image;
            }
            xmlFree(tex);
            continue;
        }
        const char *name = (const char *)node->name;
        if (tolower((unsigned char)name[0]) == 'h' && name[1] >= '1' && name[1] <= '6' &&
            !name[2]) {
            finish_section(a);
            a->heading = a->used;
            xmlChar *title = xmlNodeGetContent(node);
            append(a, (char *)title);
            xmlFree(title);
            // Bound the heading copied to each fragment of a long section.
            if (a->used - a->heading > HEADING_BYTES) {
                a->used = a->heading + HEADING_BYTES;
                while ((a->text[a->used] & 0xc0) == 0x80) {
                    a->used--;
                }
            }
            trim(a);
            put(a, 0);
            a->body = a->used;
            a->last_math = 0;
            continue;
        }
        int block = tag(node, "p") || tag(node, "div") || tag(node, "li") || tag(node, "br") ||
                    tag(node, "dd") || tag(node, "dt") || tag(node, "tr") || tag(node, "pre");
        if (block) {
            paragraph(a);
        }
        walk(a, node->children);
        if (block) {
            paragraph(a);
        }
        if (tag(node, "td") || tag(node, "th")) {
            append(a, " ");
        }
    }
}

// Fold case, accents and punctuation for matching only.
static char *words(const char *s) {
    unsigned char *p = NULL;
    if (utf8proc_map((const unsigned char *)s,
                     0,
                     &p,
                     UTF8PROC_NULLTERM | UTF8PROC_CASEFOLD | UTF8PROC_DECOMPOSE |
                         UTF8PROC_STRIPMARK) < 0) {
        return NULL;
    }
    for (unsigned char *q = p; *q;) {
        int32_t cp;
        int n = utf8proc_iterate(q, -1, &cp);
        if (n <= 0) {
            break;
        }
        int category = utf8proc_category(cp);
        if (category < UTF8PROC_CATEGORY_LU || category > UTF8PROC_CATEGORY_LO) {
            memset(q, ' ', n);
        }
        q += n;
    }
    return (char *)p;
}

static uint64_t matches(const char *s, char **terms, int n) {
    char *text = words(s), *save = NULL;
    uint64_t mask = 0;
    if (!text) {
        return 0;
    }
    for (char *w = strtok_r(text, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
        for (int i = 0; i < n; i++) {
            if (!strcmp(w, terms[i])) {
                mask |= UINT64_C(1) << i;
            }
        }
    }
    free(text);
    return mask;
}

static int compare(const void *left, const void *right) {
    const Section *a = left, *b = right;
    if (a->score != b->score) {
        return a->score > b->score ? -1 : 1;
    }
    return (a->body > b->body) - (a->body < b->body);
}

static void rank(Article *a, const char *question) {
    char *query = strdup(question);
    if (!query) {
        return;
    }
    for (char *url = query; (url = strstr(url, "https://"));) {
        memset(url, ' ', strcspn(url, " \t\r\n"));
    }
    char *normalized = words(query), *terms[64], *save = NULL;
    free(query);
    if (!normalized) {
        return;
    }
    int n = 0, frequency[64] = {0};
    for (char *w = strtok_r(normalized, " ", &save); w && n < 64; w = strtok_r(NULL, " ", &save)) {
        if (strlen(w) < 3) {
            continue;
        }
        int j = 0;
        while (j < n && strcmp(terms[j], w)) {
            j++;
        }
        if (j == n) {
            terms[n++] = w;
        }
    }
    for (size_t i = 0; i < a->count && n; i++) {
        Section *s = &a->sections[i];
        s->title_hits = matches(a->text + s->heading, terms, n);
        s->text_hits = matches(a->text + s->body, terms, n);
        for (int j = 0; j < n; j++) {
            if ((s->title_hits | s->text_hits) & (UINT64_C(1) << j)) {
                frequency[j]++;
            }
        }
    }
    free(normalized);
    // Weight each distinct query term once, discount terms common to many
    // sections and prefer an explicit heading over incidental prose.
    for (size_t i = 0; i < a->count; i++) {
        Section *s = &a->sections[i];
        for (int j = 0; j < n; j++) {
            uint64_t bit = UINT64_C(1) << j;
            if (s->title_hits & bit) {
                s->score += 12.0 / frequency[j];
            } else if (s->text_hits & bit) {
                s->score += 1.0 / frequency[j];
            }
        }
    }
    qsort(a->sections, a->count, sizeof(Section), compare);
}

char *article_text(const char *data, size_t size, const char *question, size_t *characters) {
    *characters = 0;
    xmlDoc *doc = xmlReadMemory(
        data, size, NULL, NULL, XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
    if (!doc) {
        doc = htmlReadMemory(data,
                             size,
                             NULL,
                             "UTF-8",
                             HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING);
    }
    if (!doc) {
        return NULL;
    }
    Article a = {.capacity = size * 2 + 8, .body = 1, .used = 1};
    a.text = calloc(a.capacity, 1);
    if (a.text) {
        walk(&a, xmlDocGetRootElement(doc));
        finish_section(&a);
    }
    xmlFreeDoc(doc);
    char *out = NULL;
    if (!a.failed && a.count) {
        for (size_t i = 1; i < a.used; i++) {
            if (a.text[i] && (a.text[i] & 0xc0) != 0x80) {
                (*characters)++;
            }
        }
        if (question) {
            rank(&a, question);
        }
        size_t len = 0;
        FILE *f = open_memstream(&out, &len);
        if (f) {
            for (size_t i = 0; i < a.count; i++) {
                Section *s = &a.sections[i];
                // Avoid filling unused context with weakly related siblings.
                if (s->score * 4 < a.sections[0].score) {
                    break;
                }
                if (i) {
                    fputs("\n\n", f);
                }
                if (a.text[s->heading]) {
                    fprintf(f, "## %s\n", a.text + s->heading);
                }
                fputs(a.text + s->body, f);
            }
            fclose(f);
        }
    }
    free(a.text);
    free(a.sections);
    return out;
}
