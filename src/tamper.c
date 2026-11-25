// tampering packet module
#include "iup.h"
#include "windivert.h"
#include "common.h"
#define NAME "tamper"

static Ihandle *inboundCheckbox, *outboundCheckbox, *chanceInput, *checksumCheckbox;

// 非静态：控制通道（control.c）与 UI 双路写入
volatile short tamperEnabled = 0,
    tamperInbound = 1,
    tamperOutbound = 1,
    tamperChance = 1000, // [0 - 10000]
    tamperDoChecksum = 1; // recompute checksum after after tampering
volatile LONG tamperTotal = 0; // 累计篡改包数，供 status.txt 对账

static Ihandle* tamperSetupUI() {
    Ihandle *dupControlsBox = IupHbox(
        checksumCheckbox = IupToggle("重算校验和", NULL),
        inboundCheckbox = IupToggle("入站", NULL),
        outboundCheckbox = IupToggle("出站", NULL),
        IupLabel("概率(%):"),
        chanceInput = IupText(NULL),
        NULL
        );

    IupSetAttribute(chanceInput, "VISIBLECOLUMNS", "4");
    IupSetAttribute(chanceInput, "VALUE", "10.0");
    IupSetCallback(chanceInput, "VALUECHANGED_CB", uiSyncChance);
    IupSetAttribute(chanceInput, SYNCED_VALUE, (char*)&tamperChance);
    IupSetAttribute(chanceInput, INPUT_HINT_KIND, "chance");
    IupSetAttribute(chanceInput, "TIP", "0~100%；匹配包载荷篡改概率");
    IupSetCallback(inboundCheckbox, "ACTION", (Icallback)uiSyncToggle);
    IupSetAttribute(inboundCheckbox, SYNCED_VALUE, (char*)&tamperInbound);
    IupSetCallback(outboundCheckbox, "ACTION", (Icallback)uiSyncToggle);
    IupSetAttribute(outboundCheckbox, SYNCED_VALUE, (char*)&tamperOutbound);
    // sync doChecksum
    IupSetCallback(checksumCheckbox, "ACTION", (Icallback)uiSyncToggle);
    IupSetAttribute(checksumCheckbox, SYNCED_VALUE, (char*)&tamperDoChecksum);
    IupSetAttribute(checksumCheckbox, "TIP", "篡改载荷后重算校验和；关闭可模拟校验和错误");

    // enable by default to avoid confusing
    IupSetAttribute(inboundCheckbox, "VALUE", "ON");
    IupSetAttribute(outboundCheckbox, "VALUE", "ON");
    IupSetAttribute(checksumCheckbox, "VALUE", "ON");

    if (parameterized) {
        setFromParameter(inboundCheckbox, "VALUE", NAME"-inbound");
        setFromParameter(outboundCheckbox, "VALUE", NAME"-outbound");
        setFromParameter(chanceInput, "VALUE", NAME"-chance");
        setFromParameter(checksumCheckbox, "VALUE", NAME"-checksum");
    }

    return dupControlsBox;
}

// patterns covers every bit
#define PATTERN_CNT 8
static char patterns[] = {
    0x64,
    0x13,
    0x88,

    0x40,
    0x1F,
    0xA0,

    0xAA,
    0x55
};
static int patIx; // put this here to give a more random results

static void tamperStartup() {
    LOG("tamper enabled");
    patIx = 0;
}

static void tamperCloseDown(PacketNode *head, PacketNode *tail) {
    UNREFERENCED_PARAMETER(head);
    UNREFERENCED_PARAMETER(tail);
    LOG("tamper disabled");
}

static INLINE_FUNCTION void tamper_buf(char *buf, UINT len) {
    UINT ix;
    for (ix = 0; ix < len; ++ix) {
        buf[ix] ^= patterns[patIx++ & 0x7];
    }
}

static short tamperProcess(PacketNode *head, PacketNode *tail) {
    short tampered = FALSE;
    PacketNode *pac = head->next;
    while (pac != tail) {
        if (checkDirection(pac->addr.Outbound, tamperInbound, tamperOutbound)
            && calcChance(tamperChance)) {
            char *data = NULL;
            UINT dataLen = 0;
            if (WinDivertHelperParsePacket(pac->packet, pac->packetLen, NULL, NULL, NULL, NULL,
                NULL, NULL, NULL, (PVOID*)&data, &dataLen, NULL, NULL) 
                && data != NULL && dataLen != 0) {
                // try to tamper the central part of the packet,
                // since common packets put their checksum at head or tail
                if (dataLen <= 4) {
                    // for short packet just tamper it all
                    tamper_buf(data, dataLen);
                    LOG("tampered w/ chance %.1f, dochecksum: %d, short packet changed all", tamperChance/100.0, tamperDoChecksum);
                } else {
                    // for longer ones process 1/4 of the lens start somewhere in the middle
                    UINT len = dataLen;
                    UINT len_d4 = len / 4;
                    tamper_buf(data + len/2 - len_d4/2 + 1, len_d4);
                    LOG("tampered w/ chance %.1f, dochecksum: %d, changing %d bytes out of %u", tamperChance/100.0, tamperDoChecksum, len_d4, len);
                }
                // FIXME checksum seems to have some problem
                if (tamperDoChecksum) {
                    WinDivertHelperCalcChecksums(pac->packet, pac->packetLen, NULL, 0);
                }
                InterlockedIncrement(&tamperTotal);
                tampered = TRUE;
            }

        }
        pac = pac->next;
    }
    return tampered;
}

Module tamperModule = {
    "篡改",
    NAME,
    (short*)&tamperEnabled,
    tamperSetupUI,
    tamperStartup,
    tamperCloseDown,
    tamperProcess,
    // runtime fields
    0, 0, NULL, NULL, NULL
};
