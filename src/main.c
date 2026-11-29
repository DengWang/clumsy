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
#include "filter_presets.h"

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
static Ihandle *builderRulesList, *builderDuplicateButton, *builderApplyButton, *builderDetailButton;
static Ihandle *builderTemplateList, *builderTemplateButton, *builderDnsText, *filterMatchLabel;
static DWORD filterMatchBase, filterMatchStarted;
static Ihandle *builderNotice, *builderPreviewText, *activeFilterText, *builderAdvanced;
static Ihandle *builderScopeStatus, *activeScopeStatus;
static int builderSelected = -1, builderLoading, builderRenderedCount, builderPreviewReady;
static unsigned long builderRevision;
static char builderPreview[FILTER_BUFSIZE];
static FilterBuilderInput builderInput, builderCleanDraft;
static Ihandle *builderPresetList, *builderPresetSave, *builderPresetLoad, *builderPresetDelete;
static FilterTargetPresets targetPresets;
static int targetPresetsWritable;
#define FILTER_PRESET_FILE L"filter-targets.dat"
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
static int uiBuilderAddTemplateCb(Ihandle *ih);
static int uiBuilderDeleteRuleCb(Ihandle *ih);
static int uiBuilderDuplicateRuleCb(Ihandle *ih);
static int uiBuilderSelectRuleCb(Ihandle *ih, char *text, int item, int state);
static int uiBuilderApplyCb(Ihandle *ih);
static int uiBuilderDetailCb(Ihandle *ih);
static int uiBuilderGenerateCb(Ihandle *ih);
static int uiTargetPresetSaveCb(Ihandle *ih);
static int uiTargetPresetLoadCb(Ihandle *ih);
static int uiTargetPresetDeleteCb(Ihandle *ih);
static void setupTargetPresets(void);
static int uiBuilderClearCb(Ihandle *ih);
static int uiBuilderInputCb(Ihandle *ih);
static int uiBuilderRoleActionCb(Ihandle *ih, char *text, int item, int state);
static int uiBuilderCombineActionCb(Ihandle *ih, char *text, int item, int state);
static int uiBuilderProtocolActionCb(Ihandle *ih, int state);
static void updateBuilderRulesText(void);
static void loadBuilderRule(void);
static void updateBuilderButtons(void);
static void updateFilterComparison(void);
static BOOL applyFiltering(const char *filter, short filtering, const ControlSnapshot *snapshot,
    BOOL timed, DWORD *deadline, char error[], BOOL fromDraft);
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
                filterButton = IupButton("按手写表达式启动", NULL),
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

    IupSetAttribute(topFrame, "TITLE", "高级：手写表达式（与规则草稿分开）");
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
                IupLabel("目标模板:"),
                builderTemplateList = IupList(NULL),
                builderTemplateButton = IupButton("添加到草稿", NULL),
                NULL
            ),
            IupHbox(
                IupLabel("协议:"),
                builderUdpToggle = IupToggle("UDP", NULL),
                builderTcpToggle = IupToggle("TCP", NULL),
                IupLabel("网络方向:"),
                builderDirectionList = IupList(NULL),
                IupLabel("组合:"),
                builderRuleOperatorList = IupList(NULL),
                NULL
            ),
            IupHbox(
                IupLabel("地址:"),
                builderAddressInput = IupText(NULL),
                builderAddressRoleList = IupList(NULL),
                builderResolveButton = IupButton("查看 / 刷新解析", NULL),
                NULL
            ),
            IupHbox(
                IupLabel("端口:"),
                builderPortInput = IupText(NULL),
                builderPortRoleList = IupList(NULL),
                builderAddButton = IupButton("新增空白", NULL),
                builderDuplicateButton = IupButton("复制选中", NULL),
                builderDeleteButton = IupButton("删除选中", NULL),
                builderClearButton = IupButton("清空", NULL),
                NULL
            ),
            IupHbox(
                IupLabel("已保存目标:"),
                builderPresetList = IupList(NULL),
                builderPresetLoad = IupButton("载入草稿", NULL),
                builderPresetSave = IupButton("保存…", NULL),
                builderPresetDelete = IupButton("删除…", NULL),
                NULL
            ),
            IupHbox(
                IupVbox(IupLabel("规则草稿"), builderScopeStatus = IupLabel(""), NULL),
                IupVbox(IupLabel("当前生效"), activeScopeStatus = IupLabel(""), NULL),
                NULL
            ),
            builderRulesList = IupList(NULL),
            IupHbox(
                builderDetailButton = IupButton("查看完整规则", NULL),
                builderGenerateButton = IupButton("验证并预览", NULL),
                builderApplyButton = IupButton("应用并启动", NULL),
                NULL
            ),
            builderNotice = IupLabel("请选择目标模板，或添加一条空白规则。"),
            builderAdvanced = IupExpander(IupVbox(
                IupLabel("选中规则的地址解析（只读）"),
                builderDnsText = IupText(NULL),
                IupHbox(
                    IupVbox(IupLabel("草稿表达式（只读）"), builderPreviewText = IupMultiLine(NULL), NULL),
                    IupVbox(IupLabel("生效表达式（只读）"), activeFilterText = IupMultiLine(NULL), NULL),
                    NULL
                ),
                NULL
            )),
            NULL
        )
    );
    IupSetAttribute(builderFrame, "TITLE", "规则草稿（编辑和预览均不改变正在生效的过滤）");
    IupSetAttribute(builderTemplateList, "1", "本机回环（UDP 5056）");
    IupSetAttribute(builderTemplateList, "2", "服务器 IP / 域名");
    IupSetAttribute(builderTemplateList, "3", "只按端口");
    IupSetAttribute(builderTemplateList, "DROPDOWN", "YES");
    IupSetAttribute(builderTemplateList, "VISIBLECOLUMNS", "24");
    IupSetAttribute(builderTemplateList, "VALUE", "1");
    IupSetAttribute(builderTemplateButton, "TIP", "新增一条规则，不替换其他规则，也不启动过滤。");
    IupSetCallback(builderTemplateButton, "ACTION", uiBuilderAddTemplateCb);
    IupSetAttribute(builderPresetList, "DROPDOWN", "YES");
    IupSetAttribute(builderPresetList, "VISIBLECOLUMNS", "17");
    IupSetAttribute(builderPresetList, "EXPAND", "HORIZONTAL");
    IupSetAttribute(builderPresetList, "TIP", "选择已保存的过滤目标；弱网场景独立选择。");
    IupSetAttribute(builderPresetLoad, "TIP", "载入规则草稿，不启动或切换过滤。");
    IupSetAttribute(builderPresetSave, "TIP", "验证草稿后，可将规则保存为具名目标。");
    IupSetCallback(builderPresetLoad, "ACTION", uiTargetPresetLoadCb);
    IupSetCallback(builderPresetSave, "ACTION", uiTargetPresetSaveCb);
    IupSetCallback(builderPresetDelete, "ACTION", uiTargetPresetDeleteCb);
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
    IupSetAttribute(builderAddressInput, "TIP", "IP 或域名，逗号/空格分隔；留空表示任意地址");
    IupSetAttribute(builderAddressRoleList, "1", "源或目标");
    IupSetAttribute(builderAddressRoleList, "2", "源地址");
    IupSetAttribute(builderAddressRoleList, "3", "目标地址");
    IupSetAttribute(builderAddressRoleList, "VALUE", "1");
    IupSetAttribute(builderAddressRoleList, "DROPDOWN", "YES");
    IupSetAttribute(builderAddressRoleList, "VISIBLECOLUMNS", "12");
    IupSetAttribute(builderAddressRoleList, "TIP", "源／目标是包头中的地址字段，不等于出站／入站。");
    IupSetAttribute(builderDirectionList, "TIP", "网络方向作用于整个草稿；源／目标地址和端口在每条规则单独选择。");
    IupSetCallback(builderAddressRoleList, "ACTION", (Icallback)uiBuilderRoleActionCb);
    IupSetAttribute(builderPortInput, "VISIBLECOLUMNS", "10");
    IupSetAttribute(builderPortInput, "TIP", "单端口、逗号列表或范围，如 80,443、8000-9000");
    IupSetAttribute(builderPortRoleList, "1", "源或目标");
    IupSetAttribute(builderPortRoleList, "2", "源端口");
    IupSetAttribute(builderPortRoleList, "3", "目标端口");
    IupSetAttribute(builderPortRoleList, "VALUE", "1");
    IupSetAttribute(builderPortRoleList, "DROPDOWN", "YES");
    IupSetAttribute(builderPortRoleList, "VISIBLECOLUMNS", "12");
    IupSetAttribute(builderPortRoleList, "TIP", "例如请求的目标端口通常是响应的源端口。");
    IupSetCallback(builderPortRoleList, "ACTION", (Icallback)uiBuilderRoleActionCb);
    IupSetAttribute(builderScopeStatus, "SIZE", "220x");
    IupSetAttribute(builderScopeStatus, "TIP", "下方列表显示每条草稿规则的协议、地址和端口；方向与组合方式适用于整个草稿。");
    IupSetAttribute(activeScopeStatus, "SIZE", "180x");
    IupSetAttribute(activeScopeStatus, "TIP", "这里只反映正在运行的过滤。展开下方详情可对比草稿和生效表达式。");
    IupSetAttribute(builderRulesList, "VISIBLELINES", "4");
    IupSetAttribute(builderRulesList, "VISIBLECOLUMNS", "58");
    IupSetAttribute(builderRulesList, "EXPAND", "HORIZONTAL");
    IupSetAttribute(builderNotice, "EXPAND", "HORIZONTAL");
    IupSetAttribute(builderNotice, "WORDWRAP", "YES");
    IupSetAttribute(builderDnsText, "READONLY", "YES");
    IupSetAttribute(builderDnsText, "EXPAND", "HORIZONTAL");
    IupSetAttribute(builderDnsText, "TIP", "这是当时的系统解析结果；不会替换域名。验证草稿时会重新解析。");
    IupSetAttribute(builderPreviewText, "READONLY", "YES");
    IupSetAttribute(builderPreviewText, "VISIBLELINES", "3");
    IupSetAttribute(builderPreviewText, "VISIBLECOLUMNS", "22");
    IupSetAttribute(builderPreviewText, "WORDWRAP", "YES");
    IupSetAttribute(builderPreviewText, "EXPAND", "HORIZONTAL");
    IupSetAttribute(activeFilterText, "READONLY", "YES");
    IupSetAttribute(activeFilterText, "VISIBLELINES", "3");
    IupSetAttribute(activeFilterText, "VISIBLECOLUMNS", "22");
    IupSetAttribute(activeFilterText, "WORDWRAP", "YES");
    IupSetAttribute(activeFilterText, "EXPAND", "HORIZONTAL");
    {
        Ihandle *advanced = builderAdvanced;
        IupSetAttribute(advanced, "TITLE", "查看草稿与生效表达式");
        IupSetAttribute(advanced, "STATE", "CLOSE");
    }
    IupSetAttribute(builderDetailButton, "TIP", "查看并复制选中规则的完整地址、端口和方向。");
    IupSetCallback(builderDetailButton, "ACTION", uiBuilderDetailCb);
    IupSetCallback(builderRulesList, "ACTION", (Icallback)uiBuilderSelectRuleCb);
    IupSetCallback(builderDuplicateButton, "ACTION", uiBuilderDuplicateRuleCb);
    IupSetCallback(builderApplyButton, "ACTION", uiBuilderApplyCb);
    IupSetCallback(builderDirectionList, "ACTION", (Icallback)uiBuilderCombineActionCb);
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
            filterMatchLabel = IupLabel("过滤未运行"),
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
    IupSetAttribute(filterMatchLabel, "EXPAND", "HORIZONTAL");
    IupSetAttribute(filterMatchLabel, "TIP", "只统计当前表达式捕获到的包，不代表弱网模块一定处理了这些包。");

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
    /* Start with no scope. The loopback template is an explicit choice. */
    builderCleanDraft = builderInput;
    loadBuilderRule();
    updateBuilderRulesText();
    setupTargetPresets();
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
    char dnsResults[FILTER_ADDRESS_MAX * FILTER_HOST_MAX];
    unsigned long revision;
    int selected, operation, ok, count;
    SYSTEMTIME dnsTime;
    DWORD dnsElapsed;
} builderJob;

static FilterRule *selectedBuilderRule(void) {
    return builderSelected >= 0 && builderSelected < builderInput.ruleCount
        ? &builderInput.rules[builderSelected] : NULL;
}

static int builderFieldsFit(void) {
    return strlen(IupGetAttribute(builderAddressInput, "VALUE")) < FILTER_ADDRESS_TEXT_MAX &&
        strlen(IupGetAttribute(builderPortInput, "VALUE")) < FILTER_PORT_TEXT_MAX;
}

static void builderMessage(const char *message, int error) {
    IupStoreAttribute(builderNotice, "TITLE", message);
    IupSetAttribute(builderNotice, "FGCOLOR", error ? "208 70 72" : "72 72 72");
}

static void showBuilderError(const char *error) {
    builderMessage(error, 1);
}

static void setFilterLabel(Ihandle *label, const char *value) {
    const char *shown = IupGetAttribute(label, "TITLE");
    if (!shown || strcmp(shown, value) != 0) IupStoreAttribute(label, "TITLE", value);
}

static const char *builderDirectionText(void) {
    return builderInput.direction == FILTER_DIRECTION_INBOUND ? "仅入站"
        : builderInput.direction == FILTER_DIRECTION_OUTBOUND ? "仅出站" : "双向";
}

static void updateFilterComparison(void) {
    char draftStatus[128];
    const int matchesActive = filteringActive && builderPreviewReady
        && strcmp(controlRunningFilter, builderPreview) == 0;
    const char *activeStatus;
    const char *state = builderJob.thread ? "处理中" : !builderPreviewReady ? "未验证"
        : matchesActive ? "与生效一致" : "已验证，未应用";
    if (builderInput.ruleCount) {
        snprintf(draftStatus, sizeof(draftStatus), "%s｜%d 条｜%s｜%s",
            builderDirectionText(), builderInput.ruleCount,
            builderInput.ruleCount == 1 ? "单条" :
                builderInput.ruleOperator == FILTER_COMBINE_AND ? "全部" : "任一", state);
    } else {
        snprintf(draftStatus, sizeof(draftStatus), "暂无规则");
    }
    activeStatus = !filteringActive ? "未运行"
        : matchesActive ? "运行中｜与草稿一致" : "运行中｜见生效表达式";
    setFilterLabel(builderScopeStatus, draftStatus);
    setFilterLabel(activeScopeStatus, activeStatus);
}

static void updateBuilderButtons(void) {
    const char *enabled = selectedBuilderRule() ? "YES" : "NO";
    IupSetAttribute(builderAddButton, "ACTIVE", builderInput.ruleCount < FILTER_RULE_MAX ? "YES" : "NO");
    IupSetAttribute(builderTemplateButton, "ACTIVE", builderInput.ruleCount < FILTER_RULE_MAX ? "YES" : "NO");
    IupSetAttribute(builderDuplicateButton, "ACTIVE", selectedBuilderRule() &&
        builderInput.ruleCount < FILTER_RULE_MAX ? "YES" : "NO");
    IupSetAttribute(builderDeleteButton, "ACTIVE", enabled);
    IupSetAttribute(builderDetailButton, "ACTIVE", enabled);
    IupSetAttribute(builderAddressInput, "ACTIVE", enabled);
    IupSetAttribute(builderPortInput, "ACTIVE", enabled);
    IupSetAttribute(builderAddressRoleList, "ACTIVE", enabled);
    IupSetAttribute(builderPortRoleList, "ACTIVE", enabled);
    IupSetAttribute(builderTcpToggle, "ACTIVE", enabled);
    IupSetAttribute(builderUdpToggle, "ACTIVE", enabled);
    IupSetAttribute(builderResolveButton, "ACTIVE", !builderJob.thread && selectedBuilderRule() &&
        selectedBuilderRule()->addresses[0] ? "YES" : "NO");
    IupSetAttribute(builderGenerateButton, "ACTIVE", !builderJob.thread && builderInput.ruleCount ? "YES" : "NO");
    IupSetAttribute(builderClearButton, "ACTIVE", builderInput.ruleCount ? "YES" : "NO");
    IupSetAttribute(builderApplyButton, "ACTIVE", builderPreviewReady && !builderJob.thread ? "YES" : "NO");
    IupSetAttribute(builderPresetSave, "ACTIVE",
        targetPresetsWritable && builderPreviewReady && !builderJob.thread ? "YES" : "NO");
    IupSetAttribute(builderPresetList, "ACTIVE", targetPresets.count ? "YES" : "NO");
    IupSetAttribute(builderPresetLoad, "ACTIVE", targetPresets.count ? "YES" : "NO");
    IupSetAttribute(builderPresetDelete, "ACTIVE", targetPresetsWritable && targetPresets.count ? "YES" : "NO");
    IupSetAttribute(builderApplyButton, "TITLE", filteringActive ? "应用到当前过滤" : "应用并启动");
    updateFilterComparison();
}

static void invalidateBuilderPreview(void) {
    ++builderRevision;
    builderPreviewReady = 0;
    builderPreview[0] = '\0';
    IupSetAttribute(builderPreviewText, "VALUE", "");
    builderMessage(builderInput.ruleCount ? "草稿已修改，验证预览后才可应用。"
        : "暂无规则，请新增一条。当前过滤不变。", 0);
    updateBuilderButtons();
}

static const char* builderRoleText(int role) {
    if (role == FILTER_ROLE_SOURCE) return "源";
    if (role == FILTER_ROLE_DESTINATION) return "目标";
    return "源或目标";
}

/* Match the builder's address/port token separators for display. */
static int hasScopeText(const char *value) {
    return value[strspn(value, ", \t\n\r\f\v")] != '\0';
}

static const char *builderProtocolText(const FilterRule *rule) {
    if (rule->protocols == FILTER_PROTOCOL_UDP) return "UDP";
    if (rule->protocols == FILTER_PROTOCOL_TCP) return "TCP";
    if (rule->protocols == (FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP)) return "UDP+TCP";
    return hasScopeText(rule->ports) ? "UDP+TCP（按端口）" : "任意协议";
}

static void updateBuilderRulesText(void) {
    int ix, wasLoading = builderLoading;
    char key[12];
    builderLoading = 1;
    while (builderRenderedCount > builderInput.ruleCount) {
        snprintf(key, sizeof(key), "%d", builderRenderedCount--);
        IupStoreAttribute(builderRulesList, "REMOVEITEM", key);
    }
    for (ix = 0; ix < builderInput.ruleCount; ++ix) {
        const FilterRule *rule = &builderInput.rules[ix];
        char line[FILTER_ADDRESS_TEXT_MAX + FILTER_PORT_TEXT_MAX + 120];
        const char *protocol = builderProtocolText(rule);
        const int hasAddress = hasScopeText(rule->addresses), hasPort = hasScopeText(rule->ports);
        const char *existing;
        snprintf(key, sizeof(key), "%d", ix + 1);
        if (!hasAddress && !hasPort) {
            snprintf(line, sizeof(line), "%d. %s | 请填写地址或端口", ix + 1, protocol);
        } else {
            snprintf(line, sizeof(line), "%d. %s | %s地址 %s | %s端口 %s", ix + 1, protocol,
                builderRoleText(rule->addressRole), hasAddress ? rule->addresses : "任意",
                builderRoleText(rule->portRole), hasPort ? rule->ports : "任意");
        }
        existing = IupGetAttribute(builderRulesList, key);
        if (!existing || strcmp(existing, line) != 0) IupStoreAttribute(builderRulesList, key, line);
    }
    builderRenderedCount = builderInput.ruleCount;
    IupSetInt(builderRulesList, "VALUE", builderSelected + 1);
    builderLoading = wasLoading;
}

static int listValueForRole(int role) {
    return role == FILTER_ROLE_BOTH ? 1 : role == FILTER_ROLE_SOURCE ? 2 : 3;
}

static void loadBuilderRule(void) {
    const FilterRule *rule = selectedBuilderRule();
    builderLoading = 1;
    IupSetAttribute(builderDnsText, "VALUE", "");
    IupStoreAttribute(builderAddressInput, "VALUE", rule ? rule->addresses : "");
    IupStoreAttribute(builderPortInput, "VALUE", rule ? rule->ports : "");
    IupSetInt(builderAddressRoleList, "VALUE", listValueForRole(rule ? rule->addressRole : FILTER_ROLE_BOTH));
    IupSetInt(builderPortRoleList, "VALUE", listValueForRole(rule ? rule->portRole : FILTER_ROLE_BOTH));
    IupSetAttribute(builderUdpToggle, "VALUE", rule && (rule->protocols & FILTER_PROTOCOL_UDP) ? "ON" : "OFF");
    IupSetAttribute(builderTcpToggle, "VALUE", rule && (rule->protocols & FILTER_PROTOCOL_TCP) ? "ON" : "OFF");
    builderLoading = 0;
    updateBuilderButtons();
}

static int uiBuilderSelectRuleCb(Ihandle *ih, char *text, int item, int state) {
    UNREFERENCED_PARAMETER(ih);
    UNREFERENCED_PARAMETER(text);
    if (!builderLoading && state == 1 && item > 0 && item <= builderInput.ruleCount) {
        if (!builderFieldsFit()) {
            updateBuilderRulesText();
            showBuilderError("当前规则的地址或端口过长，请修改后再切换。");
        } else {
            builderSelected = item - 1;
            loadBuilderRule();
        }
    }
    return IUP_DEFAULT;
}

static int uiBuilderRoleActionCb(Ihandle *ih, char *text, int item, int state) {
    FilterRule *rule = selectedBuilderRule();
    UNREFERENCED_PARAMETER(text);
    UNREFERENCED_PARAMETER(item);
    if (!builderLoading && state == 1 && rule) {
        if (ih == builderAddressRoleList) rule->addressRole = builderRoleFromList(ih);
        if (ih == builderPortRoleList) rule->portRole = builderRoleFromList(ih);
        updateBuilderRulesText();
        invalidateBuilderPreview();
    }
    return IUP_DEFAULT;
}

static int uiBuilderProtocolActionCb(Ihandle *ih, int state) {
    FilterRule *rule = selectedBuilderRule();
    UNREFERENCED_PARAMETER(ih);
    UNREFERENCED_PARAMETER(state);
    if (!builderLoading && rule) {
        rule->protocols = 0;
        if (IupGetInt(builderUdpToggle, "VALUE")) rule->protocols |= FILTER_PROTOCOL_UDP;
        if (IupGetInt(builderTcpToggle, "VALUE")) rule->protocols |= FILTER_PROTOCOL_TCP;
        updateBuilderRulesText();
        invalidateBuilderPreview();
    }
    return IUP_DEFAULT;
}

static int uiBuilderCombineActionCb(Ihandle *ih, char *text, int item, int state) {
    UNREFERENCED_PARAMETER(text);
    if (!builderLoading && state == 1) {
        if (ih == builderDirectionList) builderInput.direction = item - 1;
        else builderInput.ruleOperator = item - 1;
        invalidateBuilderPreview();
    }
    return IUP_DEFAULT;
}

static void addBuilderRule(int duplicateIndex) {
    int index;
    if (!builderFieldsFit()) {
        showBuilderError("当前规则的地址或端口过长，请修改后再添加。");
        return;
    }
    index = filterDraftAddRule(&builderInput, duplicateIndex);
    if (index < 0) {
        showBuilderError("最多可保存 8 条草稿规则。");
        return;
    }
    builderSelected = index;
    loadBuilderRule();
    updateBuilderRulesText();
    invalidateBuilderPreview();
}

static int uiBuilderAddRuleCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    addBuilderRule(-1);
    return IUP_DEFAULT;
}

static int uiBuilderAddTemplateCb(Ihandle *ih) {
    int choice = IupGetInt(builderTemplateList, "VALUE");
    int index;
    UNREFERENCED_PARAMETER(ih);
    if (!builderFieldsFit()) {
        showBuilderError("请先缩短当前规则的地址或端口，再添加模板。");
        return IUP_DEFAULT;
    }
    if (choice == FILTER_TEMPLATE_LOOPBACK && builderInput.direction == FILTER_DIRECTION_INBOUND) {
        showBuilderError("本机回环模板不适用于仅入站。请先检查整个草稿的网络方向。");
        return IUP_DEFAULT;
    }
    index = filterDraftAddTemplate(&builderInput, choice);
    if (index < 0) {
        showBuilderError("请选择有效的模板，并确保草稿未达到 8 条规则。");
        return IUP_DEFAULT;
    }
    builderSelected = index;
    loadBuilderRule();
    updateBuilderRulesText();
    invalidateBuilderPreview();
    if (choice == FILTER_TEMPLATE_PORTS) {
        builderMessage("已添加端口模板。请填写端口后验证；当前过滤不变。", 0);
        IupSetFocus(builderPortInput);
    } else if (choice == FILTER_TEMPLATE_SERVER) {
        builderMessage("已添加服务器模板。请填写 IP 或域名后验证；当前过滤不变。", 0);
        IupSetFocus(builderAddressInput);
    } else {
        builderMessage("已添加本机回环模板：UDP 5056。可修改端口后验证；当前过滤不变。", 0);
        IupSetFocus(builderPortInput);
    }
    return IUP_DEFAULT;
}

static int uiBuilderDuplicateRuleCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    if (selectedBuilderRule()) addBuilderRule(builderSelected);
    return IUP_DEFAULT;
}

static int uiBuilderDeleteRuleCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    if (!selectedBuilderRule()) return IUP_DEFAULT;
    builderSelected = filterDraftDeleteRule(&builderInput, builderSelected);
    loadBuilderRule();
    updateBuilderRulesText();
    invalidateBuilderPreview();
    return IUP_DEFAULT;
}

static int loadTargetPresets(void) {
    wchar_t path[MAX_PATH];
    return appSidecarPath(FILTER_PRESET_FILE, path, MAX_PATH) && filterPresetsReadPath(path, &targetPresets);
}

static int saveTargetPresets(const FilterTargetPresets *candidate) {
    wchar_t path[MAX_PATH];
    return appSidecarPath(FILTER_PRESET_FILE, path, MAX_PATH) && filterPresetsWritePath(path, candidate);
}

static void showTargetPresets(int selected) {
    int i;
    IupSetAttribute(builderPresetList, "REMOVEITEM", "ALL");
    for (i = 0; i < targetPresets.count; ++i) {
        wchar_t wide[FILTER_PRESET_NAME_MAX];
        char local[FILTER_PRESET_NAME_MAX * 4], key[12];
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, targetPresets.items[i].name,
            -1, wide, FILTER_PRESET_NAME_MAX);
        BOOL usedDefault = FALSE;
        UINT codePage = GetACP();
        if (!n || !WideCharToMultiByte(codePage, codePage == CP_UTF8 ? 0 : WC_NO_BEST_FIT_CHARS,
                wide, -1, local, sizeof(local), NULL, codePage == CP_UTF8 ? NULL : &usedDefault)
                || usedDefault)
            snprintf(local, sizeof(local), "预设 %d（名称无法显示）", i + 1);
        snprintf(key, sizeof(key), "%d", i + 1);
        IupStoreAttribute(builderPresetList, key, local);
    }
    IupSetInt(builderPresetList, "VALUE", selected + 1);
    updateBuilderButtons();
}

static void setupTargetPresets(void) {
    targetPresetsWritable = loadTargetPresets();
    if (!targetPresetsWritable) {
        targetPresets.count = 0;
        IupSetAttribute(builderPresetList, "TIP", "filter-targets.dat 损坏、版本不支持或无法读取。保留原文件，不覆盖。");
        showBuilderError("无法读取过滤目标预设。原文件已保留；草稿和运行状态不受影响。");
    }
    showTargetPresets(targetPresets.count ? 0 : -1);
}

static int selectedTargetPreset(void) {
    int index = IupGetInt(builderPresetList, "VALUE") - 1;
    return index >= 0 && index < targetPresets.count ? index : -1;
}

static int closeBuilderPopup(Ihandle *button) {
    UNREFERENCED_PARAMETER(button);
    return IUP_CLOSE;
}

static int acceptBuilderPopup(Ihandle *button) {
    IupSetInt(IupGetDialog(button), "BUILDERACCEPTED", 1);
    return IUP_CLOSE;
}

static void setupBuilderPopup(Ihandle *popup, const char *title) {
    IupSetAttribute(popup, "TITLE", title);
    IupSetAttribute(popup, "MARGIN", "12x10");
    IupSetAttribute(popup, "GAP", "8");
    IupSetAttribute(popup, "RESIZE", "NO");
    IupSetAttributeHandle(popup, "PARENTDIALOG", dialog);
}

static int confirmTargetChange(const char *title, const char *message, const char *action) {
    Ihandle *cancel = IupButton("取消", NULL), *accept = IupButton(action, NULL);
    Ihandle *popup = IupDialog(IupVbox(IupLabel(message),
        IupHbox(IupFill(), cancel, accept, NULL), NULL));
    int accepted;
    setupBuilderPopup(popup, title);
    IupSetAttributeHandle(popup, "DEFAULTENTER", cancel);
    IupSetAttributeHandle(popup, "DEFAULTESC", cancel);
    IupSetAttributeHandle(popup, "STARTFOCUS", cancel);
    IupSetCallback(cancel, "ACTION", closeBuilderPopup);
    IupSetCallback(accept, "ACTION", acceptBuilderPopup);
    IupPopup(popup, IUP_CENTERPARENT, IUP_CENTERPARENT);
    accepted = IupGetInt(popup, "BUILDERACCEPTED");
    IupDestroy(popup);
    return accepted;
}

static int uiBuilderDetailCb(Ihandle *ih) {
    const FilterRule *rule = selectedBuilderRule();
    char details[FILTER_ADDRESS_TEXT_MAX + FILTER_PORT_TEXT_MAX + 384];
    Ihandle *body, *close, *popup;
    UNREFERENCED_PARAMETER(ih);
    if (!rule) return IUP_DEFAULT;
    if (!builderFieldsFit()) {
        showBuilderError("请先缩短当前输入，再查看完整规则。");
        return IUP_DEFAULT;
    }
    snprintf(details, sizeof(details),
        "草稿第 %d 条｜%s\r\n网络方向（整个草稿）：%s\r\n\r\n"
        "%s地址：%s\r\n\r\n%s端口：%s%s",
        builderSelected + 1, builderProtocolText(rule), builderDirectionText(),
        builderRoleText(rule->addressRole), hasScopeText(rule->addresses) ? rule->addresses : "任意",
        builderRoleText(rule->portRole), hasScopeText(rule->ports) ? rule->ports : "任意",
        !hasScopeText(rule->addresses) && !hasScopeText(rule->ports)
            ? "\r\n\r\n此规则尚未填写地址或端口，不能验证。" : "");
    body = IupMultiLine(NULL);
    close = IupButton("关闭", NULL);
    popup = IupDialog(IupVbox(body, IupHbox(IupFill(), close, NULL), NULL));
    setupBuilderPopup(popup, "完整草稿规则（只读）");
    IupSetAttribute(body, "READONLY", "YES");
    IupSetAttribute(body, "WORDWRAP", "YES");
    IupSetAttribute(body, "VISIBLECOLUMNS", "54");
    IupSetAttribute(body, "VISIBLELINES", "9");
    IupSetAttribute(body, "EXPAND", "HORIZONTAL");
    IupStoreAttribute(body, "VALUE", details);
    IupSetAttributeHandle(popup, "STARTFOCUS", close);
    IupSetAttributeHandle(popup, "DEFAULTESC", close);
    IupSetCallback(close, "ACTION", closeBuilderPopup);
    IupPopup(popup, IUP_CENTERPARENT, IUP_CENTERPARENT);
    IupDestroy(popup);
    return IUP_DEFAULT;
}

static int uiTargetPresetLoadCb(Ihandle *ih) {
    int i = selectedTargetPreset();
    UNREFERENCED_PARAMETER(ih);
    if (i < 0) return IUP_DEFAULT;
    if (!builderFieldsFit() || (!filterDraftEqual(&builderInput, &builderCleanDraft)
        && !filterDraftEqual(&builderInput, &targetPresets.items[i].draft))) {
        if (!confirmTargetChange("加载目标预设", "加载会替换未保存的规则草稿。\n正在运行的过滤不会改变。",
                "替换草稿")) return IUP_DEFAULT;
    }
    builderInput = targetPresets.items[i].draft;
    builderCleanDraft = builderInput;
    builderLoading = 1;
    IupSetInt(builderDirectionList, "VALUE", builderInput.direction + 1);
    IupSetInt(builderRuleOperatorList, "VALUE", builderInput.ruleOperator + 1);
    builderLoading = 0;
    builderSelected = 0;
    loadBuilderRule();
    updateBuilderRulesText();
    invalidateBuilderPreview();
    builderMessage("已载入过滤草稿，请重新验证后再应用；当前过滤和弱网参数不变。", 0);
    return IUP_DEFAULT;
}

static int targetNameToUtf8(char local[], char result[FILTER_PRESET_NAME_MAX]) {
    wchar_t wide[256];
    char *start = local, *end = local + strlen(local);
    while (start < end && *start == ' ') ++start;
    while (end > start && end[-1] == ' ') *--end = '\0';
    if (!*start || strpbrk(start, "\r\n\t")) return 0;
    if (!MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, start, -1, wide, 256)) return 0;
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1,
        result, FILTER_PRESET_NAME_MAX, NULL, NULL) != 0;
}

static int askTargetName(char local[], size_t capacity) {
    Ihandle *name = IupText(NULL), *save = IupButton("保存", NULL), *cancel = IupButton("取消", NULL);
    Ihandle *popup = IupDialog(IupVbox(
        IupLabel("名称（例如：大厅服务器）"), name,
        IupHbox(IupFill(), save, cancel, NULL), NULL));
    const char *value;
    int accepted;
    IupSetAttribute(name, "EXPAND", "HORIZONTAL");
    IupSetAttribute(name, "VISIBLECOLUMNS", "28");
    setupBuilderPopup(popup, "保存过滤目标");
    /* Do not submit on Enter while editing or confirming an IME candidate. */
    IupSetAttributeHandle(popup, "DEFAULTESC", cancel);
    IupSetAttributeHandle(popup, "STARTFOCUS", name);
    IupSetCallback(save, "ACTION", acceptBuilderPopup);
    IupSetCallback(cancel, "ACTION", closeBuilderPopup);
    IupPopup(popup, IUP_CENTERPARENT, IUP_CENTERPARENT);
    accepted = IupGetInt(popup, "BUILDERACCEPTED");
    if (accepted) {
        value = IupGetAttribute(name, "VALUE");
        if (value && strlen(value) < capacity) memcpy(local, value, strlen(value) + 1);
    }
    IupDestroy(popup);
    return accepted;
}

static int uiTargetPresetSaveCb(Ihandle *ih) {
    char local[256] = "", name[FILTER_PRESET_NAME_MAX];
    FilterTargetPresets *candidate;
    int i;
    UNREFERENCED_PARAMETER(ih);
    if (!targetPresetsWritable || !builderPreviewReady || builderJob.thread) return IUP_DEFAULT;
    if (!askTargetName(local, sizeof(local))) return IUP_DEFAULT;
    if (!targetNameToUtf8(local, name)) {
        showBuilderError("请输入非空的单行名称，最多 96 个 UTF-8 字节。");
        return IUP_DEFAULT;
    }
    i = filterPresetsFind(&targetPresets, name);
    if (i >= 0 && !confirmTargetChange("同名过滤目标", "要用当前草稿覆盖同名预设吗？",
            "覆盖预设")) return IUP_DEFAULT;
    if (i < 0 && targetPresets.count >= FILTER_PRESET_MAX) {
        showBuilderError("最多保存 16 个过滤目标，请删除不再使用的预设。");
        return IUP_DEFAULT;
    }
    candidate = malloc(sizeof(*candidate));
    if (!candidate) {
        showBuilderError("内存不足，无法保存过滤目标。");
        return IUP_DEFAULT;
    }
    *candidate = targetPresets;
    if (i < 0) i = candidate->count++;
    strcpy(candidate->items[i].name, name);
    candidate->items[i].draft = builderInput;
    if (saveTargetPresets(candidate)) {
        targetPresets = *candidate;
        builderCleanDraft = builderInput;
        showTargetPresets(i);
        builderMessage("已保存过滤目标；不包含弱网参数，也没有应用草稿。", 0);
    } else {
        showBuilderError("保存失败。请检查程序目录是否可写；之前保存的预设保持不变。");
    }
    free(candidate);
    return IUP_DEFAULT;
}

static int uiTargetPresetDeleteCb(Ihandle *ih) {
    FilterTargetPresets *candidate;
    int i = selectedTargetPreset(), tail;
    UNREFERENCED_PARAMETER(ih);
    if (!targetPresetsWritable || i < 0
        || !confirmTargetChange("删除过滤目标", "删除选中的已保存预设？\n当前草稿和生效过滤不受影响。",
            "删除预设")) return IUP_DEFAULT;
    candidate = malloc(sizeof(*candidate));
    if (!candidate) {
        showBuilderError("内存不足，无法删除过滤目标。");
        return IUP_DEFAULT;
    }
    tail = targetPresets.count - i - 1;
    *candidate = targetPresets;
    if (tail) memmove(&candidate->items[i], &candidate->items[i + 1], (size_t)tail * sizeof(candidate->items[0]));
    memset(&candidate->items[--candidate->count], 0, sizeof(candidate->items[0]));
    if (saveTargetPresets(candidate)) {
        targetPresets = *candidate;
        showTargetPresets(i >= targetPresets.count ? targetPresets.count - 1 : i);
        builderMessage("已删除保存的预设；当前草稿和生效过滤不变。", 0);
    } else {
        showBuilderError("删除失败，已保存的预设保持不变。");
    }
    free(candidate);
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
        DWORD started = GetTickCount();
        builderJob.ok = filterResolveAddressList(builderJob.domain, addresses,
            &builderJob.count, builderJob.error);
        builderJob.dnsElapsed = GetTickCount() - started;
        GetLocalTime(&builderJob.dnsTime);
        if (builderJob.ok && !builderJob.count) {
            snprintf(builderJob.error, sizeof(builderJob.error), "请先输入地址或域名。");
            builderJob.ok = 0;
        }
        if (builderJob.ok) {
            for (ix = 0; ix < builderJob.count; ++ix) {
                size_t n = strlen(addresses[ix].host);
                if (ix) builderJob.dnsResults[used++] = ',';
                memcpy(builderJob.dnsResults + used, addresses[ix].host, n + 1);
                used += n;
            }
        }
    }
    return 0;
}

static void startBuilderJob(int operation) {
    if (builderJob.thread) return;
    if (!builderFieldsFit()) {
        showBuilderError("地址或端口过长，请先修正当前规则。");
        return;
    }
    if (!builderInput.ruleCount || (operation == BUILDER_RESOLVE && !selectedBuilderRule())) {
        showBuilderError("请先新增并填写规则。");
        return;
    }
    memset(&builderJob, 0, sizeof(builderJob));
    builderJob.input = builderInput;
    builderJob.revision = builderRevision;
    builderJob.selected = builderSelected;
    builderJob.operation = operation;
    strcpy(builderJob.domain, IupGetAttribute(builderAddressInput, "VALUE"));
    builderJob.thread = (HANDLE)_beginthreadex(NULL, 0, runBuilderJob, NULL, 0, NULL);
    if (!builderJob.thread) {
        showBuilderError("无法启动后台解析任务，正在生效的过滤保持不变。");
        return;
    }
    updateBuilderButtons();
    builderMessage("正在后台解析或验证。仍可停止当前过滤。", 0);
}

static void pollBuilderJob(void) {
    const char *compileError = NULL;
    UINT position = 0;
    if (!builderJob.thread || WaitForSingleObject(builderJob.thread, 0) != WAIT_OBJECT_0) return;
    CloseHandle(builderJob.thread);
    builderJob.thread = NULL;
    if (builderJob.revision != builderRevision ||
        (builderJob.operation == BUILDER_RESOLVE && builderJob.selected != builderSelected)) {
        builderMessage("编辑内容已变化，已丢弃本次结果；请重新验证。", 0);
    } else if (!builderJob.ok) {
        showBuilderError(builderJob.error[0] ? builderJob.error : "解析或验证失败。");
    } else if (builderJob.operation == BUILDER_RESOLVE) {
        char details[sizeof(builderJob.dnsResults) + 128];
        snprintf(details, sizeof(details), "本机 %02u:%02u:%02u ｜ %lu ms ｜ %d 个地址：%s",
            (unsigned)builderJob.dnsTime.wHour, (unsigned)builderJob.dnsTime.wMinute,
            (unsigned)builderJob.dnsTime.wSecond, (unsigned long)builderJob.dnsElapsed,
            builderJob.count, builderJob.dnsResults);
        IupStoreAttribute(builderDnsText, "VALUE", details);
        IupSetAttribute(builderAdvanced, "STATE", "OPEN");
        builderMessage("解析结果仅供查看。原域名保留，请重新验证草稿。", 0);
    } else if (!WinDivertHelperCompileFilter(builderJob.result, WINDIVERT_LAYER_NETWORK,
            NULL, 0, &compileError, &position)) {
        snprintf(builderJob.error, sizeof(builderJob.error), "表达式位置 %u：%s",
            (unsigned int)position, compileError ? compileError : "过滤语法错误");
        showBuilderError(builderJob.error);
    } else {
        int ix, common = FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP;
        char summary[MSG_BUFSIZE];
        const char *direction = builderDirectionText();
        for (ix = 0; ix < builderJob.input.ruleCount; ++ix) {
            if (builderJob.input.rules[ix].protocols) common &= builderJob.input.rules[ix].protocols;
        }
        strcpy(builderPreview, builderJob.result);
        IupStoreAttribute(builderPreviewText, "VALUE", builderPreview);
        builderPreviewReady = 1;
        snprintf(summary, sizeof(summary), "草稿已验证：%s，%d 条规则，%s。%s",
            direction, builderInput.ruleCount,
            builderInput.ruleOperator == FILTER_COMBINE_AND ? "须全部满足" : "满足任一条",
            builderInput.ruleOperator == FILTER_COMBINE_AND && !common
                ? "协议互斥，可能没有匹配流量。" : "尚未改变生效过滤。");
        builderMessage(summary, 0);
    }
    updateBuilderButtons();
}

static int uiBuilderGenerateCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    invalidateBuilderPreview();
    startBuilderJob(BUILDER_GENERATE);
    return IUP_DEFAULT;
}

static int uiBuilderApplyCb(Ihandle *ih) {
    DWORD deadline = 0;
    BOOL timed;
    char error[MSG_BUFSIZE];
    UNREFERENCED_PARAMETER(ih);
    if (!builderPreviewReady || builderJob.thread) return IUP_DEFAULT;
    if (!uiInputsValidExcept(filterText)) {
        showBuilderError("请先修正模块或时长输入；当前过滤未改变。");
        return IUP_DEFAULT;
    }
    timed = filteringActive && controlGetDeadline(&deadline);
    if (timed && (LONG)(GetTickCount() - deadline) >= 0) {
        showBuilderError("当前定时场景正在停止。停滤后可明确重新启动。");
        return IUP_DEFAULT;
    }
    if (applyFiltering(builderPreview, 1, NULL, timed, &deadline, error, TRUE)) {
        builderMessage("已明确应用此草稿。可继续编辑；修改不会立即影响当前过滤。", 0);
    } else {
        showBuilderError(error);
    }
    updateStatusSummary();
    return IUP_DEFAULT;
}

static int uiBuilderClearCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    memset(builderInput.rules, 0, sizeof(builderInput.rules));
    builderInput.ruleCount = 0;
    builderSelected = -1;
    loadBuilderRule();
    updateBuilderRulesText();
    invalidateBuilderPreview();
    return IUP_DEFAULT;
}

static int uiBuilderInputCb(Ihandle *ih) {
    FilterRule *rule = selectedBuilderRule();
    if (builderLoading || !rule) return IUP_DEFAULT;
    if (ih == builderAddressInput) IupSetAttribute(builderDnsText, "VALUE", "");
    invalidateBuilderPreview();
    if (!builderFieldsFit()) {
        showBuilderError("地址或端口过长，请缩短当前规则输入。");
        return IUP_DEFAULT;
    }
    strcpy(rule->addresses, IupGetAttribute(builderAddressInput, "VALUE"));
    strcpy(rule->ports, IupGetAttribute(builderPortInput, "VALUE"));
    updateBuilderRulesText();
    return IUP_DEFAULT;
}

static int uiBuilderResolveCb(Ihandle *ih) {
    UNREFERENCED_PARAMETER(ih);
    if (builderJob.thread || !selectedBuilderRule()) return IUP_DEFAULT;
    invalidateBuilderPreview();
    IupSetAttribute(builderDnsText, "VALUE", "");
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
    if (filterMatchLabel) {
        const char *shown = IupGetAttribute(filterMatchLabel, "TITLE");
        if (!filteringActive) {
            snprintf(summary, sizeof(summary), "过滤未运行");
        } else {
            DWORD count = (DWORD)recvTotal - filterMatchBase;
            int noMatch = !count && GetTickCount() - filterMatchStarted >= 3000;
            snprintf(summary, sizeof(summary), "本次捕获 %lu 包%s", (unsigned long)count,
                noMatch ? "｜暂未匹配：请产生测试流量，并核对地址、端口和方向。" : "");
        }
        if (!shown || strcmp(shown, summary) != 0) IupStoreAttribute(filterMatchLabel, "TITLE", summary);
    }
    if (activeFilterText) {
        const char *value = filteringActive ? controlRunningFilter : "（未启动过滤）";
        const char *shown = IupGetAttribute(activeFilterText, "VALUE");
        if (!shown || strcmp(shown, value) != 0) IupStoreAttribute(activeFilterText, "VALUE", value);
        updateFilterComparison();
        {
            const char *caption = filteringActive ? "应用到当前过滤" : "应用并启动";
            const char *oldCaption = IupGetAttribute(builderApplyButton, "TITLE");
            if (!oldCaption || strcmp(oldCaption, caption) != 0)
                IupSetAttribute(builderApplyButton, "TITLE", caption);
        }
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
    /* Sample before the driver starts receiving, so the first packet counts too. */
    filterMatchBase = (DWORD)recvTotal;
    if (divertStart(filter, snapshot, timed, deadline, relative, error) == 0) {
        showStatus(error);
        controlTouch();
        return FALSE;
    }

    filterMatchStarted = GetTickCount();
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
    IupSetAttribute(filterButton, "TITLE", "按手写表达式启动");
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

static BOOL applyFiltering(const char *filter, short filtering, const ControlSnapshot *snapshot,
    BOOL timed, DWORD *deadline, char error[], BOOL fromDraft) {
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
        if (fromDraft) return TRUE;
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
    if (startFiltering(target, snapshot, timed, deadline, !fromDraft, error)) {
        if (fromDraft) {
            if (timed) controlRestoreDeadline(*deadline);
        } else {
            IupStoreAttribute(filterText, "VALUE", target);
            validateFilterInput();
        }
        return TRUE;
    }
    /* No new snapshot was published. Restore the old filter with its old
       deadline, unless that scene has already expired. */
    if (wasRunning && (!priorTimed || (LONG)(GetTickCount() - priorDeadline) < 0)) {
        if (startFiltering(prior, NULL, priorTimed, &priorDeadline, FALSE, restoreError)) {
            if (!fromDraft) {
                IupStoreAttribute(filterText, "VALUE", prior);
                validateFilterInput();
            }
            if (priorTimed) controlRestoreDeadline(priorDeadline);
        } else {
            size_t used = strlen(error);
            snprintf(error + used, MSG_BUFSIZE - used, "；旧过滤恢复失败，当前已停滤");
        }
    }
    showStatus(error);
    return FALSE;
}

BOOL controlApplyFiltering(const char *filter, short filtering, const ControlSnapshot *snapshot,
    BOOL timed, DWORD *deadline, char error[]) {
    return applyFiltering(filter, filtering, snapshot, timed, deadline, error, FALSE);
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
    /* The worker never owns GUI resources. */
    return 0;
}
