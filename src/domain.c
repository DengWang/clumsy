#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "common.h"

#define DOMAIN_FILTER_MAX 480
#define DOMAIN_MAX_ADDRESSES 32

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

BOOL buildDomainFilter(const char *domain, char *filter, int filterSize,
    int *addressCount, char error[]) {
    struct addrinfo hints, *addresses = NULL, *current;
    WSADATA wsaData;
    char host[DOMAIN_MAX_ADDRESSES][NI_MAXHOST];
    int family[DOMAIN_MAX_ADDRESSES];
    int count = 0, allLoopback = 1, ix, result = 0;
    int rc;
    size_t pos;
    if (!filter || filterSize <= 0 || !domain) return 0;
    if (filterSize > DOMAIN_FILTER_MAX) filterSize = DOMAIN_FILTER_MAX;
    filter[0] = '\0';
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
        int status;
        if (count >= DOMAIN_MAX_ADDRESSES) {
            domainError(error, "解析结果超过 %d 个不同地址，请改用 IP 或缩小域名范围", DOMAIN_MAX_ADDRESSES);
            goto done;
        }
        if (current->ai_family != AF_INET && current->ai_family != AF_INET6) continue;
        status = getnameinfo(current->ai_addr, (socklen_t)current->ai_addrlen,
            host[count], NI_MAXHOST, NULL, 0, NI_NUMERICHOST);
        if (status != 0) {
            domainError(error, "转换解析地址失败：%s", gai_strerrorA(status));
            goto done;
        }
        for (ix = 0; ix < count; ++ix) {
            if (host[ix][0] && strcmp(host[ix], host[count]) == 0) break;
        }
        if (ix < count) continue;
        family[count] = current->ai_family;
        if (current->ai_family == AF_INET) {
            const struct sockaddr_in *addr = (const struct sockaddr_in*)current->ai_addr;
            if ((ntohl(addr->sin_addr.s_addr) >> 24) != 127) allLoopback = 0;
        } else {
            const struct sockaddr_in6 *addr = (const struct sockaddr_in6*)current->ai_addr;
            if (!IN6_IS_ADDR_LOOPBACK(&addr->sin6_addr)) allLoopback = 0;
        }
        ++count;
    }
    if (count == 0) {
        domainError(error, "域名 '%s' 没有可用的 IPv4/IPv6 地址", domain);
        goto done;
    }
    if (allLoopback && !appendText(filter, filterSize, "outbound and loopback and ")) {
        domainError(error, "生成的过滤表达式过长");
        goto done;
    }
    for (ix = 0; ix < count; ++ix) {
        const char *ipField = family[ix] == AF_INET ? "ip" : "ipv6";
        if (ix > 0 && !appendText(filter, filterSize, " or ")) {
            domainError(error, "生成的过滤表达式过长");
            goto done;
        }
        if (!appendText(filter, filterSize, "(%s.DstAddr == %s or %s.SrcAddr == %s)",
            ipField, host[ix], ipField, host[ix])) {
            domainError(error, "解析地址过多，生成的过滤表达式超过 %d 字节；请改用 IP 或缩小范围", DOMAIN_FILTER_MAX);
            goto done;
        }
    }
    if (addressCount) *addressCount = count;
    result = 1;

done:
    freeaddrinfo(addresses);
    WSACleanup();
    if (!result) filter[0] = '\0';
    return result;
}
