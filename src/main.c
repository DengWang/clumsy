#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <process.h>
#include <stdint.h>
#include <Windows.h>
#include "iup.h"
#include "common.h"
#include "filter_builder.h"

// ! the order decides which module get processed first
Module* modules[MODULE_CNT] = {
    &lagModule,
    &dropModule,
    &throttleModule,
    &dupModule,
    &oodModule,
    &tamperModule,
    &resetModule,
	&bandwidthModule,
};

volatile short sendState = SEND_STATUS_NONE;

// global iup handlers
static Ihandle *dialog, *topFrame, *bottomFrame, *scenarioFrame, *builderFrame;
static Ihandle *builderUdpToggle, *builderTcpToggle, *builderDirectionList, *builderRuleOperatorList;
static Ihandle *builderAddressInput, *builderAddressRoleList, *builderPortInput, *builderPortRoleList;
static Ihandle *builderAddButton, *builderGenerateButton, *builderClearButton, *builderResolveButton, *builderDeleteButton;
static Ihandle *builderRulesText;
static FilterBuilderInput builderInput;
static Ihandle *statusLabel, *statusSummaryLabel, *counterSummaryLabel, *inputHintLabel;
static Ihandle *filterText, *filterButton;
static Ihandle *presetSelectList, *presetApplyButton, *presetTimedButton, *durationInput, *restoreButton;
Ihandle *filterSelectList;
// timer to update icons
static Ihandle *stateIcon;
static Ihandle *timer;
static Ihandle *timeout = NULL;
// 常驻定时器：消费控制通道（control.c）的启停请求；图标定时器只在过滤中运行，不够用
static Ihandle *controlTimer;
// 主线程维护的当前过滤状态，供控制请求的比对与 status 回写
static short filteringActive = 0;
static int showingControlError = 0;

void showStatus(const char *line);
static int uiOnDialogShow(Ihandle *ih, int state);
static int uiStopCb(Ihandle *ih);
static int uiStartCb(Ihandle *ih);
static int uiTimerCb(Ihandle *ih);
static int uiTimeoutCb(Ihandle *ih);
static int uiControlTimerCb(Ihandle *ih);
static void stopFiltering(void);
static int uiListSelectCb(Ihandle *ih, char *text, int item, int state);
static int uiFilterTextCb(Ihandle *ih);
static int uiBuilderResolveCb(Ihandle *ih);
static int uiBuilderAddRuleCb(Ihandle *ih);
static int uiBuilderDeleteRuleCb(Ihandle *ih);
static int uiBuilderGenerateCb(Ihandle *ih);
static int uiBuilderClearCb(Ihandle *ih);
static int uiBuilderInputCb(Ihandle *ih);
static int uiBuilderRoleActionCb(Ihandle *ih, char *text, int item, int state);
static int uiBuilderCombineActionCb(Ihandle *ih, char *text, int item, int state);
static int uiBuilderProtocolActionCb(Ihandle *ih, int state);
static void updateBuilderRulesText(void);
static int uiPresetApplyCb(Ihandle *ih);
static int uiPresetTimedCb(Ihandle *ih);
static int uiPresetSelectCb(Ihandle *ih, char *text, int item, int state);
static void uiShowPresetSnapshot(const ControlSnapshot *snapshot);
static int uiDurationInputCb(Ihandle *ih);
static void pollBuilderJob(void);
static void validateFilterInput(void);
static BOOL normalizeFilter(const char *input, char output[]);
static void updateStatusSummary(void);
static void applyPresetWithDuration(DWORD durationMs);
static void uiSetupModule(Module *module, Ihandle *parent);

// serializing config files using a stupid custom format
#define CONFIG_FILE L"config.txt"
#define CONFIG_MAX_RECORDS 64
#define CONFIG_BUF_SIZE 4096
typedef struct {
    char* filterName;
    char* filterValue;
} filterRecord;
UINT filtersSize;
filterRecord filters[CONFIG_MAX_RECORDS] = {0};
char configBuf[CONFIG_BUF_SIZE+2]; // add some padding to write \n
BOOL parameterized = 0; // parameterized flag, means reading args from command line

// loading up filters and fill in
void loadConfig() {
    wchar_t path[MAX_PATH];
    FILE *f = appSidecarPath(CONFIG_FILE, path, MAX_PATH) ? _wfopen(path, L"r") : NULL;
    if (f) {
        size_t len;
        char *current, *last;
        len = fread(configBuf, sizeof(char), CONFIG_BUF_SIZE, f);
        if (len == CONFIG_BUF_SIZE) {
            LOG("Config file is larger than %d bytes, get truncated.", CONFIG_BUF_SIZE);
        }
        // always patch in a newline at the end to ease parsing
        configBuf[len] = '\n';
        configBuf[len+1] = '\0';

        // parse out the kv pairs. isn't quite safe
        filtersSize = 0;
        last = current = configBuf;
        do {
            // eat up empty lines
EAT_SPACE:  while (isspace((unsigned char)*current)) { ++current; }
            if (*current == '#') {
                current = strchr(current, '\n');
                if (!current) break;
                current = current + 1;
                goto EAT_SPACE;
            }

            // now we can start
            last = current;
            current = strchr(last, ':');
            if (!current) break;
            *current = '\0';
            filters[filtersSize].filterName = last;
            current += 1;
            while (isspace((unsigned char)*current)) { ++current; } // eat potential space after :
            last = current;
            current = strchr(last, '\n');
            if (!current) break;
            filters[filtersSize].filterValue = last;
            *current = '\0';
            if (*(current-1) == '\r') *(current-1) = 0;
            last = current = current + 1;
            ++filtersSize;
        } while (filtersSize < CONFIG_MAX_RECORDS && last - configBuf < CONFIG_BUF_SIZE);
        fclose(f);
        LOG("Loaded %u records.", filtersSize);
    }

    if (!f || filtersSize == 0)
    {
        LOG("Failed to load from config. Fill in a simple one.");
        // config is missing or ill-formed. fill in some simple ones
        filters[filtersSize].filterName = "loopback packets";
        filters[filtersSize].filterValue = "outbound and ip.DstAddr >= 127.0.0.1 and ip.DstAddr <= 127.255.255.255";
        filtersSize = 1;
    }
}

void init(int argc, char* argv[]) {
    UINT ix;
    Ihandle *topVbox, *bottomVbox, *dialogVBox, *controlHbox, *scenarioVbox;
    Ihandle *noneIcon, *doingIcon, *errorIcon;
    char* arg_value = NULL;

    memset(&builderInput, 0, sizeof(builderInput));
    builderInput.direction = FILTER_DIRECTION_BOTH;

    // fill in config
    loadConfig();

    // iup inits：旧版 Windows 驱动使用系统 ANSI，构建时把 UTF-8 源码转为 GBK
    IupOpen(&argc, &argv);

    // this is so easy to get wrong so it's pretty worth noting in the program
    statusLabel = IupLabel("提示：回环包只能使用 outbound 过滤，双向流量都呈现为 outbound。\n"
        "过滤表达式需显式包含 loopback；running=yes 但接收计数不增长时，请检查协议、端口和方向。");
    IupSetAttribute(statusLabel, "EXPAND", "HORIZONTAL");
    IupSetAttribute(statusLabel, "PADDING", "8x8");

    topFrame = IupFrame(
        topVbox = IupVbox(
            filterText = IupMultiLine(NULL),
            IupLabel("常用写法：outbound and loopback and udp and (udp.DstPort == 5056 or udp.SrcPort == 5056)\n"
                "回环必须包含 outbound 和 loopback；多行内容会在启动前整理为单行。"),
            controlHbox = IupHbox(
                stateIcon = IupLabel(NULL),
                filterButton = IupButton("开始", NULL),
                IupFill(),
                IupLabel("过滤预设:  "),
                filterSelectList = IupList(NULL),
                NULL
            ),
            NULL
        )
    );

    // parse arguments and set globals *before* setting up UI.
    // arguments can be read and set after callbacks are setup
    // FIXME as Release is built as WindowedApp, stdout/stderr won't show
    LOG("argc: %d", argc);
    if (argc > 1) {
        if (!parseArgs(argc, argv)) {
            fprintf(stderr, "invalid argument count. ensure you're using options as \"--drop on\"");
            exit(-1); // fail fast.
        }
        parameterized = 1;
    }

    IupSetAttribute(topFrame, "TITLE", "过滤目标");
    IupSetAttribute(topFrame, "EXPAND", "HORIZONTAL");
    IupSetAttribute(filterText, "EXPAND", "HORIZONTAL");
    IupSetAttribute(filterText, "VISIBLELINES", "4");
    IupSetAttribute(filterText, "WORDWRAP", "YES");
    IupSetAttribute(filterText, INPUT_HINT_KIND, "filter");
    IupSetAttribute(filterText, "TIP", "示例: outbound and loopback and udp and (udp.DstPort == 5056 or udp.SrcPort == 5056)");
    IupSetCallback(filterText, "VALUECHANGED_CB", (Icallback)uiFilterTextCb);
    IupSetAttribute(filterButton, "PADDING", "8x");
    IupSetCallback(filterButton, "ACTION", uiStartCb);
    IupSetAttribute(topVbox, "NCMARGIN", "4x4");
    IupSetAttribute(topVbox, "NCGAP", "4x2");
    IupSetAttribute(controlHbox, "ALIGNMENT", "ACENTER");

    // setup state icon
    IupSetAttribute(stateIcon, "IMAGE", "none_icon");
    IupSetAttribute(stateIcon, "PADDING", "4x");

    // fill in options and setup callback
    IupSetAttribute(filterSelectList, "VISIBLECOLUMNS", "24");
    IupSetAttribute(filterSelectList, "TIP", "选择过滤目标；只修改过滤表达式，不会自动开始注入");
    IupSetAttribute(filterSelectList, "DROPDOWN", "YES");
    for (ix = 0; ix < filtersSize; ++ix) {
        char ixBuf[4];
        sprintf(ixBuf, "%d", ix+1); // ! staring from 1, following lua indexing
        IupStoreAttribute(filterSelectList, ixBuf, filters[ix].filterName);
    }
    IupSetAttribute(filterSelectList, "VALUE", "1");
    IupSetCallback(filterSelectList, "ACTION", (Icallback)uiListSelectCb);
    // set filter text value since the callback won't take effect before main loop starts
    IupSetAttribute(filterText, "VALUE", filters[0].filterValue);

    builderFrame = IupFrame(
        IupVbox(
            IupHbox(
                IupLabel("协议:"),
                builderUdpToggle = IupToggle("UDP", NULL),
                builderTcpToggle = IupToggle("TCP", NULL),
                IupLabel("方向:"),
                builderDirectionList = IupList(NULL),
                IupLabel("组合:"),
                builderRuleOperatorList = IupList(NULL),
                NULL
            ),
            IupHbox(
                IupLabel("地址:"),
                builderAddressInput = IupText(NULL),
                builderAddressRoleList = IupList(NULL),
                builderResolveButton = IupButton("解析并填入", NULL),
                NULL
            ),
            IupHbox(
                IupLabel("端口:"),
                builderPortInput = IupText(NULL),
                builderPortRoleList = IupList(NULL),
                builderAddButton = IupButton("添加规则", NULL),
                builderDeleteButton = IupButton("删除末条", NULL),
                builderGenerateButton = IupButton("生成原始表达式", NULL),
                builderClearButton = IupButton("清空", NULL),
                NULL
            ),
            builderRulesText = IupMultiLine(NULL),
            NULL
        )
    );
    IupSetAttribute(builderFrame, "TITLE", "选项构建（仅生成原始表达式，不自动启动）");
    IupSetAttribute(builderUdpToggle, "VALUE", "ON");
    IupSetCallback(builderUdpToggle, "ACTION", (Icallback)uiBuilderProtocolActionCb);
    IupSetCallback(builderTcpToggle, "ACTION", (Icallback)uiBuilderProtocolActionCb);
    IupSetAttribute(builderDirectionList, "1", "双向");
    IupSetAttribute(builderDirectionList, "2", "仅出站");
    IupSetAttribute(builderDirectionList, "3", "仅入站");
    IupSetAttribute(builderDirectionList, "VALUE", "1");
    IupSetAttribute(builderDirectionList, "DROPDOWN", "YES");
    IupSetAttribute(builderDirectionList, "VISIBLECOLUMNS", "12");
    IupSetAttribute(builderRuleOperatorList, "1", "任一规则(OR)");
    IupSetAttribute(builderRuleOperatorList, "2", "全部满足(AND)");
    IupSetAttribute(builderRuleOperatorList, "VALUE", "1");
    IupSetAttribute(builderRuleOperatorList, "DROPDOWN", "YES");
    IupSetAttribute(builderRuleOperatorList, "VISIBLECOLUMNS", "16");
    IupSetCallback(builderRuleOperatorList, "ACTION", (Icallback)uiBuilderCombineActionCb);
    IupSetAttribute(builderAddressInput, "EXPAND", "HORIZONTAL");
    IupSetAttribute(builderAddressInput, "VALUE", "localhost");
    IupSetAttribute(builderAddressInput, "TIP", "IP 或域名，逗号/空格分隔；留空表示任意地址");
    IupSetAttribute(builderAddressRoleList, "1", "双向地址");
    IupSetAttribute(builderAddressRoleList, "2", "源地址");
    IupSetAttribute(builderAddressRoleList, "3", "目的地址");
    IupSetAttribute(builderAddressRoleList, "VALUE", "1");
    IupSetAttribute(builderAddressRoleList, "DROPDOWN", "YES");
    IupSetAttribute(builderAddressRoleList, "VISIBLECOLUMNS", "12");
    IupSetCallback(builderAddressRoleList, "ACTION", (Icallback)uiBuilderRoleActionCb);
    IupSetAttribute(builderPortInput, "VISIBLECOLUMNS", "10");
    IupSetAttribute(builderPortInput, "VALUE", "5056");
    IupSetAttribute(builderPortInput, "TIP", "单端口、逗号列表或范围，如 80,443、8000-9000");
    IupSetAttribute(builderPortRoleList, "1", "双向端口");
    IupSetAttribute(builderPortRoleList, "2", "源端口");
    IupSetAttribute(builderPortRoleList, "3", "目的端口");
    IupSetAttribute(builderPortRoleList, "VALUE", "1");
    IupSetAttribute(builderPortRoleList, "DROPDOWN", "YES");
    IupSetAttribute(builderPortRoleList, "VISIBLECOLUMNS", "12");
    IupSetCallback(builderPortRoleList, "ACTION", (Icallback)uiBuilderRoleActionCb);
    IupSetAttribute(builderRulesText, "VISIBLELINES", "3");
    IupSetAttribute(builderRulesText, "READONLY", "YES");
    IupSetAttribute(builderRulesText, "EXPAND", "HORIZONTAL");
    IupSetCallback(builderResolveButton, "ACTION", uiBuilderResolveCb);
    IupSetCallback(builderAddressInput, "VALUECHANGED_CB", uiBuilderInputCb);
    IupSetCallback(builderPortInput, "VALUECHANGED_CB", uiBuilderInputCb);
    IupSetCallback(builderAddButton, "ACTION", uiBuilderAddRuleCb);
    IupSetCallback(builderDeleteButton, "ACTION", uiBuilderDeleteRuleCb);
    IupSetCallback(builderGenerateButton, "ACTION", uiBuilderGenerateCb);
    IupSetCallback(builderClearButton, "ACTION", uiBuilderClearCb);

    // functionalities frame 
    bottomFrame = IupFrame(
        bottomVbox = IupVbox(
            NULL
        )
    );
    IupSetAttribute(bottomFrame, "TITLE", "高级参数（直接生效）");
    IupSetAttribute(bottomVbox, "NCMARGIN", "4x4");
    IupSetAttribute(bottomVbox, "NCGAP", "4x2");

    // create icons
    noneIcon = IupImage(8, 8, icon8x8);
    doingIcon = IupImage(8, 8, icon8x8);
    errorIcon = IupImage(8, 8, icon8x8);
    IupSetAttribute(noneIcon, "0", "BGCOLOR");
    IupSetAttribute(noneIcon, "1", "224 224 224");
    IupSetAttribute(doingIcon, "0", "BGCOLOR");
    IupSetAttribute(doingIcon, "1", "109 170 44");
    IupSetAttribute(errorIcon, "0", "BGCOLOR");
    IupSetAttribute(errorIcon, "1", "208 70 72");
    IupSetHandle("none_icon", noneIcon);
    IupSetHandle("doing_icon", doingIcon);
    IupSetHandle("error_icon", errorIcon);

    // setup module uis
    for (ix = 0; ix < MODULE_CNT; ++ix) {
        uiSetupModule(*(modules+ix), bottomVbox);
    }

    scenarioFrame = IupFrame(
        scenarioVbox = IupVbox(
            IupHbox(
                presetSelectList = IupList(NULL),
                presetApplyButton = IupButton("应用并启动", NULL),
                IupLabel(" 时长(秒):"),
                durationInput = IupText(NULL),
                presetTimedButton = IupButton("定时应用", NULL),
                restoreButton = IupButton("停止并恢复", NULL),
                NULL
            ),
            statusSummaryLabel = IupLabel("已停止 | 自定义"),
            counterSummaryLabel = IupLabel("接收 +0 | 丢包 +0 | 重发失败 +0"),
            NULL
        )
    );
    IupSetAttribute(scenarioFrame, "TITLE", "弱网场景");
    IupSetAttribute(scenarioVbox, "NCMARGIN", "4x4");
    IupSetAttribute(scenarioVbox, "NCGAP", "4x2");
    IupSetAttribute(presetSelectList, "VISIBLECOLUMNS", "22");
    IupSetAttribute(presetSelectList, "TIP", "选择弱网场景；只有点击应用按钮才会改变网络");
    IupSetAttribute(presetSelectList, "DROPDOWN", "YES");
    for (ix = 0; ix < controlPresetCount(); ++ix) {
        char ixBuf[4];
        sprintf(ixBuf, "%d", ix + 1);
        IupStoreAttribute(presetSelectList, ixBuf, controlPresetName((int)ix));
    }
    IupSetAttribute(presetSelectList, "VALUE", "5");
    IupSetCallback(presetSelectList, "ACTION", (Icallback)uiPresetSelectCb);
    IupSetCallback(presetApplyButton, "ACTION", uiPresetApplyCb);
    IupSetCallback(presetTimedButton, "ACTION", uiPresetTimedCb);
    IupSetCallback(restoreButton, "ACTION", uiStopCb);
    IupSetAttribute(presetApplyButton, "PADDING", "8x");
    IupSetAttribute(presetTimedButton, "PADDING", "8x");
    IupSetAttribute(restoreButton, "PADDING", "8x");
    IupSetAttribute(durationInput, "VISIBLECOLUMNS", "4");
    IupSetAttribute(durationInput, "VALUE", "10");
    IupSetAttribute(durationInput, INPUT_HINT_KIND, "duration");
    IupSetAttribute(durationInput, "TIP", "定时秒数，范围 1~86400；到期自动停滤");
    IupSetCallback(durationInput, "VALUECHANGED_CB", uiDurationInputCb);
    IupSetAttribute(statusSummaryLabel, "EXPAND", "HORIZONTAL");
    IupSetAttribute(counterSummaryLabel, "EXPAND", "HORIZONTAL");

    inputHintLabel = IupLabel("填写提示：选择过滤目标和场景，输入错误会显示在这里。");
    IupSetAttribute(inputHintLabel, "EXPAND", "HORIZONTAL");
    IupSetAttribute(inputHintLabel, "PADDING", "4x4");

    // dialog
    dialog = IupDialog(
        dialogVBox = IupVbox(
            topFrame,
            builderFrame,
            inputHintLabel,
            scenarioFrame,
            bottomFrame,
            statusLabel,
            NULL
        )
    );

    IupSetAttribute(dialog, "TITLE", "clumsy " CLUMSY_VERSION);
    IupSetAttribute(dialog, "SIZE", "480x"); // add padding manually to width
    IupSetAttribute(dialog, "RESIZE", "NO");
    IupSetCallback(dialog, "SHOW_CB", (Icallback)uiOnDialogShow);


    // global layout settings to affect childrens
    IupSetAttribute(dialogVBox, "ALIGNMENT", "ACENTER");
    IupSetAttribute(dialogVBox, "NCMARGIN", "4x4");
    IupSetAttribute(dialogVBox, "NCGAP", "4x2");

    // setup timer
    timer = IupTimer();
    IupSetAttribute(timer, "TIME", STR(ICON_UPDATE_MS));
    IupSetCallback(timer, "ACTION_CB", uiTimerCb);

    // setup timeout of program
    arg_value = IupGetGlobal("timeout");
    if(arg_value != NULL)
    {
        char valueBuf[16];
        sprintf(valueBuf, "%s000", arg_value);  // convert from seconds to milliseconds

        timeout = IupTimer();
        IupStoreAttribute(timeout, "TIME", valueBuf);
        IupSetCallback(timeout, "ACTION_CB", uiTimeoutCb);
        IupSetAttribute(timeout, "RUN", "YES");
    }

    // setup control channel timer: runs always, applying snapshots and writing status
    controlTimer = IupTimer();
    IupSetAttribute(controlTimer, "TIME", "250");
    IupSetCallback(controlTimer, "ACTION_CB", uiControlTimerCb);
    IupSetAttribute(controlTimer, "RUN", "YES");
    validateFilterInput();
    uiDurationInputCb(durationInput);
    updateStatusSummary();
    uiPresetSelectCb(presetSelectList, NULL, IupGetInt(presetSelectList, "VALUE"), 1);
    uiBuilderAddRuleCb(NULL);
}

void startup() {
    // initialize seed
    srand((unsigned int)time(NULL));

    // kickoff event loops
    IupShowXY(dialog, IUP_CENTER, IUP_CENTER);
    IupMainLoop();
    // ! main loop won't return until program exit
}

void cleanup() {
    // 超时/关窗等未经 Stop 按钮的退出路径也要停滤：放行缓冲包再退出
    stopFiltering();
    controlStop();

    IupDestroy(timer);
    IupDestroy(controlTimer);
    if (timeout) {
        IupDestroy(timeout);
    }

    IupClose();
    endTimePeriod(); // try close if not closing
}

// ui logics
void showStatus(const char *line) {
    IupStoreAttribute(statusLabel, "TITLE", line);
}

void uiUpdateActionAvailability() {
    int canApply = uiInputsValid();
    if (filterButton) {
        IupSetAttribute(filterButton, "ACTIVE", (canApply || filteringActive) ? "YES" : "NO");
    }
    if (presetApplyButton) IupSetAttribute(presetApplyButton, "ACTIVE", canApply ? "YES" : "NO");
    if (presetTimedButton) IupSetAttribute(presetTimedButton, "ACTIVE", canApply ? "YES" : "NO");
}

void uiUpdateInputHint(Ihandle *ih) {
    const char *kind, *valid;
    char hint[MSG_BUFSIZE];
    if (!inputHintLabel || !ih) return;
    kind = IupGetAttribute(ih, INPUT_HINT_KIND);
    valid = IupGetAttribute(ih, INPUT_VALID);
    hint[0] = '\0';
    if (valid && strcmp(valid, "NO") == 0) {
        const char *error = IupGetAttribute(ih, INPUT_ERROR);
        snprintf(hint, sizeof(hint), "输入错误：%s", error ? error : "请检查输入");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "208 70 72");
    } else {
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
        if (kind && strcmp(kind, "filter") == 0) {
            const char *filter = IupGetAttribute(ih, "VALUE");
            if (filter && strstr(filter, "127.") && !strstr(filter, "loopback")) {
                strcpy(hint, "提示：当前包含回环地址，但缺少 loopback 字段，可能 running=yes 但零匹配");
                IupSetAttribute(inputHintLabel, "FGCOLOR", "208 128 32");
            } else if (filter && strstr(filter, "loopback") && strstr(filter, "inbound")) {
                strcpy(hint, "提示：回环不能使用 inbound 过滤；双向流量都呈现为 outbound");
                IupSetAttribute(inputHintLabel, "FGCOLOR", "208 128 32");
            } else if (filter && strstr(filter, "loopback")) {
                strcpy(hint, "过滤语法正确；回环只能 outbound，双向 RTT 增量约为 2 × lag-time");
            } else {
                strcpy(hint, "过滤语法正确；请确认协议、IP、端口和方向");
            }
        } else if (kind && strcmp(kind, "lag") == 0) {
            int value = IupGetInt(ih, "VALUE");
            snprintf(hint, sizeof(hint), "范围 0~15000ms；当前 %dms，回环双向 RTT 增量约 %dms", value, value * 2);
        } else if (kind && strcmp(kind, "bandwidth") == 0) {
            int value = IupGetInt(ih, "VALUE");
            if (value == 0) {
                strcpy(hint, "bandwidth-limit=0 表示匹配包全部丢弃，不是不限速");
            } else {
                snprintf(hint, sizeof(hint), "范围 0~99999 KB/s；当前约 %.2f Mb/s", value * 1024.0 * 8.0 / 1000000.0);
            }
        } else if (kind && strcmp(kind, "drop-chance") == 0) {
            float value = IupGetFloat(ih, "VALUE");
            if (value == 100.0f) strcpy(hint, "100% 丢包：匹配包将全部丢弃，请使用定时断流");
            else snprintf(hint, sizeof(hint), "范围 0~100%%；当前丢包率 %.2f%%", value);
        } else if (kind && strcmp(kind, "chance") == 0) {
            snprintf(hint, sizeof(hint), "范围 0~100%%；当前 %.2f%%", IupGetFloat(ih, "VALUE"));
        } else if (kind && strcmp(kind, "duplicate") == 0) {
            int value = IupGetInt(ih, "VALUE");
            snprintf(hint, sizeof(hint), "范围 2~50；当前为原包 + %d 个额外副本", value > 0 ? value - 1 : 0);
        } else if (kind && strcmp(kind, "throttle-frame") == 0) {
            snprintf(hint, sizeof(hint), "范围 0~1000ms；匹配包在 %dms 时间窗内聚束", IupGetInt(ih, "VALUE"));
        } else if (kind && strcmp(kind, "domain") == 0) {
            snprintf(hint, sizeof(hint), "输入域名后点击解析并生成过滤；支持 IPv4/IPv6，localhost 会自动补回环条件");
        } else if (kind && strcmp(kind, "duration") == 0) {
            snprintf(hint, sizeof(hint), "范围 1~86400 秒；到期自动停滤，新配置会取消旧倒计时");
        } else {
            const char *text = IupGetAttribute(ih, INPUT_HINT);
            if (text) snprintf(hint, sizeof(hint), "%s", text);
            else strcpy(hint, "输入有效；应用前请核对当前场景与过滤目标");
        }
    }
    IupStoreAttribute(inputHintLabel, "TITLE", hint);
}

static int builderRoleFromList(Ihandle *list) {
    int value = IupGetInt(list, "VALUE");
    if (value == 1) return FILTER_ROLE_BOTH;
    if (value == 2) return FILTER_ROLE_SOURCE;
    return FILTER_ROLE_DESTINATION;
}

enum { BUILDER_GENERATE, BUILDER_RESOLVE };
static struct {
    HANDLE thread;
    FilterBuilderInput input;
    char domain[FILTER_ADDRESS_TEXT_MAX];
    char result[FILTER_BUFSIZE], error[FILTER_BUILDER_ERROR_SIZE];
    char *rawBefore;
    int operation, ok, count;
} builderJob;

static int builderFieldsFit(void) {
    return strlen(IupGetAttribute(builderAddressInput, "VALUE")) < FILTER_ADDRESS_TEXT_MAX &&
        strlen(IupGetAttribute(builderPortInput, "VALUE")) < FILTER_PORT_TEXT_MAX;
}

static void showBuilderError(const char *error) {
    if (inputHintLabel) {
        IupStoreAttribute(inputHintLabel, "TITLE", error);
        IupSetAttribute(inputHintLabel, "FGCOLOR", "208 70 72");
    }
    showStatus(error);
}

static const char* builderRoleText(int role) {
    if (role == FILTER_ROLE_SOURCE) return "源";
    if (role == FILTER_ROLE_DESTINATION) return "目的";
    return "双向";
}

static void updateBuilderRulesText() {
    char summary[4096];
    int ix;
    if (!builderRulesText) return;
    snprintf(summary, sizeof(summary), "组合: %s\n",
        builderInput.ruleOperator == FILTER_COMBINE_AND ? "AND" : "OR");
    if (builderInput.ruleCount == 0) {
        IupStoreAttribute(builderRulesText, "VALUE", "尚未添加规则");
        return;
    }
    for (ix = 0; ix < builderInput.ruleCount; ++ix) {
        const FilterRule *rule = &builderInput.rules[ix];
        char line[640];
        const char *protocol = rule->protocols == FILTER_PROTOCOL_UDP ? "UDP"
            : rule->protocols == FILTER_PROTOCOL_TCP ? "TCP"
            : rule->protocols == (FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP) ? "UDP+TCP" : "任意协议";
        snprintf(line, sizeof(line), "%d. %s | %s地址:%s | %s端口:%s\n", ix + 1, protocol,
            builderRoleText(rule->addressRole), rule->addresses[0] ? rule->addresses : "不限制",
            builderRoleText(rule->portRole), rule->ports[0] ? rule->ports : "不限制");
        if (strlen(summary) + strlen(line) < sizeof(summary)) strcat(summary, line);
    }
    IupStoreAttribute(builderRulesText, "VALUE", summary);
}

static int uiBuilderRoleActionCb(Ihandle *ih, char *text, int item, int state) {
    if (state != 1 || builderInput.ruleCount <= 0) return IUP_DEFAULT;
    if (ih == builderAddressRoleList) {
        builderInput.rules[builderInput.ruleCount - 1].addressRole = builderRoleFromList(builderAddressRoleList);
    } else if (ih == builderPortRoleList) {
        builderInput.rules[builderInput.ruleCount - 1].portRole = builderRoleFromList(builderPortRoleList);
    }
    updateBuilderRulesText();
    if (inputHintLabel) {
        IupSetAttribute(inputHintLabel, "TITLE", "已更新最后一条规则的地址或端口角色；生成时使用新选择");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
    }
    UNREFERENCED_PARAMETER(text);
    UNREFERENCED_PARAMETER(item);
    return IUP_DEFAULT;
}

static int uiBuilderProtocolActionCb(Ihandle *ih, int state) {
    UNREFERENCED_PARAMETER(ih);
    UNREFERENCED_PARAMETER(state);
    if (builderInput.ruleCount > 0) {
        FilterRule *rule = &builderInput.rules[builderInput.ruleCount - 1];
        rule->protocols = 0;
        if (IupGetInt(builderUdpToggle, "VALUE")) rule->protocols |= FILTER_PROTOCOL_UDP;
        if (IupGetInt(builderTcpToggle, "VALUE")) rule->protocols |= FILTER_PROTOCOL_TCP;
        updateBuilderRulesText();
    }
    return IUP_DEFAULT;
}

static int uiBuilderCombineActionCb(Ihandle *ih, char *text, int item, int state) {
    if (state == 1) {
        builderInput.ruleOperator = item - 1;
        updateBuilderRulesText();
        if (inputHintLabel) {
            IupSetAttribute(inputHintLabel, "TITLE", builderInput.ruleOperator == FILTER_COMBINE_AND
                ? "AND 要求同一数据包同时满足全部规则；协议互斥时可能零匹配"
                : "OR 表示匹配任意一条规则即可");
            IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
        }
    }
    UNREFERENCED_PARAMETER(ih);
    UNREFERENCED_PARAMETER(text);
    return IUP_DEFAULT;
}

static int uiBuilderAddRuleCb(Ihandle *ih) {
    FilterRule *rule;
    if (builderInput.ruleCount >= FILTER_RULE_MAX) {
        showBuilderError("最多添加 8 条规则，请先生成或清空");
        return IUP_DEFAULT;
    }
    if (!builderFieldsFit()) {
        showBuilderError("地址或端口输入过长，未添加规则");
        return IUP_DEFAULT;
    }
    rule = &builderInput.rules[builderInput.ruleCount];
    memset(rule, 0, sizeof(*rule));
    if (IupGetInt(builderUdpToggle, "VALUE")) rule->protocols |= FILTER_PROTOCOL_UDP;
    if (IupGetInt(builderTcpToggle, "VALUE")) rule->protocols |= FILTER_PROTOCOL_TCP;
    rule->addressRole = builderRoleFromList(builderAddressRoleList);
    rule->portRole = builderRoleFromList(builderPortRoleList);
    strncpy(rule->addresses, IupGetAttribute(builderAddressInput, "VALUE"), sizeof(rule->addresses) - 1);
    strncpy(rule->ports, IupGetAttribute(builderPortInput, "VALUE"), sizeof(rule->ports) - 1);
    if (rule->addresses[0] == '\0' && rule->ports[0] == '\0') {
        showBuilderError("地址和端口都不填写时不生成规则；请至少填写一项");
        return IUP_DEFAULT;
    }
    ++builderInput.ruleCount;
    updateBuilderRulesText();
    if (inputHintLabel) {
        IupSetAttribute(inputHintLabel, "TITLE", "规则已添加；点击生成原始表达式后才会替换过滤内容");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
    }
    UNREFERENCED_PARAMETER(ih);
    return IUP_DEFAULT;
}

static int uiBuilderDeleteRuleCb(Ihandle *ih) {
    if (builderInput.ruleCount <= 0) {
        showBuilderError("没有可删除的规则");
        return IUP_DEFAULT;
    }
    --builderInput.ruleCount;
    memset(&builderInput.rules[builderInput.ruleCount], 0, sizeof(builderInput.rules[0]));
    updateBuilderRulesText();
    if (inputHintLabel) {
        IupSetAttribute(inputHintLabel, "TITLE", "已删除最后一条规则；原始表达式保持不变");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
    }
    UNREFERENCED_PARAMETER(ih);
    return IUP_DEFAULT;
}

static unsigned __stdcall runBuilderJob(void *unused) {
    UNREFERENCED_PARAMETER(unused);
    if (builderJob.operation == BUILDER_GENERATE) {
        builderJob.ok = buildFilterExpression(&builderJob.input, builderJob.result,
            sizeof(builderJob.result), builderJob.error);
    } else {
        FilterAddress addresses[FILTER_ADDRESS_MAX];
        size_t used = 0;
        int ix;
        if (!resolveDomainAddresses(builderJob.domain, addresses, FILTER_ADDRESS_MAX,
                &builderJob.count, builderJob.error)) return 0;
        for (ix = 0; ix < builderJob.count; ++ix) {
            size_t n = strlen(addresses[ix].host);
            if (n + (ix > 0) >= FILTER_ADDRESS_TEXT_MAX - used) {
                snprintf(builderJob.error, sizeof(builderJob.error), "解析地址过多，无法完整填入地址框");
                return 0;
            }
            if (ix) builderJob.result[used++] = ',';
            memcpy(builderJob.result + used, addresses[ix].host, n + 1);
            used += n;
        }
        builderJob.ok = 1;
    }
    return 0;
}

static void startBuilderJob(int operation) {
    if (operation == BUILDER_GENERATE && filteringActive) {
        showStatus("请先停止过滤，再生成和替换原始表达式。");
        return;
    }
    if (builderJob.thread) {
        showStatus("上一个解析或生成请求尚未完成。");
        return;
    }
    if (!builderFieldsFit()) {
        showBuilderError("地址或端口输入过长，原始表达式保持不变");
        return;
    }
    memset(&builderJob, 0, sizeof(builderJob));
    builderInput.direction = IupGetInt(builderDirectionList, "VALUE") - 1;
    builderInput.ruleOperator = IupGetInt(builderRuleOperatorList, "VALUE") - 1;
    builderJob.input = builderInput;
    builderJob.operation = operation;
    strcpy(builderJob.domain, IupGetAttribute(builderAddressInput, "VALUE"));
    if (operation == BUILDER_GENERATE) {
        builderJob.rawBefore = _strdup(IupGetAttribute(filterText, "VALUE"));
        if (!builderJob.rawBefore) {
            showBuilderError("内存不足，原始表达式保持不变");
            return;
        }
    }
    builderJob.thread = (HANDLE)_beginthreadex(NULL, 0, runBuilderJob, NULL, 0, NULL);
    if (!builderJob.thread) {
        free(builderJob.rawBefore);
        builderJob.rawBefore = NULL;
        showBuilderError("无法启动后台解析任务，原始表达式保持不变");
        return;
    }
    showStatus("正在后台解析或生成，仍可停止过滤。");
}

static void pollBuilderJob(void) {
    const char *compileError = NULL;
    UINT position = 0;
    int stale;
    if (!builderJob.thread || WaitForSingleObject(builderJob.thread, 0) != WAIT_OBJECT_0) return;
    CloseHandle(builderJob.thread);
    builderJob.thread = NULL;
    builderInput.direction = IupGetInt(builderDirectionList, "VALUE") - 1;
    builderInput.ruleOperator = IupGetInt(builderRuleOperatorList, "VALUE") - 1;
    stale = memcmp(&builderJob.input, &builderInput, sizeof(builderInput)) != 0
        || !builderFieldsFit()
        || strcmp(builderJob.domain, IupGetAttribute(builderAddressInput, "VALUE")) != 0
        || (builderJob.rawBefore && (filteringActive ||
            strcmp(builderJob.rawBefore, IupGetAttribute(filterText, "VALUE")) != 0));
    free(builderJob.rawBefore);
    builderJob.rawBefore = NULL;
    if (stale) {
        showStatus("输入或运行状态已变化，已丢弃上一次解析或生成结果。");
    } else if (!builderJob.ok) {
        showBuilderError(builderJob.error[0] ? builderJob.error : "解析或生成失败");
    } else if (builderJob.operation == BUILDER_RESOLVE) {
        IupStoreAttribute(builderAddressInput, "VALUE", builderJob.result);
        uiBuilderInputCb(builderAddressInput);
        showStatus("已解析并填入地址；请继续生成原始表达式。");
    } else if (!WinDivertHelperCompileFilter(builderJob.result, WINDIVERT_LAYER_NETWORK,
            NULL, 0, &compileError, &position)) {
        snprintf(builderJob.error, sizeof(builderJob.error), "表达式位置 %u：%s；保留原始表达式",
            (unsigned int)position, compileError ? compileError : "过滤语法错误");
        showBuilderError(builderJob.error);
    } else {
        int ix, commonProtocols = FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP;
        IupStoreAttribute(filterText, "VALUE", builderJob.result);
        validateFilterInput();
        for (ix = 0; ix < builderJob.input.ruleCount; ++ix) {
            if (builderJob.input.rules[ix].protocols) commonProtocols &= builderJob.input.rules[ix].protocols;
        }
        showStatus(builderJob.input.ruleOperator == FILTER_COMBINE_AND && !commonProtocols
            ? "表达式已生成，但规则协议互斥，AND 组合可能零匹配；尚未开始注入。"
            : "已生成原始表达式；尚未开始注入，请检查后点击开始或应用。");
    }
}

static int uiBuilderGenerateCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    startBuilderJob(BUILDER_GENERATE);
    return IUP_DEFAULT;
}

static int uiBuilderClearCb(Ihandle *ih) {
    builderInput.ruleCount = 0;
    updateBuilderRulesText();
    if (inputHintLabel) {
        IupSetAttribute(inputHintLabel, "TITLE", "已清空规则；原始表达式保持不变");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
    }
    UNREFERENCED_PARAMETER(ih);
    return IUP_DEFAULT;
}

static int uiBuilderInputCb(Ihandle *ih) {
    if (!builderFieldsFit()) {
        showBuilderError("地址或端口输入过长，未更新规则");
        return IUP_DEFAULT;
    }
    if (builderInput.ruleCount > 0) {
        FilterRule *rule = &builderInput.rules[builderInput.ruleCount - 1];
        strncpy(rule->addresses, IupGetAttribute(builderAddressInput, "VALUE"), sizeof(rule->addresses) - 1);
        strncpy(rule->ports, IupGetAttribute(builderPortInput, "VALUE"), sizeof(rule->ports) - 1);
        updateBuilderRulesText();
    }
    if (inputHintLabel) {
        IupSetAttribute(inputHintLabel, "TITLE", "地址可填 IP/域名；端口支持单值、列表和范围，生成时才会替换原始表达式");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
    }
    UNREFERENCED_PARAMETER(ih);
    return IUP_DEFAULT;
}

static int uiBuilderResolveCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    startBuilderJob(BUILDER_RESOLVE);
    return IUP_DEFAULT;
}

static void validateFilterInput() {
    const char *filter = IupGetAttribute(filterText, "VALUE");
    const char *filterError = NULL;
    UINT errorPos = 0;
    char error[MSG_BUFSIZE];
    char normalized[FILTER_BUFSIZE];
    if (!normalizeFilter(filter, normalized)) {
        uiSetInputValidity(filterText, 0, "过滤表达式过长，未应用");
        return;
    }
    filter = normalized;
    if (!filter || filter[0] == '\0') {
        uiSetInputValidity(filterText, 0, "请输入过滤表达式；可参考下方示例或从右侧过滤预设选择");
        return;
    }
    if (!WinDivertHelperCompileFilter(filter, WINDIVERT_LAYER_NETWORK, NULL, 0,
        &filterError, &errorPos)) {
        snprintf(error, sizeof(error), "过滤表达式位置 %u：%s",
            (unsigned int)errorPos, filterError ? filterError : "syntax error");
        uiSetInputValidity(filterText, 0, error);
        return;
    }
    uiSetInputValidity(filterText, 1, NULL);
}

static void updateStatusSummary() {
    char summary[MSG_BUFSIZE];
    const char *error;
    if (statusSummaryLabel) {
        controlGetSummary(summary, sizeof(summary));
        IupStoreAttribute(statusSummaryLabel, "TITLE", summary);
    }
    if (counterSummaryLabel) {
        controlGetCounterSummary(summary, sizeof(summary));
        IupStoreAttribute(counterSummaryLabel, "TITLE", summary);
    }
    if (!inputHintLabel) return;
    if (!uiInputsValid()) {
        showingControlError = 0;
        return;
    }
    error = controlGetLastError();
    if (error && error[0]) {
        snprintf(summary, sizeof(summary), "控制配置错误：%s", error);
        IupStoreAttribute(inputHintLabel, "TITLE", summary);
        IupSetAttribute(inputHintLabel, "FGCOLOR", "208 70 72");
        showingControlError = 1;
    } else if (showingControlError) {
        IupSetAttribute(inputHintLabel, "TITLE", "填写提示：输入内容已恢复有效，可以继续应用。");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
        showingControlError = 0;
    }
}

static void uiShowPresetSnapshot(const ControlSnapshot *snapshot) {
    int ix;
    for (ix = 0; ix < MODULE_CNT; ++ix) {
        Module *module = modules[ix];
        Ihandle *controls = module->controlsHandle;
        int enabled = 0, inbound = 1, outbound = 1;
        int childIx, childCount;
        const char *name = module->shortName;
        if (strcmp(name, "lag") == 0) { enabled = snapshot->lagEnabled; inbound = snapshot->lagInbound; outbound = snapshot->lagOutbound; }
        else if (strcmp(name, "drop") == 0) { enabled = snapshot->dropEnabled; inbound = snapshot->dropInbound; outbound = snapshot->dropOutbound; }
        else if (strcmp(name, "throttle") == 0) { enabled = snapshot->throttleEnabled; inbound = snapshot->throttleInbound; outbound = snapshot->throttleOutbound; }
        else if (strcmp(name, "duplicate") == 0) { enabled = snapshot->dupEnabled; inbound = snapshot->dupInbound; outbound = snapshot->dupOutbound; }
        else if (strcmp(name, "ood") == 0) { enabled = snapshot->oodEnabled; inbound = snapshot->oodInbound; outbound = snapshot->oodOutbound; }
        else if (strcmp(name, "tamper") == 0) { enabled = snapshot->tamperEnabled; inbound = snapshot->tamperInbound; outbound = snapshot->tamperOutbound; }
        else if (strcmp(name, "reset") == 0) { enabled = snapshot->resetEnabled; inbound = snapshot->resetInbound; outbound = snapshot->resetOutbound; }
        else if (strcmp(name, "bandwidth") == 0) { enabled = snapshot->bandwidthEnabled; inbound = snapshot->bandwidthInbound; outbound = snapshot->bandwidthOutbound; }
        IupSetAttribute(module->toggleHandle, "VALUE", enabled ? "ON" : "OFF");
        IupSetAttribute(controls, "ACTIVE", enabled ? "YES" : "NO");

        childCount = IupGetChildCount(controls);
        for (childIx = 0; childIx < childCount; ++childIx) {
            Ihandle *child = IupGetChild(controls, childIx);
            const char *title = IupGetAttribute(child, "TITLE");
            const char *kind = IupGetAttribute(child, INPUT_HINT_KIND);
            char valueBuf[64];
            if (title && strcmp(title, "入站") == 0) {
                IupSetAttribute(child, "VALUE", inbound ? "ON" : "OFF");
                continue;
            }
            if (title && strcmp(title, "出站") == 0) {
                IupSetAttribute(child, "VALUE", outbound ? "ON" : "OFF");
                continue;
            }
            if (title && strcmp(title, "窗口丢包") == 0) {
                IupSetAttribute(child, "VALUE", snapshot->throttleDropThrottled ? "ON" : "OFF");
                continue;
            }
            if (title && strcmp(title, "重算校验和") == 0) {
                IupSetAttribute(child, "VALUE", snapshot->tamperDoChecksum ? "ON" : "OFF");
                continue;
            }
            if (!kind) continue;
            valueBuf[0] = '\0';
            if (strcmp(kind, "lag") == 0) sprintf(valueBuf, "%d", snapshot->lagTime);
            else if (strcmp(kind, "drop-chance") == 0) sprintf(valueBuf, "%.2f", snapshot->dropChance / 100.0);
            else if (strcmp(kind, "duplicate") == 0) sprintf(valueBuf, "%d", snapshot->dupCount);
            else if (strcmp(kind, "bandwidth") == 0) sprintf(valueBuf, "%ld", (long)snapshot->bandwidthLimit);
            else if (strcmp(kind, "throttle-frame") == 0) sprintf(valueBuf, "%d", snapshot->throttleFrame);
            else if (strcmp(kind, "chance") == 0) {
                short chance = 0;
                if (strcmp(name, "throttle") == 0) chance = snapshot->throttleChance;
                else if (strcmp(name, "duplicate") == 0) chance = snapshot->dupChance;
                else if (strcmp(name, "ood") == 0) chance = snapshot->oodChance;
                else if (strcmp(name, "tamper") == 0) chance = snapshot->tamperChance;
                else if (strcmp(name, "reset") == 0) chance = snapshot->resetChance;
                sprintf(valueBuf, "%.2f", chance / 100.0);
            }
            if (valueBuf[0]) {
                IupStoreAttribute(child, "VALUE", valueBuf);
                uiSetInputValidity(child, 1, NULL);
            }
        }
    }
    if (inputHintLabel) {
        IupSetAttribute(inputHintLabel, "TITLE", "已载入预设参数；预览不会改变网络，点击应用并启动后生效。");
        IupSetAttribute(inputHintLabel, "FGCOLOR", "96 96 96");
    }
    uiUpdateActionAvailability();
}

static int uiPresetSelectCb(Ihandle *ih, char *text, int item, int state) {
    ControlSnapshot snapshot;
    char error[MSG_BUFSIZE];
    UNREFERENCED_PARAMETER(text);
    if (state != 1) return IUP_DEFAULT;
    if (controlLoadPreset(item - 1, &snapshot, error)) {
        uiShowPresetSnapshot(&snapshot);
    } else {
        showStatus(error);
    }
    UNREFERENCED_PARAMETER(ih);
    return IUP_DEFAULT;
}

static void applyPresetWithDuration(DWORD durationMs) {
    int index;
    char error[MSG_BUFSIZE];
    ControlSnapshot snapshot;
    if (!uiInputsValid()) {
        showStatus("请先修正输入错误；当前运行配置未改变。");
        return;
    }
    index = IupGetInt(presetSelectList, "VALUE") - 1;
    if (controlApplyPreset(index, durationMs, error)) {
        if (controlLoadPreset(index, &snapshot, error)) uiShowPresetSnapshot(&snapshot);
        showStatus("预设已应用，并确认过滤正在运行。");
    } else {
        showStatus(error);
    }
    updateStatusSummary();
}

static int uiPresetApplyCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    applyPresetWithDuration(0);
    return IUP_DEFAULT;
}

static int uiPresetTimedCb(Ihandle *ih) {
    int seconds;
    UNREFERENCED_PARAMETER(ih);
    if (!uiInputsValid()) {
        showStatus("请先修正输入错误；当前运行配置未改变。");
        return IUP_DEFAULT;
    }
    seconds = IupGetInt(durationInput, "VALUE");
    applyPresetWithDuration((DWORD)(seconds * 1000));
    return IUP_DEFAULT;
}

static int uiDurationInputCb(Ihandle *ih) {
    const char *text = IupGetAttribute(ih, "VALUE");
    char *end;
    long value = strtol(text, &end, 10);
    if (text[0] == '\0' || *end != '\0' || value < 1 || value > 86400) {
        uiSetInputValidity(ih, 0, "定时需要 1~86400 的整数秒数");
    } else {
        uiSetInputValidity(ih, 1, NULL);
    }
    return IUP_DEFAULT;
}

// in fact only 32bit binary would run on 64 bit os
// if this happens pop out message box and exit
static BOOL check32RunningOn64(HWND hWnd) {
    BOOL is64ret;
    // consider IsWow64Process return value
    if (IsWow64Process(GetCurrentProcess(), &is64ret) && is64ret) {
        MessageBox(hWnd, (LPCSTR)"当前为 64 位 Windows，请使用 64 位 clumsy 版本。",
            (LPCSTR)"无法运行", MB_OK);
        return TRUE;
    }
    return FALSE;
}

static BOOL checkIsRunning() {
    //It will be closed and destroyed when programm terminates (according to MSDN).
    HANDLE hStartEvent = CreateEventW(NULL, FALSE, FALSE, L"Global\\CLUMSY_IS_RUNNING_EVENT_NAME");

    if (hStartEvent == NULL)
        return TRUE;

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hStartEvent);
        hStartEvent = NULL;
        return TRUE;
    }

    return FALSE;
}


static int uiOnDialogShow(Ihandle *ih, int state) {
    // only need to process on show
    HWND hWnd;
    BOOL exit;
    HICON icon;
    HINSTANCE hInstance;
    if (state != IUP_SHOW) return IUP_DEFAULT;
    hWnd = (HWND)IupGetAttribute(ih, "HWND");
    hInstance = GetModuleHandle(NULL);

    // set application icon
    icon = LoadIcon(hInstance, "CLUMSY_ICON");
    SendMessage(hWnd, WM_SETICON, ICON_BIG, (LPARAM)icon);
    SendMessage(hWnd, WM_SETICON, ICON_SMALL, (LPARAM)icon);

#ifdef _WIN32
    exit = check32RunningOn64(hWnd);
    if (exit) {
        return IUP_CLOSE;
    }
#endif

    // try elevate and decides whether to exit
    exit = tryElevate(hWnd, parameterized);

    if (!exit && parameterized) {
        setFromParameter(filterText, "VALUE", "filter");
        LOG("is parameterized, start filtering upon execution.");
        uiStartCb(filterButton);
    }

    return exit ? IUP_CLOSE : IUP_DEFAULT;
}

static BOOL normalizeFilter(const char *input, char output[]) {
    int ix = 0;
    if (input) {
        while (*input && ix < FILTER_BUFSIZE - 1) {
            output[ix++] = (*input == '\r' || *input == '\n') ? ' ' : *input;
            ++input;
        }
    }
    output[ix] = '\0';
    return !input || !*input;
}

static BOOL startFiltering(const char *filter, const ControlSnapshot *snapshot,
    BOOL timed, DWORD *deadline, BOOL relative, char error[]) {
    char normalized[FILTER_BUFSIZE];
    if (!normalizeFilter(filter, normalized) || !normalized[0]) {
        snprintf(error, MSG_BUFSIZE, "过滤表达式为空或过长，未应用");
        showStatus(error);
        return FALSE;
    }
    filter = normalized;
    if (filteringActive) return TRUE;
    if (divertStart(filter, snapshot, timed, deadline, relative, error) == 0) {
        showStatus(error);
        controlTouch();
        return FALSE;
    }

    showStatus("已开始过滤，模块参数已生效。");
    IupSetAttribute(filterText, "ACTIVE", "NO");
    IupSetAttribute(filterButton, "TITLE", "停止");
    IupSetCallback(filterButton, "ACTION", uiStopCb);
    IupSetAttribute(timer, "RUN", "YES");
    filteringActive = 1;
    controlRunning = 1;
    strncpy(controlRunningFilter, filter, FILTER_BUFSIZE - 1);
    controlRunningFilter[FILTER_BUFSIZE - 1] = '\0';
    controlTouch();
    return TRUE;
}

static void stopFiltering(void) {
    int ix;
    if (!filteringActive) return;

    IupSetAttribute(filterButton, "ACTIVE", "NO");
    divertStop();

    IupSetAttribute(filterText, "ACTIVE", "YES");
    IupSetAttribute(filterButton, "TITLE", "开始");
    IupSetAttribute(filterButton, "ACTIVE", "YES");
    IupSetCallback(filterButton, "ACTION", uiStartCb);

    IupSetAttribute(timer, "RUN", "NO");
    for (ix = 0; ix < MODULE_CNT; ++ix) {
        modules[ix]->processTriggered = 0;
        IupSetAttribute(modules[ix]->iconHandle, "IMAGE", "none_icon");
    }
    sendState = SEND_STATUS_NONE;
    IupSetAttribute(stateIcon, "IMAGE", "none_icon");
    filteringActive = 0;
    controlRunning = 0;
    controlRunningFilter[0] = '\0';
    controlCancelTimer();
    controlTouch();
}

static int uiStartCb(Ihandle *ih) {
    char error[MSG_BUFSIZE];
    UNREFERENCED_PARAMETER(ih);
    if (!uiInputsValid()) {
        showStatus("请先修正输入错误；当前运行配置未改变。");
        return IUP_DEFAULT;
    }
    startFiltering(IupGetAttribute(filterText, "VALUE"), NULL, FALSE, NULL, FALSE, error);
    updateStatusSummary();
    return IUP_DEFAULT;
}

static int uiStopCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    stopFiltering();
    showStatus("已停止并恢复网络。可修改过滤目标和场景后重新开始。");
    updateStatusSummary();
    return IUP_DEFAULT;
}

BOOL controlApplyFiltering(const char *filter, short filtering, const ControlSnapshot *snapshot,
    BOOL timed, DWORD *deadline, char error[]) {
    char target[FILTER_BUFSIZE], prior[FILTER_BUFSIZE], restoreError[MSG_BUFSIZE];
    DWORD priorDeadline = 0;
    BOOL priorTimed, wasRunning = filteringActive;
    if (!filtering) {
        if (filteringActive) {
            stopFiltering();
            showStatus("已停止并恢复网络。");
        }
        controlPublishSnapshot(snapshot);
        if (filter) {
            IupStoreAttribute(filterText, "VALUE", filter);
            validateFilterInput();
        }
        return TRUE;
    }
    if (!normalizeFilter(filter ? filter : (wasRunning ? controlRunningFilter
            : IupGetAttribute(filterText, "VALUE")), target) || !target[0]) {
        snprintf(error, MSG_BUFSIZE, "过滤表达式为空或过长，未应用");
        return FALSE;
    }
    if (wasRunning && strcmp(controlRunningFilter, target) == 0) {
        if (!divertUpdateConfig(snapshot, timed, deadline)) {
            snprintf(error, MSG_BUFSIZE, "当前过滤正在停止，配置未应用");
            return FALSE;
        }
        return TRUE;
    }
    priorTimed = controlGetDeadline(&priorDeadline);
    if (wasRunning) {
        strcpy(prior, controlRunningFilter);
        stopFiltering();
    }
    if (startFiltering(target, snapshot, timed, deadline, TRUE, error)) {
        IupStoreAttribute(filterText, "VALUE", target);
        validateFilterInput();
        return TRUE;
    }
    /* No new snapshot was published. Restore the old filter with its old
       deadline, unless that scene has already expired. */
    if (wasRunning && (!priorTimed || (LONG)(GetTickCount() - priorDeadline) < 0)) {
        if (startFiltering(prior, NULL, priorTimed, &priorDeadline, FALSE, restoreError)) {
            IupStoreAttribute(filterText, "VALUE", prior);
            validateFilterInput();
            if (priorTimed) controlRestoreDeadline(priorDeadline);
        } else {
            size_t used = strlen(error);
            snprintf(error + used, MSG_BUFSIZE - used, "；旧过滤恢复失败，当前已停滤");
        }
    }
    showStatus(error);
    return FALSE;
}

static int uiToggleControls(Ihandle *ih, int state) {
    Ihandle *controls = (Ihandle*)IupGetAttribute(ih, CONTROLS_HANDLE);
    short *target = (short*)IupGetAttribute(ih, SYNCED_VALUE);
    int controlsActive = IupGetInt(controls, "ACTIVE");
    if (controlsActive && !state) {
        IupSetAttribute(controls, "ACTIVE", "NO");
        InterlockedExchange16(target, I2S(state));
    } else if (!controlsActive && state) {
        IupSetAttribute(controls, "ACTIVE", "YES");
        InterlockedExchange16(target, I2S(state));
    }

    return IUP_DEFAULT;
}

static int uiTimerCb(Ihandle *ih) {
    int ix;
    UNREFERENCED_PARAMETER(ih);
    for (ix = 0; ix < MODULE_CNT; ++ix) {
        if (modules[ix]->processTriggered) {
            IupSetAttribute(modules[ix]->iconHandle, "IMAGE", "doing_icon");
            InterlockedAnd16(&(modules[ix]->processTriggered), 0);
        } else {
            IupSetAttribute(modules[ix]->iconHandle, "IMAGE", "none_icon");
        }
    }

    // update global send status icon
    switch (sendState)
    {
    case SEND_STATUS_NONE:
        IupSetAttribute(stateIcon, "IMAGE", "none_icon");
        break;
    case SEND_STATUS_SEND:
        IupSetAttribute(stateIcon, "IMAGE", "doing_icon");
        InterlockedAnd16(&sendState, SEND_STATUS_NONE);
        break;
    case SEND_STATUS_FAIL:
        IupSetAttribute(stateIcon, "IMAGE", "error_icon");
        InterlockedAnd16(&sendState, SEND_STATUS_NONE);
        break;
    }

    return IUP_DEFAULT;
}

static int uiTimeoutCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    return IUP_CLOSE;
 }

// 控制文件只在主线程解析和应用，divert 与 IUP 不跨线程触碰。
static int uiControlTimerCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    controlPoll();
    pollBuilderJob();
    updateStatusSummary();
    if (controlExitRequested()) {
        stopFiltering();
        updateStatusSummary();
        return IUP_CLOSE;
    }
    return IUP_DEFAULT;
}

static int uiListSelectCb(Ihandle *ih, char *text, int item, int state) {
    UNREFERENCED_PARAMETER(text);
    UNREFERENCED_PARAMETER(ih);
    if (state == 1) {
        IupSetAttribute(filterText, "VALUE", filters[item-1].filterValue);
        validateFilterInput();
    }
    return IUP_DEFAULT;
}

static int uiFilterTextCb(Ihandle *ih)  {
    UNREFERENCED_PARAMETER(ih);
    IupSetAttribute(filterSelectList, "VALUE", "0");
    validateFilterInput();
    return IUP_DEFAULT;
}

static const char* uiModuleTooltip(const Module *module) {
    const char *name = module->shortName;
    if (strcmp(name, "lag") == 0) return "延迟：匹配包缓冲指定毫秒后再放行；停止时会放行缓冲包";
    if (strcmp(name, "drop") == 0) return "丢包：按概率丢弃匹配包；100% 表示全部丢弃";
    if (strcmp(name, "throttle") == 0) return "聚束：按概率开启时间窗，将匹配包暂存后统一放行；也可配置为丢弃";
    if (strcmp(name, "duplicate") == 0) return "重复包：按概率复制匹配包；总份数包含原包";
    if (strcmp(name, "ood") == 0) return "乱序：按概率暂存或交换匹配包，使发送顺序与到达顺序不同";
    if (strcmp(name, "tamper") == 0) return "篡改：按概率修改匹配包的载荷；可选择修改后重算校验和";
    if (strcmp(name, "reset") == 0) return "TCP 重置：按概率为匹配 TCP 包设置 RST；也可只重置下一包";
    if (strcmp(name, "bandwidth") == 0) return "限带宽：按滑动窗口计算速率，超限包直接丢弃；0 KB/s 表示全部丢弃";
    return "启用或停用该网络处理模块";
}

static void uiApplyDirectionTooltips(Ihandle *controls) {
    int ix, count = IupGetChildCount(controls);
    for (ix = 0; ix < count; ++ix) {
        Ihandle *child = IupGetChild(controls, ix);
        const char *title = IupGetAttribute(child, "TITLE");
        if (title && strcmp(title, "入站") == 0) {
            IupSetAttribute(child, "TIP", "处理入站包；回环流量没有 inbound，请使用 outbound");
        } else if (title && strcmp(title, "出站") == 0) {
            IupSetAttribute(child, "TIP", "处理出站包；回环双向流量均呈现为 outbound");
        }
    }
}

static void uiSetupModule(Module *module, Ihandle *parent) {
    Ihandle *groupBox, *toggle, *controls, *icon;
    groupBox = IupHbox(
        icon = IupLabel(NULL),
        toggle = IupToggle(module->displayName, NULL),
        IupFill(),
        controls = module->setupUIFunc(),
        NULL
    );
    IupSetAttribute(groupBox, "EXPAND", "HORIZONTAL");
    IupSetAttribute(groupBox, "ALIGNMENT", "ACENTER");
    IupSetAttribute(controls, "ALIGNMENT", "ACENTER");
    IupAppend(parent, groupBox);

    // set controls as attribute to toggle and enable toggle callback
    IupSetCallback(toggle, "ACTION", (Icallback)uiToggleControls);
    IupSetAttribute(toggle, CONTROLS_HANDLE, (char*)controls);
    IupSetAttribute(toggle, SYNCED_VALUE, (char*)module->enabledFlag);
    IupSetAttribute(toggle, "TIP", uiModuleTooltip(module));
    uiApplyDirectionTooltips(controls);
    IupSetAttribute(controls, "ACTIVE", "NO"); // startup as inactive
    IupSetAttribute(controls, "NCGAP", "4"); // startup as inactive

    // set default icon
    IupSetAttribute(icon, "IMAGE", "none_icon");
    IupSetAttribute(icon, "PADDING", "4x");
    module->iconHandle = icon;
    module->toggleHandle = toggle;
    module->controlsHandle = controls;

    // parameterize toggle
    if (parameterized) {
        setFromParameter(toggle, "VALUE", module->shortName);
    }
}

int main(int argc, char* argv[]) {
    LOG("Is Run As Admin: %d", IsRunAsAdmin());
    LOG("Is Elevated: %d", IsElevated());
    if (checkIsRunning()) {
        MessageBoxA(NULL, "已经有一个 clumsy 实例正在运行，或无法取得单实例锁。", "无法启动", MB_OK);
        return 1;
    }
    if (!controlStart()) {
        MessageBoxA(NULL, "无法读取或构建控制文件路径；请检查安装目录。", "无法启动", MB_OK);
        return 1;
    }
    init(argc, argv);
    startup();
    cleanup();
    if (builderJob.thread) CloseHandle(builderJob.thread);
    free(builderJob.rawBefore);
    return 0;
}
