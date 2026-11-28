#pragma once

#define FILTER_BUILDER_ERROR_SIZE 512
#define FILTER_IPV4 4
#define FILTER_IPV6 6

#define FILTER_RULE_MAX 8
#define FILTER_ADDRESS_MAX 32
#define FILTER_PORT_MAX 16
#define FILTER_HOST_MAX 64
#define FILTER_ADDRESS_TEXT_MAX 512
#define FILTER_PORT_TEXT_MAX 256

#define FILTER_PROTOCOL_UDP 1
#define FILTER_PROTOCOL_TCP 2

#define FILTER_ROLE_DESTINATION 0
#define FILTER_ROLE_SOURCE 1
#define FILTER_ROLE_BOTH 2

#define FILTER_DIRECTION_BOTH 0
#define FILTER_DIRECTION_OUTBOUND 1
#define FILTER_DIRECTION_INBOUND 2

#define FILTER_COMBINE_OR 0
#define FILTER_COMBINE_AND 1

typedef struct {
    int family;
    int loopback;
    char host[FILTER_HOST_MAX];
} FilterAddress;

typedef struct {
    int protocols;
    int addressRole;
    int portRole;
    char addresses[FILTER_ADDRESS_TEXT_MAX];
    char ports[FILTER_PORT_TEXT_MAX];
} FilterRule;

typedef struct {
    FilterRule rules[FILTER_RULE_MAX];
    int ruleCount;
    int direction;
    int ruleOperator;
} FilterBuilderInput;

typedef struct {
    int from;
    int to;
} FilterPortRange;

int resolveDomainAddresses(const char *domain, FilterAddress *output,
    int outputMax, int *outputCount, char error[]);
int buildFilterExpression(const FilterBuilderInput *input, char *filter,
    int filterSize, char error[]);
