// test_net_guard.cpp — HTTP 暴露面判定的回归用例
//
// 被测对象：server/net_guard.h（host_is_loopback / origin_allowed）。
// 这两个判定决定「谁可以驱动设备内存读写」，写错的后果是无 token 对外暴露；
// 所以每种绕过写法都要有断言钉住。
#include "../../server/net_guard.h"

#include <cstdio>
#include <string>

namespace {

int fails = 0;

void check(bool cond, const char* what) {
    if (cond) {
        std::printf("ok  : %s\n", what);
    } else {
        std::printf("FAIL: %s\n", what);
        ++fails;
    }
}

}  // namespace

int main() {
    using gg::host_is_loopback;
    using gg::origin_allowed;
    using gg::origin_policy_ok;
    const int kPort = 8788;   // 任意"本服务监听端口"，Origin 必须与之一致

    // ---- 监听地址 ----
    check(host_is_loopback(""), "empty host is loopback (caller defaults to 127.0.0.1)");
    check(host_is_loopback("127.0.0.1"), "127.0.0.1 loopback");
    check(host_is_loopback("127.1.2.3"), "any 127/8 is loopback");
    check(host_is_loopback("localhost"), "localhost loopback");
    check(host_is_loopback("::1"), "IPv6 ::1 loopback");
    check(host_is_loopback("[::1]"), "bracketed [::1] loopback");

    check(!host_is_loopback("0.0.0.0"), "0.0.0.0 is not loopback");
    check(!host_is_loopback("::"), ":: is not loopback");
    check(!host_is_loopback("[::]"), "bracketed [::] is not loopback");
    check(!host_is_loopback("192.168.1.10"), "LAN address is not loopback");
    check(!host_is_loopback("127.0.0.1.evil.com"), "hostname spoof is not loopback");
    check(!host_is_loopback("example.com"), "unresolvable name is treated as exposed");

    // ---- 浏览器 Origin：源 = scheme + host + port，端口必须一致 ----
    // 本服务的监听端口按 8788 算（main.cpp 传的是实际 http_port）。
    check(origin_allowed("", kPort), "absent Origin allowed (non-browser MCP client)");
    check(origin_allowed("http://127.0.0.1:8788", kPort), "same host+port allowed");
    check(origin_allowed("http://localhost:8788/", kPort), "same host+port with trailing slash allowed");
    check(origin_allowed("http://[::1]:8788", kPort), "bracketed IPv6 loopback with same port allowed");
    check(origin_allowed("HTTP://LOCALHOST:8788", kPort), "scheme/host are case-insensitive");

    check(!origin_allowed("http://127.0.0.1:9", kPort),
          "different port rejected (CSRF from another local service)");
    check(!origin_allowed("http://localhost:9", kPort), "different port on localhost rejected");
    check(!origin_allowed("http://127.0.0.1", kPort),
          "implicit port 80 rejected when server listens on 8788");
    check(!origin_allowed("https://localhost:443/", kPort), "implicit 443 rejected on 8788");
    check(!origin_allowed("http://127.0.0.1:8788.evil.com", kPort), "port suffix spoof rejected");
    check(!origin_allowed("http://evil.example", kPort), "foreign origin rejected");
    check(!origin_allowed("http://evil.example:8788", kPort), "foreign host with our port rejected");

    check(!origin_allowed("null", kPort), "Origin: null rejected (file:// / sandboxed iframe)");
    check(!origin_allowed("http://127.0.0.1.evil.com:8788", kPort), "suffix spoof rejected");
    check(!origin_allowed("http://localhost.evil.com:8788", kPort), "localhost suffix spoof rejected");
    check(!origin_allowed("https://127.0.0.1@evil.com", kPort), "userinfo trick rejected");
    check(!origin_allowed("http://127.0.0.1:8788x", kPort), "non-numeric port rejected");
    check(!origin_allowed("http://127.0.0.1:999999", kPort), "overlong port rejected");
    check(!origin_allowed("file:///tmp/x", kPort), "non-http(s) scheme rejected");

    // ---- 请求级策略：无 token 时带 Origin 一律拒绝（fail-closed） ----
    // 四项验收口径（token 已配置的路径 = 端口校验本身）
    check(!origin_policy_ok("http://127.0.0.1:9", kPort, true), "policy: other port -> 403");
    check(origin_policy_ok("http://127.0.0.1:8788", kPort, true), "policy: same origin -> pass");
    check(origin_policy_ok("", kPort, true), "policy: no Origin (native client) -> pass");
    check(!origin_policy_ok("http://evil.example", kPort, true), "policy: evil.example -> 403");

    // 无 token：Origin 是唯一防线，任何写法都 fail-closed
    check(origin_policy_ok("", kPort, false), "no token: native client (no Origin) still allowed");
    check(!origin_policy_ok("http://127.0.0.1:8788", kPort, false),
          "no token: even same origin rejected");
    check(!origin_policy_ok("http://[::1]:8788", kPort, false),
          "no token: IPv6 same origin rejected (no parsing-completeness reliance)");
    check(!origin_policy_ok("null", kPort, false), "no token: Origin null rejected");

    if (fails == 0) {
        std::printf("== ALL PASS ==\n");
        return 0;
    }
    std::printf("== %d FAILED ==\n", fails);
    return 1;
}
