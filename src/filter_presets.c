#include "filter_presets.h"
#include <stdlib.h>
#include <string.h>

static const unsigned char header[] = {'C','L','F','P',1};

static int getText(FILE *file, char *text, size_t capacity) {
    int hi = fgetc(file), lo = fgetc(file);
    size_t len;
    if (hi == EOF || lo == EOF) return 0;
    len = ((unsigned)hi << 8) | (unsigned)lo;
    if (len >= capacity || fread(text, 1, len, file) != len || memchr(text, 0, len)) return 0;
    text[len] = '\0';
    return 1;
}

static int putText(FILE *file, const char *text, size_t capacity) {
    const char *end = memchr(text, 0, capacity);
    size_t len;
    if (!end) return 0;
    len = (size_t)(end - text);
    return fputc((int)(len >> 8), file) != EOF && fputc((int)(len & 255), file) != EOF
        && fwrite(text, 1, len, file) == len;
}

/* Field text is ASCII and single line. Preserve space, tabs, and original case. */
static int fieldOk(const char *text, size_t capacity, int *hasText) {
    const char *end = memchr(text, 0, capacity);
    if (!end) return 0;
    for (; text < end; ++text) {
        unsigned char ch = (unsigned char)*text;
        if (ch == ' ' || ch == '\t') continue;
        if (ch < 33 || ch > 126) return 0;
        *hasText = 1;
    }
    return 1;
}

static int nameOk(const char *name) {
    const unsigned char *p = (const unsigned char *)name;
    const unsigned char *end = memchr(p, 0, FILTER_PRESET_NAME_MAX);
    if (!end || p == end || *p == ' ' || end[-1] == ' ') return 0;
    while (p < end) {
        unsigned ch = *p++, cp, minimum;
        size_t tails;
        if (ch < 0x80) {
            if (ch < 32 || ch == 127) return 0;
            continue;
        }
        if (ch >= 0xc2 && ch <= 0xdf) { tails = 1; cp = ch & 31; minimum = 0x80; }
        else if (ch >= 0xe0 && ch <= 0xef) { tails = 2; cp = ch & 15; minimum = 0x800; }
        else if (ch >= 0xf0 && ch <= 0xf4) { tails = 3; cp = ch & 7; minimum = 0x10000; }
        else return 0;
        if ((size_t)(end - p) < tails) return 0;
        while (tails--) {
            ch = *p++;
            if ((ch & 0xc0) != 0x80) return 0;
            cp = (cp << 6) | (ch & 63);
        }
        if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return 0;
    }
    return 1;
}

static int draftOk(const FilterBuilderInput *draft) {
    int i;
    if (draft->ruleCount < 1 || draft->ruleCount > FILTER_RULE_MAX
        || draft->direction < FILTER_DIRECTION_BOTH || draft->direction > FILTER_DIRECTION_INBOUND
        || draft->ruleOperator < FILTER_COMBINE_OR || draft->ruleOperator > FILTER_COMBINE_AND) return 0;
    for (i = 0; i < draft->ruleCount; ++i) {
        const FilterRule *r = &draft->rules[i];
        int hasText = 0;
        if (r->protocols < 0 || (r->protocols & ~(FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP))
            || r->addressRole < FILTER_ROLE_DESTINATION || r->addressRole > FILTER_ROLE_BOTH
            || r->portRole < FILTER_ROLE_DESTINATION || r->portRole > FILTER_ROLE_BOTH
            || !fieldOk(r->addresses, sizeof(r->addresses), &hasText)
            || !fieldOk(r->ports, sizeof(r->ports), &hasText) || !hasText) return 0;
    }
    return 1;
}

int filterDraftEqual(const FilterBuilderInput *a, const FilterBuilderInput *b) {
    int i;
    if (a->ruleCount != b->ruleCount || a->ruleCount < 0 || a->ruleCount > FILTER_RULE_MAX
        || a->direction != b->direction || a->ruleOperator != b->ruleOperator) return 0;
    for (i = 0; i < a->ruleCount; ++i) {
        const FilterRule *x = &a->rules[i], *y = &b->rules[i];
        if (x->protocols != y->protocols || x->addressRole != y->addressRole || x->portRole != y->portRole
            || strcmp(x->addresses, y->addresses) || strcmp(x->ports, y->ports)) return 0;
    }
    return 1;
}

int filterPresetsFind(const FilterTargetPresets *presets, const char *name) {
    int i;
    for (i = 0; i < presets->count; ++i) {
        if (strcmp(presets->items[i].name, name) == 0) return i;
    }
    return -1;
}

static int writeDraft(FILE *file, const FilterBuilderInput *d) {
    int i;
    if (fputc(d->direction, file) == EOF || fputc(d->ruleOperator, file) == EOF
        || fputc(d->ruleCount, file) == EOF) return 0;
    for (i = 0; i < d->ruleCount; ++i) {
        const FilterRule *r = &d->rules[i];
        if (fputc(r->protocols, file) == EOF || fputc(r->addressRole, file) == EOF
            || fputc(r->portRole, file) == EOF || !putText(file, r->addresses, sizeof(r->addresses))
            || !putText(file, r->ports, sizeof(r->ports))) return 0;
    }
    return 1;
}

static int readDraft(FILE *file, FilterBuilderInput *d) {
    int i;
    d->direction = fgetc(file);
    d->ruleOperator = fgetc(file);
    d->ruleCount = fgetc(file);
    if (d->ruleCount < 1 || d->ruleCount > FILTER_RULE_MAX) return 0;
    for (i = 0; i < d->ruleCount; ++i) {
        FilterRule *r = &d->rules[i];
        r->protocols = fgetc(file);
        r->addressRole = fgetc(file);
        r->portRole = fgetc(file);
        if (!getText(file, r->addresses, sizeof(r->addresses))
            || !getText(file, r->ports, sizeof(r->ports))) return 0;
    }
    return draftOk(d);
}

int filterPresetsRead(FILE *file, FilterTargetPresets *output) {
    FilterTargetPresets *parsed;
    unsigned char prefix[sizeof(header)];
    int i, count, ok = 0;
    if (!file || !output || fread(prefix, 1, sizeof(prefix), file) != sizeof(prefix)
        || memcmp(prefix, header, sizeof(header))) return 0;
    count = fgetc(file);
    if (count < 0 || count > FILTER_PRESET_MAX) return 0;
    parsed = calloc(1, sizeof(*parsed));
    if (!parsed) return 0;
    for (i = 0; i < count; ++i) {
        FilterTargetPreset *p = &parsed->items[i];
        if (!getText(file, p->name, sizeof(p->name)) || !nameOk(p->name)
            || filterPresetsFind(parsed, p->name) >= 0 || !readDraft(file, &p->draft)) goto end;
        ++parsed->count;
    }
    if (fgetc(file) != EOF || ferror(file)) goto end;
    *output = *parsed;
    ok = 1;
end:
    free(parsed);
    return ok;
}

int filterPresetsWrite(FILE *file, const FilterTargetPresets *presets) {
    int i, j;
    if (!file || !presets || presets->count < 0 || presets->count > FILTER_PRESET_MAX) return 0;
    for (i = 0; i < presets->count; ++i) {
        const FilterTargetPreset *p = &presets->items[i];
        if (!nameOk(p->name) || !draftOk(&p->draft)) return 0;
        for (j = 0; j < i; ++j) if (!strcmp(p->name, presets->items[j].name)) return 0;
    }
    if (fwrite(header, 1, sizeof(header), file) != sizeof(header)
        || fputc(presets->count, file) == EOF) return 0;
    for (i = 0; i < presets->count; ++i) {
        const FilterTargetPreset *p = &presets->items[i];
        if (!putText(file, p->name, sizeof(p->name)) || !writeDraft(file, &p->draft)) return 0;
    }
    return !ferror(file);
}

#ifdef _WIN32
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <wchar.h>

int filterPresetsReadPath(const wchar_t *path, FilterTargetPresets *output) {
    FILE *file;
    FilterTargetPresets *candidate;
    int ok;
    if (!path || !*path || !output) return 0;
    file = _wfopen(path, L"rb");
    if (!file) {
        if (errno != ENOENT) return 0;
        memset(output, 0, sizeof(*output));
        return 1;
    }
    candidate = malloc(sizeof(*candidate));
    if (!candidate) {
        fclose(file);
        return 0;
    }
    ok = filterPresetsRead(file, candidate);
    if (fclose(file) != 0) ok = 0;
    if (ok) *output = *candidate;
    free(candidate);
    return ok;
}

/* Commit only after complete write and flush. Exclusive temporary creation
 * avoids truncating an existing file; failed writes leave the old list intact. */
int filterPresetsWritePath(const wchar_t *path, const FilterTargetPresets *candidate) {
    wchar_t temporary[MAX_PATH];
    int attempt, fd = -1, ok;
    FILE *file;
    if (!path || !*path || !candidate) return 0;
    for (attempt = 0; attempt < 16; ++attempt) {
        int n = swprintf(temporary, MAX_PATH, L"%ls.%lx.%lx.%d.tmp", path,
            (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount(), attempt);
        if (n < 0 || n >= MAX_PATH) return 0;
        fd = _wopen(temporary, _O_WRONLY | _O_BINARY | _O_CREAT | _O_EXCL, _S_IREAD | _S_IWRITE);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) return 0;
    file = _fdopen(fd, "wb");
    if (!file) {
        _close(fd);
        DeleteFileW(temporary);
        return 0;
    }
    ok = filterPresetsWrite(file, candidate) && fflush(file) == 0 && _commit(fd) == 0;
    if (fclose(file) != 0) ok = 0;
    if (ok) ok = MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(temporary);
    return ok;
}

#endif
