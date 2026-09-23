// 运行时控制通道：后台线程轮询 clumsy.exe 同目录的 control.txt，
// mtime 变化时重读并应用键值（幂等，文件可常驻、改写即生效）。
// 模块参数直接原子写入模块变量——与 GUI 输入走同一条写路径（volatile short +
// InterlockedExchange16），包处理热路径零改动；GUI 显示不回填，控制文件为权威。
// 启停/换过滤不能在控制线程直接做（divert 与 IUP 仅主线程触碰），经 controlPending
// 标志交给主线程的常驻定时器执行。每秒把运行状态与累计生效计数经临时文件+替换
// 原子回写 status.txt，供测试脚本对账。
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <Windows.h>
#include "common.h"

#define CONTROL_FILE "control.txt"
#define STATUS_FILE "status.txt"
#define STATUS_TMP_FILE "status.txt.tmp"
#define CONTROL_POLL_MS 200
#define STATUS_WRITE_MS 1000
#define CONTROL_LINE_SIZE 512

// 主线程消费的请求状态（controlFilterBuf 仅控制线程写；
// controlRunning/controlRunningFilter 仅主线程写，控制线程只读）
volatile short controlPending = 0;
volatile short controlFilteringOn = 0;
volatile short controlRunning = 0;
volatile short controlExitRequest = 0;
char controlFilterBuf[FILTER_BUFSIZE] = "";
char controlRunningFilter[FILTER_BUFSIZE] = "";

static HANDLE controlThread = NULL;
static volatile short controlStopFlag = 0;
static char controlPath[MAX_PATH], statusPath[MAX_PATH], statusTmpPath[MAX_PATH];

// on/1/true/yes 视为开，其余视为关（大小写不敏感）
static int ciOn(const char *val) {
    static const char *onWords[] = {"on", "1", "true", "yes"};
    int ix;
    for (ix = 0; ix < 4; ++ix) {
        if (_stricmp(val, onWords[ix]) == 0) return 1;
    }
    return 0;
}

// 百分数（支持小数）夹到 [0,100] 再放大为 [0,10000]，与 GUI chance 输入一致
static short clampChance(const char *val) {
    double v = atof(val);
    if (v < 0.0) v = 0.0;
    if (v > 100.0) v = 100.0;
    return (short)(v * 100 + 0.5);
}

static short clampInt(const char *val, int lo, int hi) {
    int v = atoi(val);
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return (short)v;
}

static void writeFlag(volatile short *target, short value) {
    InterlockedExchange16((short*)target, value);
}

// 键值应用。各数值的夹限与 GUI 各输入框的 INTEGER_MAX/MIN 保持一致。
// 未知键静默忽略（手工编辑容错）。
static void applyKeyValue(const char *key, const char *val) {
    if (strcmp(key, "filter") == 0) {
        strncpy(controlFilterBuf, val, FILTER_BUFSIZE - 1);
        controlFilterBuf[FILTER_BUFSIZE - 1] = '\0';
    } else if (strcmp(key, "filtering") == 0) {
        controlFilteringOn = ciOn(val) ? 1 : 0;
        InterlockedExchange16(&controlPending, 1);
    } else if (strcmp(key, "exit") == 0) {
        if (ciOn(val)) controlExitRequest = 1;
    } else if (strcmp(key, "lag") == 0) {
        writeFlag(&lagEnabled, ciOn(val));
    } else if (strcmp(key, "lag-inbound") == 0) {
        writeFlag(&lagInbound, ciOn(val));
    } else if (strcmp(key, "lag-outbound") == 0) {
        writeFlag(&lagOutbound, ciOn(val));
    } else if (strcmp(key, "lag-time") == 0) {
        writeFlag(&lagTime, clampInt(val, 0, 15000));
    } else if (strcmp(key, "drop") == 0) {
        writeFlag(&dropEnabled, ciOn(val));
    } else if (strcmp(key, "drop-inbound") == 0) {
        writeFlag(&dropInbound, ciOn(val));
    } else if (strcmp(key, "drop-outbound") == 0) {
        writeFlag(&dropOutbound, ciOn(val));
    } else if (strcmp(key, "drop-chance") == 0) {
        writeFlag(&dropChance, clampChance(val));
    } else if (strcmp(key, "throttle") == 0) {
        writeFlag(&throttleEnabled, ciOn(val));
    } else if (strcmp(key, "throttle-inbound") == 0) {
        writeFlag(&throttleInbound, ciOn(val));
    } else if (strcmp(key, "throttle-outbound") == 0) {
        writeFlag(&throttleOutbound, ciOn(val));
    } else if (strcmp(key, "throttle-chance") == 0) {
        writeFlag(&throttleChance, clampChance(val));
    } else if (strcmp(key, "throttle-frame") == 0) {
        writeFlag(&throttleFrame, clampInt(val, 0, 1000));
    } else if (strcmp(key, "throttle-drop") == 0) {
        writeFlag(&throttleDropThrottled, ciOn(val));
    } else if (strcmp(key, "ood") == 0) {
        writeFlag(&oodEnabled, ciOn(val));
    } else if (strcmp(key, "ood-inbound") == 0) {
        writeFlag(&oodInbound, ciOn(val));
    } else if (strcmp(key, "ood-outbound") == 0) {
        writeFlag(&oodOutbound, ciOn(val));
    } else if (strcmp(key, "ood-chance") == 0) {
        writeFlag(&oodChance, clampChance(val));
    } else if (strcmp(key, "duplicate") == 0) {
        writeFlag(&dupEnabled, ciOn(val));
    } else if (strcmp(key, "duplicate-inbound") == 0) {
        writeFlag(&dupInbound, ciOn(val));
    } else if (strcmp(key, "duplicate-outbound") == 0) {
        writeFlag(&dupOutbound, ciOn(val));
    } else if (strcmp(key, "duplicate-chance") == 0) {
        writeFlag(&dupChance, clampChance(val));
    } else if (strcmp(key, "duplicate-count") == 0) {
        writeFlag(&dupCount, clampInt(val, 2, 50));
    } else if (strcmp(key, "tamper") == 0) {
        writeFlag(&tamperEnabled, ciOn(val));
    } else if (strcmp(key, "tamper-inbound") == 0) {
        writeFlag(&tamperInbound, ciOn(val));
    } else if (strcmp(key, "tamper-outbound") == 0) {
        writeFlag(&tamperOutbound, ciOn(val));
    } else if (strcmp(key, "tamper-chance") == 0) {
        writeFlag(&tamperChance, clampChance(val));
    } else if (strcmp(key, "tamper-checksum") == 0) {
        writeFlag(&tamperDoChecksum, ciOn(val));
    } else if (strcmp(key, "reset") == 0) {
        writeFlag(&resetEnabled, ciOn(val));
    } else if (strcmp(key, "reset-inbound") == 0) {
        writeFlag(&resetInbound, ciOn(val));
    } else if (strcmp(key, "reset-outbound") == 0) {
        writeFlag(&resetOutbound, ciOn(val));
    } else if (strcmp(key, "reset-chance") == 0) {
        writeFlag(&resetChance, clampChance(val));
    } else if (strcmp(key, "bandwidth") == 0) {
        writeFlag(&bandwidthEnabled, ciOn(val));
    } else if (strcmp(key, "bandwidth-inbound") == 0) {
        writeFlag(&bandwidthInbound, ciOn(val));
    } else if (strcmp(key, "bandwidth-outbound") == 0) {
        writeFlag(&bandwidthOutbound, ciOn(val));
    } else if (strcmp(key, "bandwidth-limit") == 0) {
        int v = atoi(val);
        if (v < 0) v = 0;
        if (v > 99999) v = 99999;
        InterlockedExchange((LONG*)&bandwidthLimit, v);
    }
}

static void applyControlFile() {
    FILE *f = fopen(controlPath, "r");
    char line[CONTROL_LINE_SIZE];
    if (!f) return;
    while (fgets(line, CONTROL_LINE_SIZE, f)) {
        char *key, *val, *eq, *end;
        end = line + strlen(line);
        while (end > line && isspace((unsigned char)end[-1])) *--end = '\0';
        key = line;
        while (isspace((unsigned char)*key)) ++key;
        if (*key == '\0' || *key == '#') continue;
        eq = strchr(key, '=');
        if (!eq) continue;
        *eq = '\0';
        val = eq + 1;
        while (isspace((unsigned char)*val)) ++val;
        end = eq;
        while (end > key && isspace((unsigned char)end[-1])) *--end = '\0';
        applyKeyValue(key, val);
    }
    fclose(f);
}

static void writeStatusFile() {
    FILE *f = fopen(statusTmpPath, "w");
    if (!f) return;
    fprintf(f, "running=%s\n", controlRunning ? "yes" : "no");
    fprintf(f, "filter=%s\n", controlRunning ? controlRunningFilter : "");
    fprintf(f, "lag=%s lag-time=%d\n", lagEnabled ? "on" : "off", lagTime);
    fprintf(f, "drop=%s drop-chance=%.1f\n", dropEnabled ? "on" : "off", dropChance / 100.0);
    fprintf(f, "throttle=%s throttle-frame=%d throttle-drop=%s\n",
        throttleEnabled ? "on" : "off", throttleFrame, throttleDropThrottled ? "on" : "off");
    fprintf(f, "ood=%s ood-chance=%.1f\n", oodEnabled ? "on" : "off", oodChance / 100.0);
    fprintf(f, "duplicate=%s duplicate-count=%d\n", dupEnabled ? "on" : "off", dupCount);
    fprintf(f, "tamper=%s\n", tamperEnabled ? "on" : "off");
    fprintf(f, "reset=%s reset-chance=%.1f\n", resetEnabled ? "on" : "off", resetChance / 100.0);
    fprintf(f, "bandwidth=%s bandwidth-limit=%d\n",
        bandwidthEnabled ? "on" : "off", (int)bandwidthLimit);
    fprintf(f, "drop_total=%ld dup_total=%ld tamper_total=%ld reset_total=%ld bandwidth_drop_total=%ld\n",
        (long)dropTotal, (long)dupTotal, (long)tamperTotal,
        (long)resetTotal, (long)bandwidthDropTotal);
    fclose(f);
    MoveFileExA(statusTmpPath, statusPath, MOVEFILE_REPLACE_EXISTING);
}

static DWORD WINAPI controlLoop(LPVOID arg) {
    FILETIME lastMtime;
    FILETIME zeroTime = {0, 0};
    DWORD lastStatusTick = 0;
    UNREFERENCED_PARAMETER(arg);
    lastMtime = zeroTime; // 初次轮询即读取已存在的 control.txt（支持启动即生效）
    while (!controlStopFlag) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        DWORD now = GetTickCount();
        if (GetFileAttributesExA(controlPath, GetFileExInfoStandard, &fad)) {
            if (CompareFileTime(&fad.ftLastWriteTime, &lastMtime) != 0) {
                lastMtime = fad.ftLastWriteTime;
                applyControlFile();
            }
        }
        if (now - lastStatusTick >= STATUS_WRITE_MS) {
            lastStatusTick = now;
            writeStatusFile();
        }
        Sleep(CONTROL_POLL_MS);
    }
    return 0;
}

void controlStart() {
    char path[MAX_PATH];
    char *p;
    GetModuleFileNameA(NULL, path, MAX_PATH);
    p = strrchr(path, '\\');
    if (!p) p = strrchr(path, '/');
    strcpy(controlPath, path);
    strcpy(controlPath + (p + 1 - path), CONTROL_FILE);
    strcpy(statusPath, path);
    strcpy(statusPath + (p + 1 - path), STATUS_FILE);
    strcpy(statusTmpPath, path);
    strcpy(statusTmpPath + (p + 1 - path), STATUS_TMP_FILE);
    controlThread = CreateThread(NULL, 0, controlLoop, NULL, 0, NULL);
}

void controlStop() {
    if (!controlThread) return;
    controlStopFlag = 1;
    WaitForSingleObject(controlThread, INFINITE);
    CloseHandle(controlThread);
    controlThread = NULL;
}
