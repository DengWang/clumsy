#include "filter_presets.h"
#include <assert.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

static FilterTargetPresets source, parsed;
static const char *tempPath;
static const char unicodeName[] = "\xe5\x9b\x9e\xe7\x8e\xaf"; /* UTF-8, independent of compiler charset. */

static size_t serialize(unsigned char bytes[], size_t capacity) {
    size_t n;
    FILE *f = fopen(tempPath, "w+b");
    assert(f && filterPresetsWrite(f, &source));
    assert(fflush(f) == 0);
    rewind(f);
    n = fread(bytes, 1, capacity, f);
    assert(!ferror(f) && n < capacity && fclose(f) == 0);
    return n;
}

static int parse(const unsigned char *bytes, size_t size) {
    FILE *f = fopen(tempPath, "w+b");
    int ok;
    assert(f && fwrite(bytes, 1, size, f) == size);
    rewind(f);
    ok = filterPresetsRead(f, &parsed);
    assert(fclose(f) == 0);
    return ok;
}

#ifdef _WIN32
static void testWindowsStorage(const char *temp) {
    wchar_t path[MAX_PATH];
    HANDLE lock;
    FILE *f;
    assert(MultiByteToWideChar(CP_ACP, 0, temp, -1, path, MAX_PATH));
    assert(DeleteFileW(path)); /* fixture from the codec tests, not a user file */
    assert(filterPresetsReadPath(path, &parsed) && parsed.count == 0);
    assert(filterPresetsWritePath(path, &source));
    assert(filterPresetsReadPath(path, &parsed) && parsed.count == 2);
    assert(!strcmp(parsed.items[1].name, "Lab server"));
    lock = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    assert(lock != INVALID_HANDLE_VALUE);
    strcpy(source.items[1].name, "Replacement");
    assert(!filterPresetsWritePath(path, &source));
    assert(CloseHandle(lock));
    assert(filterPresetsReadPath(path, &parsed) && !strcmp(parsed.items[1].name, "Lab server"));
    assert(filterPresetsWritePath(path, &source));
    assert(filterPresetsReadPath(path, &parsed) && !strcmp(parsed.items[1].name, "Replacement"));
    strcpy(source.items[1].name, "Lab server");
    f = _wfopen(path, L"wb");
    assert(f && fputs("corrupted", f) >= 0 && fclose(f) == 0);
    assert(!filterPresetsReadPath(path, &parsed) && !strcmp(parsed.items[1].name, "Replacement"));
}
#endif

int main(int argc, char **argv) {
    unsigned char bytes[4096];
    FilterRule *r;
    size_t n, len;
    int i;
    assert(argc == 2);
    tempPath = argv[1];
    assert(parse(bytes, serialize(bytes, sizeof(bytes))) && !parsed.count);
    source.count = 2;
    strcpy(source.items[0].name, unicodeName);
    strcpy(source.items[1].name, "Lab server");
    source.items[0].draft.ruleCount = 1;
    source.items[0].draft.rules[0].protocols = FILTER_PROTOCOL_UDP;
    source.items[0].draft.rules[0].addressRole = FILTER_ROLE_BOTH;
    source.items[0].draft.rules[0].portRole = FILTER_ROLE_BOTH;
    strcpy(source.items[0].draft.rules[0].addresses, "localhost");
    strcpy(source.items[0].draft.rules[0].ports, "5056");
    source.items[1].draft.ruleCount = 2;
    source.items[1].draft.direction = FILTER_DIRECTION_INBOUND;
    source.items[1].draft.ruleOperator = FILTER_COMBINE_AND;
    r = &source.items[1].draft.rules[0];
    r->addressRole = FILTER_ROLE_SOURCE;
    strcpy(r->addresses, "test.example, \t2001:db8::1");
    r = &source.items[1].draft.rules[1];
    r->protocols = FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP;
    r->portRole = FILTER_ROLE_DESTINATION;
    strcpy(r->ports, "5057,8000-8070");
    n = serialize(bytes, sizeof(bytes));
    assert(parse(bytes, n));
    assert(parsed.count == 2 && filterPresetsFind(&parsed, unicodeName) == 0);
    assert(filterPresetsFind(&parsed, "Lab server") == 1 && filterPresetsFind(&parsed, "missing") == -1);
    for (i = 0; i < source.count; ++i)
        assert(filterDraftEqual(&parsed.items[i].draft, &source.items[i].draft));
    for (len = 0; len < n; ++len) assert(!parse(bytes, len));
    assert(parsed.count == 2 && filterDraftEqual(&parsed.items[1].draft, &source.items[1].draft));
    bytes[n] = 0;
    assert(!parse(bytes, n + 1));
    bytes[4] = 2; /* unsupported storage version */
    assert(!parse(bytes, n));
    bytes[4] = 1;
    bytes[5] = FILTER_PRESET_MAX + 1;
    assert(!parse(bytes, n));
    bytes[5] = 2;
    bytes[8] = 0xff; /* invalid name UTF-8 */
    assert(!parse(bytes, n));
    n = serialize(bytes, sizeof(bytes));
    bytes[8 + strlen(unicodeName)] = 9; /* unknown direction enum */
    assert(!parse(bytes, n));
    assert(parsed.count == 2 && filterDraftEqual(&parsed.items[0].draft, &source.items[0].draft));
#ifdef _WIN32
    testWindowsStorage(tempPath);
#endif
    {
        FILE *f = fopen(tempPath, "w+b");
        assert(f);
        strcpy(source.items[1].name, unicodeName);
        assert(!filterPresetsWrite(f, &source) && ftell(f) == 0);
        strcpy(source.items[1].name, "Other");
        source.items[1].draft.rules[0].ports[0] = '\0';
        strcpy(source.items[1].draft.rules[0].addresses, "\t  ");
        assert(!filterPresetsWrite(f, &source) && ftell(f) == 0);
        assert(fclose(f) == 0);
    }
    assert(remove(tempPath) == 0);
    puts("named filter preset regression checks passed");
    return 0;
}
