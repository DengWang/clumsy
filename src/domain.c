#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "common.h"
#include "filter_builder.h"

#define DOMAIN_FILTER_MAX 480

static void domainError(char *error, const char *fmt, ...) {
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

int resolveDomainAddresses(const char *domain, FilterAddress *output,
    int outputMax, int *outputCount, char error[]) {
    struct addrinfo hints, *addresses = NULL, *current;
    WSADATA wsaData;
    int count = 0, ix, result = 0, rc;
    size_t pos;
    if (!output || outputMax <= 0 || !outputCount || !domain) return 0;
    *outputCount = 0;
    if (!domain[0]) {
        domainError(error, "请输入域名，例如 example.com 或 localhost");
        return 0;
    }
    for (pos = 0; domain[pos]; ++pos) {
        unsigned char c = (unsigned char)domain[pos];
        if (c <= 32 || c >= 127 || c == '/' || c == '?' || c == '#') {
            domainError(error, "请输入纯域名，不要包含协议、路径、参数或空格");
            return 0;
        }
        if (pos >= 253) {
            domainError(error, "域名过长，最多 253 个字符");
            return 0;
        }
    }

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    rc = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (rc != 0) {
        domainError(error, "初始化 DNS 失败，错误码 %d", rc);
        return 0;
    }
    rc = getaddrinfo(domain, NULL, &hints, &addresses);
    if (rc != 0 || !addresses) {
        domainError(error, "无法解析域名 '%s'：%s", domain, gai_strerrorA(rc));
        WSACleanup();
        return 0;
    }

    for (current = addresses; current; current = current->ai_next) {
        FilterAddress candidate;
        int status;
        if (current->ai_family != AF_INET && current->ai_family != AF_INET6) continue;
        memset(&candidate, 0, sizeof(candidate));
        status = getnameinfo(current->ai_addr, (socklen_t)current->ai_addrlen,
            candidate.host, sizeof(candidate.host), NULL, 0, NI_NUMERICHOST);
        if (status != 0) {
            domainError(error, "转换解析地址失败：%s", gai_strerrorA(status));
            goto done;
        }
        for (ix = 0; ix < count; ++ix) {
            if (strcmp(output[ix].host, candidate.host) == 0) break;
        }
        if (ix < count) continue;
        if (count >= outputMax) {
            domainError(error, "解析结果超过 %d 个不同地址，请改用 IP 或缩小域名范围", outputMax);
            goto done;
        }
        candidate.family = current->ai_family;
        if (current->ai_family == AF_INET) {
            const struct sockaddr_in *addr = (const struct sockaddr_in*)current->ai_addr;
            candidate.loopback = (ntohl(addr->sin_addr.s_addr) >> 24) == 127;
        } else {
            const struct sockaddr_in6 *addr = (const struct sockaddr_in6*)current->ai_addr;
            candidate.loopback = IN6_IS_ADDR_LOOPBACK(&addr->sin6_addr) != 0;
        }
        output[count++] = candidate;
    }
    if (count == 0) {
        domainError(error, "域名 '%s' 没有可用的 IPv4/IPv6 地址", domain);
        goto done;
    }
    *outputCount = count;
    result = 1;

done:
    freeaddrinfo(addresses);
    WSACleanup();
    if (!result) *outputCount = 0;
    return result;
}

BOOL buildDomainFilter(const char *domain, char *filter, int filterSize,
    int *addressCount, char error[]) {
    FilterAddress addresses[FILTER_ADDRESS_MAX];
    int count = 0, ix, allLoopback = 1;
    if (!filter || filterSize <= 0) return 0;
    if (filterSize > DOMAIN_FILTER_MAX) filterSize = DOMAIN_FILTER_MAX;
    filter[0] = '\0';
    if (!resolveDomainAddresses(domain, addresses, FILTER_ADDRESS_MAX, &count, error)) return 0;
    for (ix = 0; ix < count; ++ix) {
        if (!addresses[ix].loopback) allLoopback = 0;
    }
    if (allLoopback && !appendText(filter, filterSize, "outbound and loopback and ")) {
        domainError(error, "生成的过滤表达式过长");
        return 0;
    }
    for (ix = 0; ix < count; ++ix) {
        const char *ipField = addresses[ix].family == AF_INET ? "ip" : "ipv6";
        if (ix > 0 && !appendText(filter, filterSize, " or ")) {
            domainError(error, "生成的过滤表达式过长");
            return 0;
        }
        if (!appendText(filter, filterSize, "(%s.DstAddr == %s or %s.SrcAddr == %s)",
            ipField, addresses[ix].host, ipField, addresses[ix].host)) {
            domainError(error, "解析地址过多，生成的过滤表达式超过 %d 字节；请改用 IP 或缩小范围", DOMAIN_FILTER_MAX);
            return 0;
        }
    }
    if (addressCount) *addressCount = count;
    return 1;
}
