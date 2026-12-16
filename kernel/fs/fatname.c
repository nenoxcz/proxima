// FAT names and paths: UTF-8 <-> UTF-16, 8.3 forms, long-name entries,
// aliases and path joining. No disk and no kernel calls, so the host unit
// test (tests/fatname_test.c) builds it as is.
#include "fatname.h"

static uint16_t fold(uint16_t c) { return (c >= 'a' && c <= 'z') ? (uint16_t)(c - 32) : c; }

static int is_sep(char c) { return c == '/' || c == '\\'; }

int fs_path_join(const char* cwd, const char* path, char* out, int cap) {
    if (cap < 2) return -1;
    int n = 0;
    out[n++] = '/';
    const char* parts[2] = { (path && is_sep(path[0])) ? "" : (cwd ? cwd : ""), path ? path : "" };
    for (int p = 0; p < 2; p++) {
        const char* s = parts[p];
        while (*s) {
            while (is_sep(*s)) s++;
            const char* e = s;
            while (*e && !is_sep(*e)) e++;
            int len = (int)(e - s);
            if (len == 0 || (len == 1 && s[0] == '.')) { s = e; continue; }
            if (len == 2 && s[0] == '.' && s[1] == '.') {
                while (n > 1 && out[n - 1] != '/') n--;   // drop the last part
                if (n > 1) n--;                           // and its '/'
                s = e;
                continue;
            }
            if (n > 1) {
                if (n + 1 >= cap) return -1;
                out[n++] = '/';
            }
            if (n + len >= cap) return -1;
            for (int i = 0; i < len; i++) out[n++] = s[i];
            s = e;
        }
    }
    out[n] = 0;
    return n;
}

// Absolute, no empty, "." or ".." parts, no '\\', no '/' at the end, short enough
int fs_path_tidy(const char* p) {
    if (p[0] != '/') return 0;
    if (!p[1]) return 1;
    int i = 1;
    for (;;) {
        // at the start of a part
        if (p[i] == '/' || !p[i]) return 0;
        if (p[i] == '.' && (p[i + 1] == '/' || !p[i + 1] ||
                            (p[i + 1] == '.' && (p[i + 2] == '/' || !p[i + 2])))) return 0;
        while (p[i] && p[i] != '/') {
            if (p[i] == '\\') return 0;
            i++;
        }
        if (i >= FS_PATH_MAX) return 0;
        if (!p[i]) return 1;
        i++;
    }
}

// Characters an 8.3 name may hold besides letters and digits
static int short_char(uint16_t c) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return 1;
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '(': case ')':
    case '-': case '@': case '^': case '_': case '`': case '{': case '}': case '~':
        return 1;
    }
    return 0;
}

// A character of the alias basis: upper case, '_' for what 8.3 can't hold
static uint8_t basis_char(uint16_t c) {
    if (c < 0x80 && short_char(c)) return (uint8_t)fold(c);
    return '_';
}

// ASCII characters a FAT name may not hold: controls, " * / : < > ? \ | DEL
static const uint32_t bad_ascii[4] = {
    0xFFFFFFFFu,
    (1u << ('"' - 32)) | (1u << ('*' - 32)) | (1u << ('/' - 32)) | (1u << (':' - 32)) |
        (1u << ('<' - 32)) | (1u << ('>' - 32)) | (1u << ('?' - 32)),
    1u << ('\\' - 64),
    (1u << ('|' - 96)) | (1u << (0x7F - 96)),
};

// UTF-8 to UTF-16 for a name with non-ASCII bytes (surrogate pairs past
// the first 64K). 0 when it isn't valid UTF-8 or holds a character FAT
// can't keep.
static int parse_utf8(const uint8_t* p, const uint8_t* end, fat_name_t* nm) {
    while (p < end) {
        uint32_t c = *p++;
        int more = 0;
        if (c >= 0xF0 && c < 0xF8) { c &= 0x07; more = 3; }
        else if (c >= 0xE0) { if (c >= 0xF0) return 0; c &= 0x0F; more = 2; }
        else if (c >= 0xC0) { c &= 0x1F; more = 1; }
        else if (c >= 0x80) return 0;
        if (end - p < more) return 0;
        for (int i = 0; i < more; i++) {
            if ((p[i] & 0xC0) != 0x80) return 0;
            c = (c << 6) | (p[i] & 0x3F);
        }
        p += more;
        if ((more == 1 && c < 0x80) || (more == 2 && c < 0x800) || (more == 3 && c < 0x10000) ||
            c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
            return 0;
        if (c < 0x80 && (bad_ascii[c >> 5] >> (c & 31) & 1)) return 0;
        if (c >= 0x10000) {
            if (nm->n + 2 > FAT_LFN_MAX) return 0;
            c -= 0x10000;
            nm->u[nm->n++] = (uint16_t)(0xD800 | (c >> 10));
            nm->u[nm->n++] = (uint16_t)(0xDC00 | (c & 0x3FF));
        } else {
            if (nm->n + 1 > FAT_LFN_MAX) return 0;
            nm->u[nm->n++] = (uint16_t)c;
        }
    }
    return 1;
}

int fat_name_parse(const char* s, int len, fat_name_t* nm) {
    nm->n = 0;
    nm->blen = 0;                        // the alias basis comes later, when needed
    if (len <= 0) return 0;
    if ((len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.')) return 0;
    const uint8_t* p = (const uint8_t*)s;
    // Plain ASCII (most names) goes straight across; the rest is decoded
    int i = 0;
    for (; i < len; i++) {
        uint8_t c = p[i];
        if (c >= 0x80) break;
        if (i >= FAT_LFN_MAX) return 0;
        if (bad_ascii[c >> 5] >> (c & 31) & 1) return 0;
        nm->u[i] = c;
    }
    nm->n = i;
    if (i < len && !parse_utf8(p + i, (const uint8_t*)s + len, nm)) return 0;
    // FAT can't keep a name that ends in a dot or a space
    if (nm->u[nm->n - 1] == '.' || nm->u[nm->n - 1] == ' ') return 0;

    // Is it an 8.3 name, and in which case?
    int dots = 0, dot = -1;
    for (int k = 0; k < nm->n; k++) if (nm->u[k] == '.') { dots++; dot = k; }
    int blen = dot < 0 ? nm->n : dot;
    int elen = dot < 0 ? 0 : nm->n - dot - 1;
    nm->fits83 = dots <= 1 && blen >= 1 && blen <= 8 && elen <= 3;
    int up[2] = { 0, 0 }, low[2] = { 0, 0 };
    for (int k = 0; nm->fits83 && k < nm->n; k++) {
        uint16_t c = nm->u[k];
        if (k == dot) continue;
        if (!short_char(c)) { nm->fits83 = 0; break; }
        int part = dot >= 0 && k > dot;
        if (c >= 'A' && c <= 'Z') up[part] = 1;
        if (c >= 'a' && c <= 'z') low[part] = 1;
    }
    nm->ntcase = 0;
    if (nm->fits83) {
        for (int k = 0; k < 11; k++) nm->short11[k] = ' ';
        for (int k = 0; k < blen; k++) nm->short11[k] = (uint8_t)fold(nm->u[k]);
        for (int k = 0; k < elen; k++) nm->short11[8 + k] = (uint8_t)fold(nm->u[dot + 1 + k]);
        if (low[0] && !up[0]) nm->ntcase |= 0x08;
        if (low[1] && !up[1]) nm->ntcase |= 0x10;
    }
    nm->needs_lfn = !nm->fits83 || (up[0] && low[0]) || (up[1] && low[1]);
    return 1;
}

void fat_name_basis(fat_name_t* nm) {
    if (nm->blen) return;
    // The base without spaces or dots, then the last extension
    int ld = -1;
    for (int i = nm->n - 1; i > 0; i--) if (nm->u[i] == '.') { ld = i; break; }
    int bend = ld < 0 ? nm->n : ld;
    for (int i = 0; i < bend && nm->blen < 8; i++) {
        uint16_t c = nm->u[i];
        if (c == ' ' || c == '.') continue;
        if (c >= 0xDC00 && c <= 0xDFFF) continue;    // one '_' per surrogate pair
        nm->basis[nm->blen++] = basis_char(c);
    }
    if (!nm->blen) nm->basis[nm->blen++] = '_';
    for (int i = 0; i < 3; i++) nm->bext[i] = ' ';
    if (ld >= 0) {
        int k = 0;
        for (int i = ld + 1; i < nm->n && k < 3; i++) {
            uint16_t c = nm->u[i];
            if (c == ' ' || (c >= 0xDC00 && c <= 0xDFFF)) continue;
            nm->bext[k++] = basis_char(c);
        }
    }
}

uint8_t fat_lfn_sum(const uint8_t name11[11]) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = (uint8_t)(((sum & 1) ? 0x80 : 0) + (sum >> 1) + name11[i]);
    return sum;
}

int fat_lfn_count(const fat_name_t* nm) {
    return nm->needs_lfn ? (nm->n + 12) / 13 : 0;
}

// Byte offset of character k (0-12) in a long-name entry
static const uint8_t lfn_off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static uint16_t lfn_char(const uint8_t e[32], int k) {
    return (uint16_t)(e[lfn_off[k]] | (e[lfn_off[k] + 1] << 8));
}

void fat_lfn_entry(uint8_t e[32], const fat_name_t* nm, int seq, uint8_t sum) {
    for (int i = 0; i < 32; i++) e[i] = 0;
    int last = seq * 13 >= nm->n;
    e[0] = (uint8_t)(seq | (last ? 0x40 : 0));
    e[11] = 0x0F;
    e[13] = sum;
    for (int k = 0; k < 13; k++) {
        int pos = (seq - 1) * 13 + k;
        uint16_t c = pos < nm->n ? nm->u[pos] : pos == nm->n ? 0x0000 : 0xFFFF;
        e[lfn_off[k]] = (uint8_t)c;
        e[lfn_off[k] + 1] = (uint8_t)(c >> 8);
    }
}

int fat_name_eq_short(const fat_name_t* nm, const uint8_t name11[11]) {
    if (!nm->fits83) return 0;
    // Most entries differ in the first byte: settle those with one compare
    uint8_t c0 = name11[0];
    if (c0 != nm->short11[0]) {
        if (c0 == 0x05) c0 = 0xE5;
        if (c0 >= 'a' && c0 <= 'z') c0 -= 32;
        if (c0 != nm->short11[0]) return 0;
    }
    int same = 1;
    for (int i = 1; i < 11; i++) if (name11[i] != nm->short11[i]) { same = 0; break; }
    if (same) return 1;
    for (int i = 0; i < 11; i++) {
        uint8_t c = name11[i];
        if (i == 0 && c == 0x05) c = 0xE5;
        if (c >= 'a' && c <= 'z') c -= 32;   // some tools store lower case
        if (nm->short11[i] != c) return 0;
    }
    return 1;
}

void fat_lfn_match_step(fat_lfn_match_t* m, const uint8_t e[32], const fat_name_t* nm) {
    int seq = e[0] & 0x1F;
    if (e[0] & 0x40) {
        m->active = 1;
        m->next = seq;
        m->sum = e[13];
        m->ok = seq >= 1 && seq <= 20 && (seq - 1) * 13 < nm->n && nm->n <= seq * 13;
    } else if (!m->active || seq != m->next || e[13] != m->sum) {
        m->active = 0;
        return;
    }
    if (seq < 1) { m->active = 0; return; }
    if (m->ok) {
        int base = (seq - 1) * 13;
        for (int k = 0; k < 13; k++) {
            int pos = base + k;
            uint16_t c = lfn_char(e, k);
            if (pos < nm->n) {
                if (fold(c) != fold(nm->u[pos])) { m->ok = 0; break; }
            } else {
                if (pos == nm->n && c != 0) m->ok = 0;
                break;
            }
        }
    }
    m->next = seq - 1;
}

int fat_lfn_match_end(fat_lfn_match_t* m, const uint8_t name11[11]) {
    int r = 0;
    if (m->active && m->next == 0 && fat_lfn_sum(name11) == m->sum) r = m->ok ? 1 : 2;
    m->active = 0;
    return r;
}

uint32_t fat_alias_num(const fat_name_t* nm, const uint8_t name11[11]) {
    if (!nm->blen) fat_name_basis((fat_name_t*)nm);
    for (int i = 0; i < 3; i++) if (name11[8 + i] != nm->bext[i]) return 0;
    int t = -1;
    for (int i = 1; i < 8; i++) if (name11[i] == '~') { t = i; break; }
    if (t < 0) return 0;
    uint32_t num = 0;
    int d = 0;
    for (int i = t + 1; i < 8 && name11[i] != ' '; i++) {
        if (name11[i] < '0' || name11[i] > '9') return 0;
        num = num * 10 + (uint32_t)(name11[i] - '0');
        d++;
    }
    for (int i = t + 1 + d; i < 8; i++) if (name11[i] != ' ') return 0;
    if (!d || name11[t + 1] == '0') return 0;
    int keep = nm->blen < 7 - d ? nm->blen : 7 - d;
    if (t != keep) return 0;
    for (int i = 0; i < t; i++) if (name11[i] != nm->basis[i]) return 0;
    return num;
}

void fat_alias_make(const fat_name_t* nm, uint32_t num, uint8_t out11[11]) {
    if (!nm->blen) fat_name_basis((fat_name_t*)nm);
    char dig[8];
    int d = 0;
    do { dig[d++] = (char)('0' + num % 10); num /= 10; } while (num && d < 6);
    int keep = nm->blen < 7 - d ? nm->blen : 7 - d;
    int k = 0;
    for (int i = 0; i < keep; i++) out11[k++] = nm->basis[i];
    out11[k++] = '~';
    while (d) out11[k++] = (uint8_t)dig[--d];
    while (k < 8) out11[k++] = ' ';
    for (int i = 0; i < 3; i++) out11[8 + i] = nm->bext[i];
}

void fat_lfn_collect_step(fat_lfn_collect_t* c, const uint8_t e[32]) {
    int seq = e[0] & 0x1F;
    if (e[0] & 0x40) {
        if (seq < 1 || seq > 20) { c->active = 0; return; }
        c->active = 1;
        c->next = seq;
        c->total = seq;
        c->sum = e[13];
    } else if (!c->active || seq != c->next || e[13] != c->sum || seq < 1) {
        c->active = 0;
        return;
    }
    for (int k = 0; k < 13; k++) c->u[(seq - 1) * 13 + k] = lfn_char(e, k);
    c->next = seq - 1;
}

static int put_utf8(char* out, int n, int cap, uint32_t c) {
    if (c < 0x80) { if (n + 1 > cap) return -1; out[n++] = (char)c; }
    else if (c < 0x800) {
        if (n + 2 > cap) return -1;
        out[n++] = (char)(0xC0 | (c >> 6)); out[n++] = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        if (n + 3 > cap) return -1;
        out[n++] = (char)(0xE0 | (c >> 12)); out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[n++] = (char)(0x80 | (c & 0x3F));
    } else {
        if (n + 4 > cap) return -1;
        out[n++] = (char)(0xF0 | (c >> 18)); out[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
        out[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); out[n++] = (char)(0x80 | (c & 0x3F));
    }
    return n;
}

int fat_entry_name(fat_lfn_collect_t* c, const uint8_t ent[32], char* out, int cap) {
    int n = 0;
    if (c->active && c->next == 0 && fat_lfn_sum(ent) == c->sum) {
        c->active = 0;
        int len = c->total * 13;
        for (int i = 0; i < len; i++) if (c->u[i] == 0x0000 || c->u[i] == 0xFFFF) { len = i; break; }
        for (int i = 0; i < len; i++) {
            uint32_t ch = c->u[i];
            if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < len && c->u[i + 1] >= 0xDC00 && c->u[i + 1] <= 0xDFFF) {
                ch = 0x10000 + ((ch - 0xD800) << 10) + (c->u[i + 1] - 0xDC00);
                i++;
            } else if (ch >= 0xD800 && ch <= 0xDFFF) {
                ch = '_';
            }
            int r = put_utf8(out, n, cap - 1, ch);
            if (r < 0) break;
            n = r;
        }
        out[n] = 0;
        if (n) return n;
    }
    c->active = 0;
    // The 8.3 name, in lower case where the entry says so (NT case bits)
    uint8_t nt = ent[12];
    for (int i = 0; i < 8 && ent[i] != ' ' && n < cap - 1; i++) {
        uint8_t ch = ent[i];
        if (i == 0 && ch == 0x05) ch = 0xE5;
        if (ch >= 0x80) ch = '_';
        if ((nt & 0x08) && ch >= 'A' && ch <= 'Z') ch += 32;
        out[n++] = (char)ch;
    }
    if (ent[8] != ' ' && n < cap - 1) {
        out[n++] = '.';
        for (int i = 8; i < 11 && ent[i] != ' ' && n < cap - 1; i++) {
            uint8_t ch = ent[i];
            if (ch >= 0x80) ch = '_';
            if ((nt & 0x10) && ch >= 'A' && ch <= 'Z') ch += 32;
            out[n++] = (char)ch;
        }
    }
    out[n] = 0;
    return n;
}
