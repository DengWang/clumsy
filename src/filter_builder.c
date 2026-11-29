#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "filter_builder.h"

#define FILTER_EXPRESSION_MAX 480

static void builderError(char *error, const char *fmt, ...) {
    va_list args;
    if (!error) return;
    va_start(args, fmt);
    vsnprintf(error, FILTER_BUILDER_ERROR_SIZE, fmt, args);
    va_end(args);
    error[FILTER_BUILDER_ERROR_SIZE - 1] = '\0';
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

int filterResolveAddressList(const char *text, FilterAddress addresses[FILTER_ADDRESS_MAX],
    int *addressCount, char error[]) {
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

/* Group by address family and by whether matching requires loopback. */
static int appendAddressGroup(char *group, int groupSize, const FilterRule *rule,
    const FilterAddress *addresses, int addressCount, int direction) {
    const int families[] = {FILTER_IPV4, FILTER_IPV6};
    int fx, loopback, ix, groups = 0;
    char terms[512];
    group[0] = '\0';
    for (fx = 0; fx < 2; ++fx) for (loopback = 0; loopback <= 1; ++loopback) {
        const char *family = fx == 0 ? "ip" : "ipv6";
        int count = 0;
        if (loopback && direction == FILTER_DIRECTION_INBOUND) continue;
        terms[0] = '\0';
        for (ix = 0; ix < addressCount; ++ix) {
            const FilterAddress *address = &addresses[ix];
            if (address->family != families[fx] || !!address->loopback != loopback) continue;
            if (count++ && !appendText(terms, sizeof(terms), " or ")) return -1;
            if (rule->addressRole == FILTER_ROLE_BOTH) {
                if (!appendText(terms, sizeof(terms), "(%s.DstAddr == %s or %s.SrcAddr == %s)",
                        family, address->host, family, address->host)) return -1;
            } else {
                const char *field = rule->addressRole == FILTER_ROLE_SOURCE ? "SrcAddr" : "DstAddr";
                if (!appendText(terms, sizeof(terms), "%s.%s == %s", family, field, address->host)) return -1;
            }
        }
        if (!count) continue;
        if (!appendText(group, groupSize, "%s(%s%s and (%s))",
                groups++ ? " or " : "", loopback ? "outbound and loopback and " : "",
                family, terms)) return -1;
    }
    return groups;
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

int buildFilterExpression(const FilterBuilderInput *input, char *filter, int filterSize, char error[]) {
    int ruleIx, branchCount = 0;
    char combined[FILTER_EXPRESSION_MAX] = "";
    if (!input || !filter || filterSize <= 0) return 0;
    filter[0] = '\0';
    if (filterSize > FILTER_EXPRESSION_MAX) filterSize = FILTER_EXPRESSION_MAX;
    if (input->ruleCount <= 0 || input->ruleCount > FILTER_RULE_MAX) {
        builderError(error, "规则数量需要在 1~%d 之间", FILTER_RULE_MAX);
        return 0;
    }
    if ((input->ruleOperator != FILTER_COMBINE_OR && input->ruleOperator != FILTER_COMBINE_AND)
        || input->direction < FILTER_DIRECTION_BOTH || input->direction > FILTER_DIRECTION_INBOUND) {
        builderError(error, "未知的规则组合方式或过滤方向");
        return 0;
    }
    for (ruleIx = 0; ruleIx < input->ruleCount; ++ruleIx) {
        const FilterRule *rule = &input->rules[ruleIx];
        FilterAddress addresses[FILTER_ADDRESS_MAX];
        FilterPortRange ports[FILTER_PORT_MAX];
        int addressCount, portCount, addressGroups, protocol, protocolMask, protocolCount = 0;
        char addressGroup[512] = "", protocolGroup[512] = "", ruleExpression[1024] = "";
        if (!parsePorts(rule->ports, ports, &portCount, error)) goto invalidRule;
        if (!filterResolveAddressList(rule->addresses, addresses, &addressCount, error)) goto invalidRule;
        if (portCount == 0 && addressCount == 0) {
            builderError(error, "第 %d 条规则没有地址或端口，请补充条件或删除该规则", ruleIx + 1);
            return 0;
        }
        if (addressCount) {
            addressGroups = appendAddressGroup(addressGroup, sizeof(addressGroup), rule, addresses,
                addressCount, input->direction);
            if (addressGroups < 0) goto tooLong;
            if (!addressGroups) {
                builderError(error, "第 %d 条规则只有回环地址，不能选择仅入站", ruleIx + 1);
                return 0;
            }
        }
        protocolMask = rule->protocols;
        if (!protocolMask && portCount) protocolMask = FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP;
        for (protocol = FILTER_PROTOCOL_UDP; protocol <= FILTER_PROTOCOL_TCP; protocol <<= 1) {
            char portGroup[512];
            const char *protocolName = protocol == FILTER_PROTOCOL_UDP ? "udp" : "tcp";
            if (!(protocolMask & protocol)) continue;
            if (portCount) {
                if (!appendPortGroup(portGroup, sizeof(portGroup), rule, ports, portCount, protocol)
                    || !appendText(protocolGroup, sizeof(protocolGroup), "%s(%s and (%s))",
                        protocolCount++ ? " or " : "", protocolName, portGroup)) goto tooLong;
            } else if (!appendText(protocolGroup, sizeof(protocolGroup), "%s%s",
                    protocolCount++ ? " or " : "", protocolName)) goto tooLong;
        }
        if (addressCount && !appendText(ruleExpression, sizeof(ruleExpression), "(%s)", addressGroup)) goto tooLong;
        if (protocolCount && !appendText(ruleExpression, sizeof(ruleExpression), "%s(%s)",
                addressCount ? " and " : "", protocolGroup)) goto tooLong;
        if (!appendBranch(combined, sizeof(combined), ruleExpression, &branchCount,
                input->ruleOperator == FILTER_COMBINE_AND ? "and" : "or")) goto tooLong;
    }
    if (input->direction == FILTER_DIRECTION_BOTH) {
        if (!appendText(filter, filterSize, "%s", combined)) goto tooLong;
    } else if (!appendText(filter, filterSize, "%s and (%s)",
            input->direction == FILTER_DIRECTION_INBOUND ? "inbound" : "outbound", combined)) goto tooLong;
    return 1;

invalidRule:
    if (error) {
        char reason[FILTER_BUILDER_ERROR_SIZE];
        snprintf(reason, sizeof(reason), "%s", error);
        builderError(error, "第 %d 条规则：%s", ruleIx + 1, reason);
    }
    return 0;

tooLong:
    filter[0] = '\0';
    builderError(error, "生成的过滤表达式过长（含方向条件），请减少地址、端口或规则");
    return 0;
}

int filterDraftAddRule(FilterBuilderInput *draft, int duplicateIndex) {
    FilterRule *newRule;
    int index;
    if (!draft || draft->ruleCount < 0 || draft->ruleCount >= FILTER_RULE_MAX
        || duplicateIndex < -1 || duplicateIndex >= draft->ruleCount) return -1;
    index = draft->ruleCount++;
    newRule = &draft->rules[index];
    if (duplicateIndex >= 0) {
        *newRule = draft->rules[duplicateIndex];
    } else {
        memset(newRule, 0, sizeof(*newRule));
        newRule->protocols = FILTER_PROTOCOL_UDP;
        newRule->addressRole = FILTER_ROLE_BOTH;
        newRule->portRole = FILTER_ROLE_BOTH;
    }
    return index;
}

int filterDraftAddTemplate(FilterBuilderInput *draft, int templateId) {
    int index;
    FilterRule *rule;
    if (!draft || templateId < FILTER_TEMPLATE_LOOPBACK || templateId > FILTER_TEMPLATE_PORTS
        || (templateId == FILTER_TEMPLATE_LOOPBACK && draft->direction == FILTER_DIRECTION_INBOUND))
        return -1;
    index = filterDraftAddRule(draft, -1);
    if (index < 0) return -1;
    rule = &draft->rules[index];
    if (templateId == FILTER_TEMPLATE_LOOPBACK) {
        strcpy(rule->addresses, "localhost");
        strcpy(rule->ports, "5056");
    } else if (templateId == FILTER_TEMPLATE_PORTS) {
        rule->protocols = FILTER_PROTOCOL_UDP | FILTER_PROTOCOL_TCP;
    }
    return index;
}

int filterDraftDeleteRule(FilterBuilderInput *draft, int index) {
    int count;
    if (!draft || index < 0 || index >= draft->ruleCount
        || draft->ruleCount > FILTER_RULE_MAX) return -1;
    count = --draft->ruleCount;
    if (index < count) {
        memmove(&draft->rules[index], &draft->rules[index + 1],
            (size_t)(count - index) * sizeof(draft->rules[0]));
    }
    memset(&draft->rules[count], 0, sizeof(draft->rules[0]));
    return index < count ? index : count - 1;
}
