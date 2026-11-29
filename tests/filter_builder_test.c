#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "filter_builder.h"

/* Deterministic resolver: no Windows libraries, DNS, or network traffic. */
int resolveDomainAddresses(const char *name, FilterAddress *out, int max, int *count, char error[]) {
    (void)max;
    assert(strlen(name) < sizeof(out->host));
    if (!strcmp(name, "invalid.example")) {
        strcpy(error, "test resolver failure");
        return 0;
    }
    if (!strcmp(name, "localhost")) name = "127.0.0.1";
    out->family = strchr(name, ':') ? FILTER_IPV6 : FILTER_IPV4;
    out->loopback = !strcmp(name, "127.0.0.1") || !strcmp(name, "::1");
    strcpy(out->host, name);
    *count = 1;
    return 1;
}

static void init(FilterBuilderInput *input) {
    memset(input, 0, sizeof(*input));
    input->ruleCount = 1;
    input->rules[0].protocols = FILTER_PROTOCOL_UDP;
}

static void testDraftEditing(void) {
    FilterBuilderInput draft = {0};
    char before[1024], after[1024], error[FILTER_BUILDER_ERROR_SIZE];
    int i;
    assert(filterDraftAddRule(&draft, -1) == 0);
    strcpy(draft.rules[0].ports, "5055");
    assert(filterDraftAddRule(&draft, -1) == 1 && !draft.rules[1].ports[0]);
    strcpy(draft.rules[1].ports, "5056");
    assert(filterDraftAddRule(&draft, 1) == 2 && !strcmp(draft.rules[2].ports, "5056"));
    assert(buildFilterExpression(&draft, before, sizeof(before), error));
    strcpy(draft.rules[1].ports, "6060");
    assert(!strcmp(draft.rules[0].ports, "5055") && !strcmp(draft.rules[2].ports, "5056"));
    assert(buildFilterExpression(&draft, after, sizeof(after), error));
    assert(!strstr(before, "6060") && strstr(after, "6060"));
    assert(filterDraftDeleteRule(&draft, 1) == 1);
    assert(draft.ruleCount == 2 && !strcmp(draft.rules[1].ports, "5056"));
    assert(filterDraftDeleteRule(&draft, 1) == 0 && filterDraftDeleteRule(&draft, 0) == -1);
    assert(draft.ruleCount == 0);
    assert(filterDraftAddRule(&draft, 0) == -1);
    for (i = 0; i < FILTER_RULE_MAX; ++i) assert(filterDraftAddRule(&draft, -1) == i);
    assert(filterDraftAddRule(&draft, -1) == -1 && draft.ruleCount == FILTER_RULE_MAX);
}

static void testTemplatesAndAddressLookup(void) {
    FilterBuilderInput draft = {0};
    FilterRule prior;
    FilterAddress addresses[FILTER_ADDRESS_MAX];
    char expression[1024], error[FILTER_BUILDER_ERROR_SIZE];
    int count;
    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_LOOPBACK) == 0);
    assert(buildFilterExpression(&draft, expression, sizeof(expression), error));
    assert(strstr(expression, "outbound and loopback") && strstr(expression, "5056"));
    assert(!strstr(expression, "tcp"));
    prior = draft.rules[0];
    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_PORTS) == 1);
    assert(!buildFilterExpression(&draft, expression, sizeof(expression), error) && !expression[0]);
    strcpy(draft.rules[1].ports, "5060");
    assert(buildFilterExpression(&draft, expression, sizeof(expression), error));
    assert(strstr(expression, "tcp.SrcPort == 5060") && strstr(expression, "udp.DstPort == 5060"));
    assert(strncmp(expression, "outbound", 8) != 0);
    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_SERVER) == 2);
    assert(!buildFilterExpression(&draft, expression, sizeof(expression), error) && !expression[0]);
    strcpy(draft.rules[2].addresses, "192.0.2.10");
    assert(buildFilterExpression(&draft, expression, sizeof(expression), error));
    assert(strstr(expression, "ip.SrcAddr == 192.0.2.10") && strstr(expression, "ip.DstAddr == 192.0.2.10"));
    assert(!memcmp(&prior, &draft.rules[0], sizeof(prior)));
    assert(filterDraftAddTemplate(&draft, 0) == -1 && draft.ruleCount == 3);
    draft.direction = FILTER_DIRECTION_INBOUND;
    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_LOOPBACK) == -1 && draft.ruleCount == 3);
    assert(draft.direction == FILTER_DIRECTION_INBOUND && draft.ruleOperator == FILTER_COMBINE_OR);
    draft.ruleCount = FILTER_RULE_MAX;
    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_PORTS) == -1 && draft.ruleCount == FILTER_RULE_MAX);
    assert(filterResolveAddressList("localhost, 127.0.0.1 ::1", addresses, &count, error) && count == 2);
    assert(!strcmp(addresses[0].host, "127.0.0.1") && !strcmp(addresses[1].host, "::1"));
    assert(filterResolveAddressList("", addresses, &count, error) && count == 0);
    assert(!filterResolveAddressList("localhost invalid.example", addresses, &count, error) && count == 0);
}

static void testFirstTemplateDoesNotBroadenScope(void) {
    FilterBuilderInput draft = {0};
    char expression[1024], error[FILTER_BUILDER_ERROR_SIZE];

    assert(!buildFilterExpression(&draft, expression, sizeof(expression), error) && !expression[0]);
    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_SERVER) == 0);
    assert(draft.ruleCount == 1 && !draft.rules[0].ports[0]);
    strcpy(draft.rules[0].addresses, "192.0.2.10");
    assert(buildFilterExpression(&draft, expression, sizeof(expression), error));
    assert(strstr(expression, "192.0.2.10") && !strstr(expression, "loopback") && !strstr(expression, "5056"));

    memset(&draft, 0, sizeof(draft));
    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_PORTS) == 0);
    assert(draft.ruleCount == 1 && !draft.rules[0].addresses[0]);
    strcpy(draft.rules[0].ports, "9001");
    assert(buildFilterExpression(&draft, expression, sizeof(expression), error));
    assert(strstr(expression, "udp.DstPort == 9001") && strstr(expression, "tcp.DstPort == 9001"));
    assert(!strstr(expression, "loopback") && !strstr(expression, "5056"));

    assert(filterDraftAddTemplate(&draft, FILTER_TEMPLATE_LOOPBACK) == 1);
    assert(buildFilterExpression(&draft, expression, sizeof(expression), error));
    assert(strstr(expression, "9001") && strstr(expression, "outbound and loopback") && strstr(expression, "5056"));
}

int main(void) {
    testFirstTemplateDoesNotBroadenScope();
    testDraftEditing();
    testTemplatesAndAddressLookup();
    FilterBuilderInput input;
    char result[1024], error[FILTER_BUILDER_ERROR_SIZE];
    int i, baselineLength;

    init(&input);
    strcpy(input.rules[0].addresses, "192.0.2.1,192.0.2.2");
    strcpy(input.rules[0].ports, "10,20");
    assert(buildFilterExpression(&input, result, sizeof(result), error));
    assert(!strcmp(result, "(((ip and (ip.DstAddr == 192.0.2.1 or ip.DstAddr == 192.0.2.2))) and ((udp and (udp.DstPort == 10 or udp.DstPort == 20))))"));

    init(&input);
    input.ruleCount = 2;
    input.rules[1] = input.rules[0];
    strcpy(input.rules[0].addresses, "127.0.0.1");
    strcpy(input.rules[0].ports, "10");
    strcpy(input.rules[1].ports, "20");
    assert(buildFilterExpression(&input, result, sizeof(result), error));
    assert(strstr(result, "(outbound and loopback and ip and (ip.DstAddr == 127.0.0.1))"));
    assert(strstr(result, " or (((udp and (udp.DstPort == 20))))"));
    assert(strncmp(result, "outbound", 8) != 0);

    init(&input);
    strcpy(input.rules[0].addresses, "127.0.0.1,2001:db8::1");
    strcpy(input.rules[0].ports, "10,11-15,14-20");
    input.rules[0].protocols |= FILTER_PROTOCOL_TCP;
    assert(buildFilterExpression(&input, result, sizeof(result), error));
    assert(strstr(result, "or (ipv6 and (ipv6.DstAddr == 2001:db8::1))"));
    assert(strstr(result, "udp.DstPort >= 10 and udp.DstPort <= 20"));
    assert(strstr(result, "tcp.DstPort >= 10 and tcp.DstPort <= 20"));

    input.direction = FILTER_DIRECTION_INBOUND;
    assert(buildFilterExpression(&input, result, sizeof(result), error));
    assert(!strncmp(result, "inbound and (", 13));
    assert(!strstr(result, "127.0.0.1"));
    strcpy(input.rules[0].addresses, "127.0.0.1");
    assert(!buildFilterExpression(&input, result, sizeof(result), error) && !result[0]);

    init(&input);
    strcpy(input.rules[0].ports, "10");
    assert(buildFilterExpression(&input, result, sizeof(result), error));
    baselineLength = (int)strlen(result);
    input.direction = FILTER_DIRECTION_OUTBOUND;
    assert(!buildFilterExpression(&input, result, baselineLength + 1, error) && !result[0]);
    assert(buildFilterExpression(&input, result, sizeof(result), error));
    assert(result[strlen(result) - 1] == ')');

    init(&input);
    input.rules[0].addressRole = FILTER_ROLE_BOTH;
    strcpy(input.rules[0].ports, "10");
    for (i = 1; i <= 16; ++i) {
        size_t used = strlen(input.rules[0].addresses);
        snprintf(input.rules[0].addresses + used, sizeof(input.rules[0].addresses) - used,
            "%s192.0.2.%d", i == 1 ? "" : ",", i);
    }
    assert(!buildFilterExpression(&input, result, sizeof(result), error) && !result[0]);

    init(&input);
    input.rules[0].portRole = FILTER_ROLE_BOTH;
    for (i = 1; i <= 16; ++i) {
        size_t used = strlen(input.rules[0].ports);
        snprintf(input.rules[0].ports + used, sizeof(input.rules[0].ports) - used,
            "%s%d-%d", i == 1 ? "" : ",", 10000 + i * 4, 10001 + i * 4);
    }
    assert(!buildFilterExpression(&input, result, sizeof(result), error) && !result[0]);

    init(&input);
    input.ruleCount = 2;
    input.ruleOperator = FILTER_COMBINE_AND;
    strcpy(input.rules[0].ports, "10");
    assert(!buildFilterExpression(&input, result, sizeof(result), error) && !result[0]);
    strcpy(input.rules[1].addresses, "invalid.example");
    assert(!buildFilterExpression(&input, result, sizeof(result), error) && !result[0]);

    puts("filter builder regression checks passed");
    return 0;
}
