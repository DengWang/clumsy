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

int main(void) {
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
