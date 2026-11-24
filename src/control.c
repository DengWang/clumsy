// 运行时控制通道：主线程定时器轮询 clumsy.exe 同目录的 control.txt。
// 每次文件更新先完整解析和校验，再原子应用整份配置；启停与换过滤仍在主线程执行。
// status.txt 回写应用版本、错误、运行状态与累计计数，供控制脚本确认结果。
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <errno.h>
#include <Windows.h>
#include "common.h"

#define CONTROL_FILE "control.txt"
#define STATUS_FILE "status.txt"
#define STATUS_TMP_FILE "status.txt.tmp"
#define STATUS_WRITE_MS 1000
#define CONTROL_LINE_SIZE 512
#define CONTROL_MAX_FILE_SIZE 65536
#define CONTROL_MAX_ENTRIES 128

typedef struct {
    char *key;
    char *value;
    int line;
} ControlEntry;

volatile short controlRunning = 0;
char controlRunningFilter[FILTER_BUFSIZE] = "";

static char controlPath[MAX_PATH], statusPath[MAX_PATH], statusTmpPath[MAX_PATH];
static char controlFilterBuf[FILTER_BUFSIZE] = "";
static char controlData[CONTROL_MAX_FILE_SIZE + 1];
static ControlEntry controlEntries[CONTROL_MAX_ENTRIES];
static char controlLastError[MSG_BUFSIZE] = "";
static const char *controlApplyState = "ok";
static DWORD controlRevision = 0, controlAppliedRevision = 0;
static DWORD lastStatusTick = 0;
static ULONGLONG lastContentHash = 0;
static DWORD lastContentSize = 0;
static FILETIME lastWriteTime = {0, 0};
static short hasLastContent = 0;
static short statusDirty = 1;
static short exitRequested = 0;

static void setError(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(controlLastError, sizeof(controlLastError), fmt, args);
    va_end(args);
    controlLastError[sizeof(controlLastError) - 1] = '\0';
    {
        char *p = controlLastError;
        while (*p) {
            if (*p == '\r' || *p == '\n') *p = ' ';
            ++p;
        }
    }
    controlApplyState = "error";
    statusDirty = 1;
}

void controlTouch() {
    statusDirty = 1;
}

short controlExitRequested() {
    return exitRequested;
}

static int parseOn(const char *value, short *result) {
    static const char *onWords[] = {"on", "1", "true", "yes"};
    static const char *offWords[] = {"off", "0", "false", "no"};
    int ix;
    for (ix = 0; ix < 4; ++ix) {
        if (_stricmp(value, onWords[ix]) == 0) {
            *result = 1;
            return 1;
        }
        if (_stricmp(value, offWords[ix]) == 0) {
            *result = 0;
            return 1;
        }
    }
    return 0;
}

static int parseInt(const char *value, int lo, int hi, int *result) {
    char *end;
    long parsed;
    errno = 0;
    parsed = strtol(value, &end, 10);
    if (value[0] == '\0' || *end != '\0' || errno == ERANGE || parsed < lo || parsed > hi) {
        return 0;
    }
    *result = (int)parsed;
    return 1;
}

static int parseChance(const char *value, volatile short *result) {
    char *end;
    double parsed;
    errno = 0;
    parsed = strtod(value, &end);
    if (value[0] == '\0' || *end != '\0' || errno == ERANGE
        || parsed != parsed || parsed < 0.0 || parsed > 100.0) {
        return 0;
    }
    InterlockedExchange16((short*)result, (short)(parsed * 100 + 0.5));
    return 1;
}

static void writeFlag(volatile short *target, short value) {
    InterlockedExchange16((short*)target, value);
}

static int isFlagKey(const char *key) {
    static const char *keys[] = {
        "lag", "lag-inbound", "lag-outbound",
        "drop", "drop-inbound", "drop-outbound",
        "throttle", "throttle-inbound", "throttle-outbound", "throttle-drop",
        "ood", "ood-inbound", "ood-outbound",
        "duplicate", "duplicate-inbound", "duplicate-outbound",
        "tamper", "tamper-inbound", "tamper-outbound", "tamper-checksum",
        "reset", "reset-inbound", "reset-outbound",
        "bandwidth", "bandwidth-inbound", "bandwidth-outbound"
    };
    size_t ix;
    for (ix = 0; ix < sizeof(keys) / sizeof(keys[0]); ++ix) {
        if (strcmp(key, keys[ix]) == 0) return 1;
    }
    return 0;
}

static int isChanceKey(const char *key) {
    static const char *keys[] = {
        "drop-chance", "throttle-chance", "ood-chance", "duplicate-chance",
        "tamper-chance", "reset-chance"
    };
    size_t ix;
    for (ix = 0; ix < sizeof(keys) / sizeof(keys[0]); ++ix) {
        if (strcmp(key, keys[ix]) == 0) return 1;
    }
    return 0;
}

static int validateKeyValue(const ControlEntry *entry, short filteringRequested) {
    const char *key = entry->key;
    const char *value = entry->value;
    short flag;
    int number;

    if (strcmp(key, "filter") == 0) {
        const char *filterError = NULL;
        UINT errorPos = 0;
        if (value[0] == '\0') {
            if (filteringRequested) {
                setError("line %d: filter cannot be empty when filtering is on", entry->line);
                return 0;
            }
            return 1;
        }
        if (strlen(value) >= FILTER_BUFSIZE) {
            setError("line %d: filter is too long", entry->line);
            return 0;
        }
        if (!WinDivertHelperCompileFilter(value, WINDIVERT_LAYER_NETWORK, NULL, 0,
            &filterError, &errorPos)) {
            setError("line %d: invalid filter at %u: %s", entry->line,
                (unsigned int)errorPos, filterError ? filterError : "syntax error");
            return 0;
        }
        return 1;
    }
    if (strcmp(key, "filtering") == 0 || strcmp(key, "exit") == 0 || isFlagKey(key)) {
        if (!parseOn(value, &flag)) {
            setError("line %d: %s expects on/off, got '%s'", entry->line, key, value);
            return 0;
        }
        return 1;
    }
    if (isChanceKey(key)) {
        if (!parseChance(value, &flag)) {
            setError("line %d: %s expects a number in [0,100], got '%s'", entry->line, key, value);
            return 0;
        }
        return 1;
    }
    if (strcmp(key, "lag-time") == 0) {
        if (!parseInt(value, 0, 15000, &number)) goto invalidInt;
        return 1;
    }
    if (strcmp(key, "throttle-frame") == 0) {
        if (!parseInt(value, 0, 1000, &number)) goto invalidInt;
        return 1;
    }
    if (strcmp(key, "duplicate-count") == 0) {
        if (!parseInt(value, 2, 50, &number)) goto invalidInt;
        return 1;
    }
    if (strcmp(key, "bandwidth-limit") == 0) {
        if (!parseInt(value, 0, 99999, &number)) goto invalidInt;
        return 1;
    }
    setError("line %d: unknown key '%s'", entry->line, key);
    return 0;

invalidInt:
    setError("line %d: invalid integer for %s: '%s'", entry->line, key, value);
    return 0;
}

static void applyKeyValue(const char *key, const char *value) {
    short flag = 0;
    int number = 0;
    parseOn(value, &flag);

    if (strcmp(key, "lag") == 0) writeFlag(&lagEnabled, flag);
    else if (strcmp(key, "lag-inbound") == 0) writeFlag(&lagInbound, flag);
    else if (strcmp(key, "lag-outbound") == 0) writeFlag(&lagOutbound, flag);
    else if (strcmp(key, "lag-time") == 0) {
        parseInt(value, 0, 15000, &number);
        writeFlag(&lagTime, (short)number);
    } else if (strcmp(key, "drop") == 0) writeFlag(&dropEnabled, flag);
    else if (strcmp(key, "drop-inbound") == 0) writeFlag(&dropInbound, flag);
    else if (strcmp(key, "drop-outbound") == 0) writeFlag(&dropOutbound, flag);
    else if (strcmp(key, "drop-chance") == 0) parseChance(value, &dropChance);
    else if (strcmp(key, "throttle") == 0) writeFlag(&throttleEnabled, flag);
    else if (strcmp(key, "throttle-inbound") == 0) writeFlag(&throttleInbound, flag);
    else if (strcmp(key, "throttle-outbound") == 0) writeFlag(&throttleOutbound, flag);
    else if (strcmp(key, "throttle-chance") == 0) parseChance(value, &throttleChance);
    else if (strcmp(key, "throttle-frame") == 0) {
        parseInt(value, 0, 1000, &number);
        writeFlag(&throttleFrame, (short)number);
    } else if (strcmp(key, "throttle-drop") == 0) writeFlag(&throttleDropThrottled, flag);
    else if (strcmp(key, "ood") == 0) writeFlag(&oodEnabled, flag);
    else if (strcmp(key, "ood-inbound") == 0) writeFlag(&oodInbound, flag);
    else if (strcmp(key, "ood-outbound") == 0) writeFlag(&oodOutbound, flag);
    else if (strcmp(key, "ood-chance") == 0) parseChance(value, &oodChance);
    else if (strcmp(key, "duplicate") == 0) writeFlag(&dupEnabled, flag);
    else if (strcmp(key, "duplicate-inbound") == 0) writeFlag(&dupInbound, flag);
    else if (strcmp(key, "duplicate-outbound") == 0) writeFlag(&dupOutbound, flag);
    else if (strcmp(key, "duplicate-chance") == 0) parseChance(value, &dupChance);
    else if (strcmp(key, "duplicate-count") == 0) {
        parseInt(value, 2, 50, &number);
        writeFlag(&dupCount, (short)number);
    } else if (strcmp(key, "tamper") == 0) writeFlag(&tamperEnabled, flag);
    else if (strcmp(key, "tamper-inbound") == 0) writeFlag(&tamperInbound, flag);
    else if (strcmp(key, "tamper-outbound") == 0) writeFlag(&tamperOutbound, flag);
    else if (strcmp(key, "tamper-chance") == 0) parseChance(value, &tamperChance);
    else if (strcmp(key, "tamper-checksum") == 0) writeFlag(&tamperDoChecksum, flag);
    else if (strcmp(key, "reset") == 0) writeFlag(&resetEnabled, flag);
    else if (strcmp(key, "reset-inbound") == 0) writeFlag(&resetInbound, flag);
    else if (strcmp(key, "reset-outbound") == 0) writeFlag(&resetOutbound, flag);
    else if (strcmp(key, "reset-chance") == 0) parseChance(value, &resetChance);
    else if (strcmp(key, "bandwidth") == 0) writeFlag(&bandwidthEnabled, flag);
    else if (strcmp(key, "bandwidth-inbound") == 0) writeFlag(&bandwidthInbound, flag);
    else if (strcmp(key, "bandwidth-outbound") == 0) writeFlag(&bandwidthOutbound, flag);
    else if (strcmp(key, "bandwidth-limit") == 0) {
        parseInt(value, 0, 99999, &number);
        InterlockedExchange((LONG*)&bandwidthLimit, number);
    }
}

static int parseEntries(DWORD size, int *entryCount) {
    DWORD pos = 0;
    int count = 0;
    int lineNumber = 1;

    if (size >= 3 && (unsigned char)controlData[0] == 0xEF
        && (unsigned char)controlData[1] == 0xBB && (unsigned char)controlData[2] == 0xBF) {
        pos = 3;
    }
    while (pos < size) {
        DWORD start = pos;
        DWORD lineSize;
        char *line, *key, *value, *eq, *end;
        while (pos < size && controlData[pos] != '\n') ++pos;
        lineSize = pos - start;
        if (pos < size && controlData[pos] == '\n') ++pos;
        if (pos - start >= CONTROL_LINE_SIZE) {
            setError("line %d exceeds %d bytes including its line ending", lineNumber, CONTROL_LINE_SIZE - 1);
            return 0;
        }
        controlData[start + lineSize] = '\0';
        line = controlData + start;
        end = line + lineSize;
        while (end > line && isspace((unsigned char)end[-1])) --end;
        *end = '\0';
        key = line;
        while (isspace((unsigned char)*key)) ++key;
        if (*key == '\0' || *key == '#') {
            ++lineNumber;
            continue;
        }
        eq = strchr(key, '=');
        if (!eq) {
            setError("line %d: expected key=value", lineNumber);
            return 0;
        }
        *eq = '\0';
        value = eq + 1;
        while (isspace((unsigned char)*value)) ++value;
        end = eq;
        while (end > key && isspace((unsigned char)end[-1])) --end;
        *end = '\0';
        if (*key == '\0') {
            setError("line %d: empty key", lineNumber);
            return 0;
        }
        if (count >= CONTROL_MAX_ENTRIES) {
            setError("too many control entries (maximum %d)", CONTROL_MAX_ENTRIES);
            return 0;
        }
        controlEntries[count].key = key;
        controlEntries[count].value = value;
        controlEntries[count].line = lineNumber;
        ++count;
        ++lineNumber;
    }
    *entryCount = count;
    return 1;
}

static int readControlFile(DWORD *size, FILETIME *writeTime) {
    HANDLE file = CreateFileA(controlPath, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD bytesRead = 0;
    BY_HANDLE_FILE_INFORMATION info;
    BOOL ok;
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            hasLastContent = 0;
            return 0;
        }
        setError("cannot open control.txt (Windows error %lu)", error);
        return -1;
    }
    if (GetFileSize(file, NULL) > CONTROL_MAX_FILE_SIZE) {
        CloseHandle(file);
        setError("control.txt exceeds %d bytes", CONTROL_MAX_FILE_SIZE);
        return -1;
    }
    if (!GetFileInformationByHandle(file, &info)) {
        DWORD error = GetLastError();
        CloseHandle(file);
        setError("cannot inspect control.txt (Windows error %lu)", error);
        return -1;
    }
    *writeTime = info.ftLastWriteTime;
    ok = ReadFile(file, controlData, CONTROL_MAX_FILE_SIZE, &bytesRead, NULL);
    if (!ok) {
        DWORD error = GetLastError();
        CloseHandle(file);
        setError("cannot read control.txt (Windows error %lu)", error);
        return -1;
    }
    CloseHandle(file);
    controlData[bytesRead] = '\0';
    *size = bytesRead;
    return 1;
}

static ULONGLONG hashControlContent(DWORD size) {
    ULONGLONG hash = 1469598103934665603ULL;
    DWORD ix;
    for (ix = 0; ix < size; ++ix) {
        hash ^= (unsigned char)controlData[ix];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static void applyControlFile(DWORD size, FILETIME writeTime) {
    ULONGLONG hash = hashControlContent(size);
    int count = 0;
    int ix;
    int hasFilter = 0, hasFiltering = 0;
    short filteringRequested = controlRunning;
    short exitValue = 0;
    char error[MSG_BUFSIZE];

    if (hasLastContent && hash == lastContentHash && size == lastContentSize
        && CompareFileTime(&writeTime, &lastWriteTime) == 0) return;
    hasLastContent = 1;
    lastContentHash = hash;
    lastContentSize = size;
    lastWriteTime = writeTime;
    ++controlRevision;
    controlApplyState = "applying";
    controlLastError[0] = '\0';
    statusDirty = 1;

    if (!parseEntries(size, &count)) goto done;

    for (ix = 0; ix < count; ++ix) {
        if (strcmp(controlEntries[ix].key, "filtering") == 0) {
            parseOn(controlEntries[ix].value, &filteringRequested);
            hasFiltering = 1;
        }
    }
    for (ix = 0; ix < count; ++ix) {
        if (!validateKeyValue(&controlEntries[ix], filteringRequested)) goto done;
        if (strcmp(controlEntries[ix].key, "filter") == 0) hasFilter = 1;
    }

    for (ix = 0; ix < count; ++ix) {
        const char *key = controlEntries[ix].key;
        const char *value = controlEntries[ix].value;
        if (strcmp(key, "filter") == 0) {
            strncpy(controlFilterBuf, value, FILTER_BUFSIZE - 1);
            controlFilterBuf[FILTER_BUFSIZE - 1] = '\0';
        } else if (strcmp(key, "exit") == 0) {
            parseOn(value, &exitValue);
        } else if (strcmp(key, "filtering") != 0) {
            applyKeyValue(key, value);
        }
    }

    if (exitValue) {
        exitRequested = 1;
    } else if (hasFilter || hasFiltering) {
        error[0] = '\0';
        if (!controlApplyFiltering(hasFilter ? controlFilterBuf : NULL, filteringRequested, error)) {
            setError("%s", error[0] ? error : "failed to apply filtering state");
            goto done;
        }
    }
    controlApplyState = "ok";

done:
    controlAppliedRevision = controlRevision;
    statusDirty = 1;
}

static void writeStatusFile() {
    FILE *f = fopen(statusTmpPath, "w");
    if (!f) return;
    fprintf(f, "pid=%lu\n", (unsigned long)GetCurrentProcessId());
    fprintf(f, "running=%s\n", controlRunning ? "yes" : "no");
    fprintf(f, "filter=%s\n", controlRunning ? controlRunningFilter : "");
    fprintf(f, "revision=%lu applied_revision=%lu apply_state=%s\n",
        (unsigned long)controlRevision, (unsigned long)controlAppliedRevision, controlApplyState);
    fprintf(f, "last_error=%s\n", controlLastError);
    fprintf(f, "lag=%s lag-inbound=%s lag-outbound=%s lag-time=%d\n",
        lagEnabled ? "on" : "off", lagInbound ? "on" : "off",
        lagOutbound ? "on" : "off", lagTime);
    fprintf(f, "drop=%s drop-inbound=%s drop-outbound=%s drop-chance=%.2f\n",
        dropEnabled ? "on" : "off", dropInbound ? "on" : "off",
        dropOutbound ? "on" : "off", dropChance / 100.0);
    fprintf(f, "throttle=%s throttle-inbound=%s throttle-outbound=%s throttle-chance=%.2f throttle-frame=%d throttle-drop=%s\n",
        throttleEnabled ? "on" : "off", throttleInbound ? "on" : "off",
        throttleOutbound ? "on" : "off", throttleChance / 100.0,
        throttleFrame, throttleDropThrottled ? "on" : "off");
    fprintf(f, "ood=%s ood-inbound=%s ood-outbound=%s ood-chance=%.2f\n",
        oodEnabled ? "on" : "off", oodInbound ? "on" : "off",
        oodOutbound ? "on" : "off", oodChance / 100.0);
    fprintf(f, "duplicate=%s duplicate-inbound=%s duplicate-outbound=%s duplicate-chance=%.2f duplicate-count=%d\n",
        dupEnabled ? "on" : "off", dupInbound ? "on" : "off",
        dupOutbound ? "on" : "off", dupChance / 100.0, dupCount);
    fprintf(f, "tamper=%s tamper-inbound=%s tamper-outbound=%s tamper-chance=%.2f tamper-checksum=%s\n",
        tamperEnabled ? "on" : "off", tamperInbound ? "on" : "off",
        tamperOutbound ? "on" : "off", tamperChance / 100.0,
        tamperDoChecksum ? "on" : "off");
    fprintf(f, "reset=%s reset-inbound=%s reset-outbound=%s reset-chance=%.2f\n",
        resetEnabled ? "on" : "off", resetInbound ? "on" : "off",
        resetOutbound ? "on" : "off", resetChance / 100.0);
    fprintf(f, "bandwidth=%s bandwidth-inbound=%s bandwidth-outbound=%s bandwidth-limit=%d\n",
        bandwidthEnabled ? "on" : "off", bandwidthInbound ? "on" : "off",
        bandwidthOutbound ? "on" : "off", (int)bandwidthLimit);
    fprintf(f, "recv_total=%ld send_total=%ld send_fail_total=%ld\n",
        (long)recvTotal, (long)sendTotal, (long)sendFailTotal);
    fprintf(f, "drop_total=%ld dup_total=%ld tamper_total=%ld reset_total=%ld bandwidth_drop_total=%ld\n",
        (long)dropTotal, (long)dupTotal, (long)tamperTotal,
        (long)resetTotal, (long)bandwidthDropTotal);
    if (ferror(f) || fclose(f) != 0) return;
    if (!MoveFileExA(statusTmpPath, statusPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        LOG("Failed to replace status file (%lu)", GetLastError());
    }
}

void controlStart() {
    char path[MAX_PATH];
    char *p;
    GetModuleFileNameA(NULL, path, MAX_PATH);
    p = strrchr(path, '\\');
    if (!p) p = strrchr(path, '/');
    if (!p) p = path - 1;
    strcpy(controlPath, path);
    strcpy(controlPath + (p + 1 - path), CONTROL_FILE);
    strcpy(statusPath, path);
    strcpy(statusPath + (p + 1 - path), STATUS_FILE);
    strcpy(statusTmpPath, path);
    strcpy(statusTmpPath + (p + 1 - path), STATUS_TMP_FILE);
    writeStatusFile();
}

void controlPoll() {
    DWORD now = GetTickCount();
    DWORD size = 0;
    FILETIME writeTime = {0, 0};
    int readResult = readControlFile(&size, &writeTime);
    if (readResult > 0) applyControlFile(size, writeTime);
    if (statusDirty || now - lastStatusTick >= STATUS_WRITE_MS) {
        lastStatusTick = now;
        statusDirty = 0;
        writeStatusFile();
    }
}

void controlStop() {
    writeStatusFile();
}
