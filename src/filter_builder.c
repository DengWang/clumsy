#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include "common.h"
#include "filter_builder.h"

#define FILTER_EXPRESSION_MAX 480

static void builderError(char *error, const char *fmt, ...) {
    va_list args;
    if (!error) return;
    va_start(args, fmt);
    vsnprintf(error, MSG_BUFSIZE, fmt, args);
    va_end(args);
    error[MSG_BUFSIZE - 1] = '\0';
}

static int appendText(char *buffer, int bufferSize, const char *fmt, ...) {
    int used = (int)strlen(buffer);
    int written;
    va_list args;
    if (used >= bufferSize) return 0;
    va_start(args, fmt);
    written = vsnprintf(buffer + used, (size_t)(bufferSize - used), fmt, args);
    va_end(args);
    return written >= 0 && used + written < bufferSize;
}

static int nextToken(const char **text, char *token, int tokenSize) {
    const char *start;
    int length;
    while (**text == ',' || isspace((unsigned char)**text)) ++*text;
    if (!**text) return 0;
    start = *text;
    while (**text && **text != ',' && !isspace((unsigned char)**text)) ++*text;
    length = (int)(*text - start);
    if (length <= 0 || length >= tokenSize) return -1;
    memcpy(token, start, (size_t)length);
    token[length] = '\0';
    return 1;
}

static int parsePort(const char *text, int *value) {
    char *end;
    long parsed = strtol(text, &end, 10);
    if (!text[0] || *end || parsed < 1 || parsed > 65535) return 0;
    *value = (int)parsed;
    return 1;
}

static int comparePortRanges(const void *left, const void *right) {
    const FilterPortRange *a = (const FilterPortRange*)left;
    const FilterPortRange *b = (const FilterPortRange*)right;
    if (a->from != b->from) return a->from - b->from;
    return a->to - b->to;
}

static int parsePorts(const char *text, FilterPortRange *ranges, int *rangeCount, char error[]) {
    char token[64];
    int status, count = 0;
    *rangeCount = 0;
    while ((status = nextToken(&text, token, sizeof(token))) != 0) {
        char *dash;
        FilterPortRange range;
        int ix;
        if (status < 0) {
            builderError(error, "端口项过长");
            return 0;
        }
        dash = strchr(token, '-');
        if (dash) {
            *dash = '\0';
            if (!parsePort(token, &range.from) || !parsePort(dash + 1, &range.to)) {
                builderError(error, "端口范围格式错误：'%s-%s'", token, dash + 1);
                return 0;
            }
            if (range.from > range.to) {
                builderError(error, "端口范围起点不能大于终点：%d-%d", range.from, range.to);
                return 0;
            }
        } else {
            if (!parsePort(token, &range.from)) {
                builderError(error, "端口需要 1~65535 的整数：'%s'", token);
                return 0;
            }
            range.to = range.from;
        }
        for (ix = 0; ix < count; ++ix) {
            if (ranges[ix].from == range.from && ranges[ix].to == range.to) break;
        }
        if (ix < count) continue;
        if (count >= FILTER_PORT_MAX) {
            builderError(error, "最多支持 %d 个不同端口或范围", FILTER_PORT_MAX);
            return 0;
        }
        ranges[count++] = range;
    }
    if (count > 1) {
        int ix = 0;
        qsort(ranges, (size_t)count, sizeof(ranges[0]), comparePortRanges);
        while (ix < count - 1) {
            if (ranges[ix + 1].from <= ranges[ix].to + 1) {
                if (ranges[ix + 1].to > ranges[ix].to) ranges[ix].to = ranges[ix + 1].to;
                memmove(&ranges[ix + 1], &ranges[ix + 2], (size_t)(count - ix - 2) * sizeof(ranges[0]));
                --count;
            } else {
                ++ix;
            }
        }
    }
    *rangeCount = count;
    return 1;
}

static int parseAddresses(const char *text, FilterAddress *addresses, int *addressCount, char error[]) {
    char token[256];
    int status, count = 0;
    *addressCount = 0;
    while ((status = nextToken(&text, token, sizeof(token))) != 0) {
        FilterAddress resolved[FILTER_ADDRESS_MAX];
        int resolvedCount = 0, ix, jx;
        if (status < 0) {
            builderError(error, "地址或域名项过长");
            return 0;
        }
        if (!resolveDomainAddresses(token, resolved, FILTER_ADDRESS_MAX, &resolvedCount, error)) return 0;
        for (ix = 0; ix < resolvedCount; ++ix) {
            for (jx = 0; jx < count; ++jx) {
                if (addresses[jx].family == resolved[ix].family
                    && strcmp(addresses[jx].host, resolved[ix].host) == 0) break;
            }
            if (jx < count) continue;
            if (count >= FILTER_ADDRESS_MAX) {
                builderError(error, "最多支持 %d 个不同地址", FILTER_ADDRESS_MAX);
                return 0;
            }
            addresses[count++] = resolved[ix];
        }
    }
    *addressCount = count;
    return 1;
}

static int appendAddressGroup(char *group, int groupSize, const FilterRule *rule,
    const FilterAddress *addresses, int addressCount, int family) {
    const char *familyName = family == AF_INET ? "ip" : "ipv6";
    int terms = 0, ix;
    group[0] = '\0';
    for (ix = 0; ix < addressCount; ++ix) {
        if (addresses[ix].family != family) continue;
        if (terms > 0 && !appendText(group, groupSize, " or ")) return 0;
        if (rule->addressRole == FILTER_ROLE_BOTH) {
            if (!appendText(group, groupSize, "(%s.DstAddr == %s or %s.SrcAddr == %s)",
                familyName, addresses[ix].host, familyName, addresses[ix].host)) return 0;
        } else {
            const char *field = rule->addressRole == FILTER_ROLE_SOURCE ? "SrcAddr" : "DstAddr";
            if (!appendText(group, groupSize, "%s.%s == %s", familyName, field, addresses[ix].host)) return 0;
        }
        ++terms;
    }
    return terms > 0;
}

static int appendPortGroup(char *group, int groupSize, const FilterRule *rule,
    const FilterPortRange *ranges, int rangeCount, int protocol) {
    const char *protocolName = protocol == FILTER_PROTOCOL_TCP ? "tcp" : "udp";
    int terms = 0, ix;
    group[0] = '\0';
    for (ix = 0; ix < rangeCount; ++ix) {
        const FilterPortRange *range = &ranges[ix];
        if (terms > 0 && !appendText(group, groupSize, " or ")) return 0;
        if (rule->portRole == FILTER_ROLE_BOTH) {
            if (!appendText(group, groupSize, "(")) return 0;
            if (range->from == range->to) {
                if (!appendText(group, groupSize, "%s.DstPort == %d or %s.SrcPort == %d",
                    protocolName, range->from, protocolName, range->from)) return 0;
            } else if (!appendText(group, groupSize,
                "(%s.DstPort >= %d and %s.DstPort <= %d) or (%s.SrcPort >= %d and %s.SrcPort <= %d)",
                protocolName, range->from, protocolName, range->to,
                protocolName, range->from, protocolName, range->to)) return 0;
            if (!appendText(group, groupSize, ")")) return 0;
        } else {
            const char *field = rule->portRole == FILTER_ROLE_SOURCE ? "SrcPort" : "DstPort";
            if (range->from == range->to) {
                if (!appendText(group, groupSize, "%s.%s == %d", protocolName, field, range->from)) return 0;
            } else if (!appendText(group, groupSize, "%s.%s >= %d and %s.%s <= %d",
                protocolName, field, range->from, protocolName, field, range->to)) return 0;
        }
        ++terms;
    }
    return terms > 0;
}

static int appendBranch(char *filter, int filterSize, const char *branch,
    int *branchCount, const char *joinOperator) {
    if (*branchCount > 0 && !appendText(filter, filterSize, " %s ", joinOperator)) return 0;
    if (!appendText(filter, filterSize, "(%s)", branch)) return 0;
    ++*branchCount;
    return 1;
}

static int appendTerm(char *buffer, int bufferSize, const char *term) {
    if (!term[0]) return 1;
    return appendText(buffer, bufferSize, "%s%s", buffer[0] ? " and " : "", term);
}

int buildFilterExpression(const FilterBuilderInput *input, char *filter, int filterSize, char error[]) {
    int ruleIx, branchCount = 0, hasLoopbackAddress = 1, allAddressCount = 0;
    if (!input || !filter || filterSize <= 0) return 0;
    if (filterSize > FILTER_EXPRESSION_MAX) filterSize = FILTER_EXPRESSION_MAX;
    filter[0] = '\0';
    if (input->ruleCount <= 0 || input->ruleCount > FILTER_RULE_MAX) {
        builderError(error, "规则数量需要在 1~%d 之间", FILTER_RULE_MAX);
        return 0;
    }
    if (input->ruleOperator != FILTER_COMBINE_OR && input->ruleOperator != FILTER_COMBINE_AND) {
        builderError(error, "未知的规则组合方式");
        return 0;
    }
    for (ruleIx = 0; ruleIx < input->ruleCount; ++ruleIx) {
        const FilterRule *rule = &input->rules[ruleIx];
        FilterAddress addresses[FILTER_ADDRESS_MAX];
        FilterPortRange ports[FILTER_PORT_MAX];
        int addressCount = 0, portCount = 0, protocols[2], protocolCount = 0;
        int families[2], familyCount = 0, ix, jx;
        int hoistProtocol, hoistFamily, hoistPort, ruleBranchCount = 0;
        char ruleCore[2048] = "", ruleExpression[2048] = "";
        char addressesText[FILTER_ADDRESS_TEXT_MAX], portsText[FILTER_PORT_TEXT_MAX];
        strncpy(addressesText, rule->addresses, sizeof(addressesText) - 1);
        addressesText[sizeof(addressesText) - 1] = '\0';
        strncpy(portsText, rule->ports, sizeof(portsText) - 1);
        portsText[sizeof(portsText) - 1] = '\0';
        if (!parseAddresses(addressesText, addresses, &addressCount, error)) goto fail;
        if (!parsePorts(portsText, ports, &portCount, error)) goto fail;
        allAddressCount += addressCount;
        if (portCount == 0 && addressCount == 0) continue;
        if (rule->protocols) {
            if (rule->protocols & FILTER_PROTOCOL_UDP) protocols[protocolCount++] = FILTER_PROTOCOL_UDP;
            if (rule->protocols & FILTER_PROTOCOL_TCP) protocols[protocolCount++] = FILTER_PROTOCOL_TCP;
        } else if (portCount > 0) {
            protocols[protocolCount++] = FILTER_PROTOCOL_UDP;
            protocols[protocolCount++] = FILTER_PROTOCOL_TCP;
        } else {
            protocols[protocolCount++] = 0;
        }
        if (addressCount == 0) {
            families[familyCount++] = 0;
        } else {
            for (ix = 0; ix < addressCount; ++ix) {
                int family = addresses[ix].family;
                for (jx = 0; jx < familyCount; ++jx) if (families[jx] == family) break;
                if (jx == familyCount) families[familyCount++] = family;
            }
        }
        hoistProtocol = protocolCount == 1;
        hoistFamily = familyCount == 1 && addressCount > 0;
        hoistPort = protocolCount == 1 && portCount > 0;
        for (ix = 0; ix < protocolCount; ++ix) {
            for (jx = 0; jx < familyCount; ++jx) {
                char addressGroup[512] = "", portGroup[512] = "", branch[1024] = "";
                int family = families[jx];
                const char *protocolName = hoistProtocol ? "" : protocols[ix] == FILTER_PROTOCOL_TCP ? "tcp"
                    : protocols[ix] == FILTER_PROTOCOL_UDP ? "udp" : "";
                const char *familyName = hoistFamily ? "" : family == AF_INET ? "ip" : family == AF_INET6 ? "ipv6" : "";
                int hasAddress = family && !hoistFamily && appendAddressGroup(addressGroup, sizeof(addressGroup),
                    rule, addresses, addressCount, family);
                int hasPort = portCount && !hoistPort && appendPortGroup(portGroup, sizeof(portGroup),
                    rule, ports, portCount, protocols[ix]);
                if (!hasAddress && family && !hoistFamily && addressCount > 0) continue;
                if (!hasPort && portCount > 0 && !hoistPort) continue;
                if (!appendTerm(branch, sizeof(branch), protocolName)) goto longExpression;
                if (!appendTerm(branch, sizeof(branch), familyName)) goto longExpression;
                if (hasAddress && !appendTerm(branch, sizeof(branch), addressGroup)) goto longExpression;
                if (hasPort && !appendTerm(branch, sizeof(branch), portGroup)) goto longExpression;
                if (branch[0] && !appendBranch(ruleCore, sizeof(ruleCore), branch, &ruleBranchCount, "or")) goto longExpression;
            }
        }
        if (hoistProtocol) {
            const char *protocolName = protocols[0] == FILTER_PROTOCOL_TCP ? "tcp"
                : protocols[0] == FILTER_PROTOCOL_UDP ? "udp" : "";
            if (!appendTerm(ruleExpression, sizeof(ruleExpression), protocolName)) goto longExpression;
        }
        if (hoistFamily) {
            char addressGroup[512] = "";
            const char *familyName = families[0] == AF_INET ? "ip" : "ipv6";
            if (!appendTerm(ruleExpression, sizeof(ruleExpression), familyName)) goto longExpression;
            if (appendAddressGroup(addressGroup, sizeof(addressGroup), rule, addresses, addressCount, families[0])
                && !appendTerm(ruleExpression, sizeof(ruleExpression), addressGroup)) goto longExpression;
        }
        if (ruleBranchCount == 1) {
            if (!appendTerm(ruleExpression, sizeof(ruleExpression), ruleCore)) goto longExpression;
        } else if (ruleBranchCount > 1) {
            char grouped[2048];
            grouped[0] = '\0';
            if (!appendText(grouped, sizeof(grouped), "(%s)", ruleCore)) goto longExpression;
            if (!appendTerm(ruleExpression, sizeof(ruleExpression), grouped)) goto longExpression;
        }
        if (hoistPort) {
            char portGroup[512] = "";
            if (appendPortGroup(portGroup, sizeof(portGroup), rule, ports, portCount, protocols[0])
                && !appendTerm(ruleExpression, sizeof(ruleExpression), portGroup)) goto longExpression;
        }
        if (ruleExpression[0]) {
            if (input->ruleCount == 1) {
                if (!appendText(filter, filterSize, "%s", ruleExpression)) goto longExpression;
                ++branchCount;
            } else if (!appendBranch(filter, filterSize, ruleExpression, &branchCount,
                input->ruleOperator == FILTER_COMBINE_AND ? "and" : "or")) goto longExpression;
        }
        for (ix = 0; ix < addressCount; ++ix) {
            if (!addresses[ix].loopback) hasLoopbackAddress = 0;
        }
    }
    if (branchCount == 0) {
        builderError(error, "地址和端口都不填写时不生成规则；请至少填写一项");
        goto fail;
    }
    if (allAddressCount > 0 && hasLoopbackAddress) {
        char wrapped[FILTER_BUFSIZE];
        wrapped[0] = '\0';
        if (input->direction == FILTER_DIRECTION_INBOUND) {
            builderError(error, "回环只能使用 outbound，不能选择仅入站");
            goto fail;
        }
        if (!appendText(wrapped, sizeof(wrapped), "outbound and loopback and (%s)", filter)) goto longExpression;
        strncpy(filter, wrapped, (size_t)filterSize - 1);
        filter[filterSize - 1] = '\0';
    } else if (input->direction != FILTER_DIRECTION_BOTH) {
        char wrapped[FILTER_BUFSIZE];
        const char *direction = input->direction == FILTER_DIRECTION_INBOUND ? "inbound" : "outbound";
        wrapped[0] = '\0';
        if (!appendText(wrapped, sizeof(wrapped), "%s and (%s)", direction, filter)) goto longExpression;
        strncpy(filter, wrapped, (size_t)filterSize - 1);
        filter[filterSize - 1] = '\0';
    }
    return 1;

longExpression:
    builderError(error, "生成的过滤表达式超过 %d 字节，请减少地址、端口或规则", FILTER_EXPRESSION_MAX);
fail:
    filter[0] = '\0';
    return 0;
}
