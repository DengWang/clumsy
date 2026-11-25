// duplicate packet module
#include <stdlib.h>
#include "iup.h"
#include "common.h"
#define NAME "duplicate"
#define COPIES_MIN "2"
#define COPIES_MAX "50"
#define COPIES_COUNT 2

static Ihandle *inboundCheckbox, *outboundCheckbox, *chanceInput, *countInput;

// 非静态：控制通道（control.c）与 UI 双路写入
volatile short dupEnabled = 0,
    dupInbound = 1, dupOutbound = 1,
    dupChance = 1000, // [0-10000]
    dupCount = COPIES_COUNT; // how many copies to duplicate
volatile LONG dupTotal = 0; // 累计复制出的额外包数，供 status.txt 对账

static Ihandle* dupSetupUI() {
    Ihandle *dupControlsBox = IupHbox(
        IupLabel("总份数:"),
        countInput = IupText(NULL),
        inboundCheckbox = IupToggle("入站", NULL),
        outboundCheckbox = IupToggle("出站", NULL),
        IupLabel("概率(%):"),
        chanceInput = IupText(NULL),
        NULL
        );

    IupSetAttribute(chanceInput, "VISIBLECOLUMNS", "4");
    IupSetAttribute(chanceInput, "VALUE", "10.0");
    IupSetCallback(chanceInput, "VALUECHANGED_CB", uiSyncChance);
    IupSetAttribute(chanceInput, SYNCED_VALUE, (char*)&dupChance);
    IupSetAttribute(chanceInput, INPUT_HINT_KIND, "chance");
    IupSetAttribute(chanceInput, "TIP", "0~100%；匹配包的重复概率");
    IupSetCallback(inboundCheckbox, "ACTION", (Icallback)uiSyncToggle);
    IupSetAttribute(inboundCheckbox, SYNCED_VALUE, (char*)&dupInbound);
    IupSetCallback(outboundCheckbox, "ACTION", (Icallback)uiSyncToggle);
    IupSetAttribute(outboundCheckbox, SYNCED_VALUE, (char*)&dupOutbound);
    // sync count
    IupSetAttribute(countInput, "VISIBLECOLUMNS", "3");
    IupSetAttribute(countInput, "VALUE", STR(COPIES_COUNT));
    IupSetCallback(countInput, "VALUECHANGED_CB", (Icallback)uiSyncInteger);
    IupSetAttribute(countInput, SYNCED_VALUE, (char*)&dupCount);
    IupSetAttribute(countInput, INTEGER_MAX, COPIES_MAX);
    IupSetAttribute(countInput, INTEGER_MIN, COPIES_MIN);
    IupSetAttribute(countInput, INPUT_HINT_KIND, "duplicate");
    IupSetAttribute(countInput, "TIP", "2~50；2 表示原包 + 1 个额外副本");

    // enable by default to avoid confusing
    IupSetAttribute(inboundCheckbox, "VALUE", "ON");
    IupSetAttribute(outboundCheckbox, "VALUE", "ON");

    if (parameterized) {
        setFromParameter(inboundCheckbox, "VALUE", NAME"-inbound");
        setFromParameter(outboundCheckbox, "VALUE", NAME"-outbound");
        setFromParameter(chanceInput, "VALUE", NAME"-chance");
        setFromParameter(countInput, "VALUE", NAME"-count");
    }

    return dupControlsBox;
}

static void dupStartup() {
    LOG("dup enabled");
}

static void dupCloseDown(PacketNode *head, PacketNode *tail) {
    UNREFERENCED_PARAMETER(head);
    UNREFERENCED_PARAMETER(tail);
    LOG("dup disabled");
}

static short dupProcess(PacketNode *head, PacketNode *tail) {
    short duped = FALSE;
    PacketNode *pac = head->next;
    while (pac != tail) {
        if (checkDirection(pac->addr.Outbound, dupInbound, dupOutbound)
            && calcChance(dupChance)) {
            short copies = dupCount - 1;
            LOG("duplicating w/ chance %.1f%%, cloned additionally %d packets", dupChance/100.0, copies);
            while (copies--) {
                PacketNode *copy = createNode(pac->packet, pac->packetLen, &(pac->addr));
                insertBefore(copy, pac); // must insertBefore or next packet is still pac
                InterlockedIncrement(&dupTotal);
            }
            duped = TRUE;
        }
        pac = pac->next;
    }
    return duped;
}

Module dupModule = {
    "重复包",
    NAME,
    (short*)&dupEnabled,
    dupSetupUI,
    dupStartup,
    dupCloseDown,
    dupProcess,
    // runtime fields
    0, 0, NULL, NULL, NULL
};