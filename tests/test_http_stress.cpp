/**
 * @file test_http_stress.cpp
 * @brief HTTP 服务器单元测试。
 *
 * 测试 HttpRequest / HttpResponse 的核心逻辑：
 *   - HTTP 请求解析（状态行、头部、请求体、超大体拒绝）
 *   - HTTP 响应构建（状态码、头部、JSON、WebSocket 握手）
 *   - URI 路径与查询解析
 *
 * 集成测试请通过 demo 模式手动验证：
 *   fleetops --demo --port 8080
 *   curl http://localhost:8080/api/status
 */

#include <gtest/gtest.h>

#include <string>
#include <cstring>

#include "net/HttpContext.h"

namespace net = fleetops::net;

// ═════════════════════════════════════════════════════════════════
//  HttpRequest parsing tests
// ═════════════════════════════════════════════════════════════════

TEST(HttpParserTest, ParsesGetRequest)
{
    net::HttpRequest req;
    std::string raw = "GET /api/status HTTP/1.1\r\n"
                      "Host: localhost\r\n"
                      "Connection: keep-alive\r\n\r\n";

    EXPECT_TRUE(req.feed(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
    EXPECT_EQ(req.state(), net::HttpRequest::State::DONE);
    EXPECT_EQ(req.methodString(), "GET");
    EXPECT_EQ(req.uri(), "/api/status");
}

TEST(HttpParserTest, ParsesPostWithBody)
{
    net::HttpRequest req;
    std::string body = R"({"cmd":"forward"})";
    std::string raw = "POST /api/cmd HTTP/1.1\r\n"
                      "Host: localhost\r\n"
                      "Content-Length: " + std::to_string(body.size()) + "\r\n"
                      "Content-Type: application/json\r\n\r\n" + body;

    EXPECT_TRUE(req.feed(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
    EXPECT_EQ(req.state(), net::HttpRequest::State::DONE);
    EXPECT_EQ(req.methodString(), "POST");
    EXPECT_EQ(req.uri(), "/api/cmd");
    EXPECT_EQ(req.body(), body);
}

TEST(HttpParserTest, ParsesHeaders)
{
    net::HttpRequest req;
    std::string raw = "GET /test HTTP/1.1\r\n"
                      "Host: localhost\r\n"
                      "User-Agent: Test\r\n"
                      "Accept: */*\r\n\r\n";

    EXPECT_TRUE(req.feed(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
    EXPECT_EQ(req.state(), net::HttpRequest::State::DONE);
    EXPECT_EQ(req.header("Host"), "localhost");
    EXPECT_EQ(req.header("User-Agent"), "Test");
}

TEST(HttpParserTest, HandlesContentLength)
{
    net::HttpRequest req;
    std::string body(100, 'A');
    std::string raw = "POST /api/data HTTP/1.1\r\n"
                      "Content-Length: 100\r\n\r\n" + body;

    EXPECT_TRUE(req.feed(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
    EXPECT_EQ(req.state(), net::HttpRequest::State::DONE);
    EXPECT_EQ(req.body().size(), size_t(100));
}

TEST(HttpParserTest, RejectsOversizedBody)
{
    net::HttpRequest req;
    std::string raw = "POST /api/data HTTP/1.1\r\n"
                      "Content-Length: 9999999\r\n\r\n";

    EXPECT_FALSE(req.feed(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
    EXPECT_EQ(req.state(), net::HttpRequest::State::ERROR);
}

TEST(HttpParserTest, ParsesChunkedData)
{
    net::HttpRequest req;
    std::string body = "hello world";
    std::string hdr = "POST /api/echo HTTP/1.1\r\n"
                      "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";

    // Feed header first, then body separately (simulating TCP fragmentation)
    EXPECT_FALSE(req.feed(reinterpret_cast<const uint8_t*>(hdr.data()), hdr.size()));
    EXPECT_NE(req.state(), net::HttpRequest::State::DONE);

    EXPECT_TRUE(req.feed(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
    EXPECT_EQ(req.state(), net::HttpRequest::State::DONE);
    EXPECT_EQ(req.body(), body);
}

// ═════════════════════════════════════════════════════════════════
//  URI parsing tests
// ═════════════════════════════════════════════════════════════════

TEST(URITest, ParsesPathAndQuery)
{
    net::HttpRequest req;
    std::string raw = "GET /api/status?format=json HTTP/1.1\r\n\r\n";
    req.feed(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
    EXPECT_EQ(req.path(), "/api/status");
    EXPECT_EQ(req.query(), "format=json");
}

TEST(URITest, NoQuery)
{
    net::HttpRequest req;
    std::string raw = "GET /index.html HTTP/1.1\r\n\r\n";
    req.feed(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
    EXPECT_EQ(req.path(), "/index.html");
    EXPECT_EQ(req.query(), "");
}

// ═════════════════════════════════════════════════════════════════
//  HttpResponse building tests
// ═════════════════════════════════════════════════════════════════

TEST(HttpResponseTest, Builds200Response)
{
    auto resp = net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setBody("ok", "text/plain");
    std::string output = resp.build();
    EXPECT_NE(output.find("200 OK"), std::string::npos);
    EXPECT_NE(output.find("ok"), std::string::npos);
}

TEST(HttpResponseTest, Builds404Response)
{
    auto resp = net::HttpResponse()
        .setStatus(net::HttpResponse::Status::NOT_FOUND)
        .setBody("not found", "text/plain");
    std::string output = resp.build();
    EXPECT_NE(output.find("404 Not Found"), std::string::npos);
}

TEST(HttpResponseTest, BuildsJsonResponse)
{
    auto resp = net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setBody(R"({"status":"ok"})", "application/json");
    std::string output = resp.build();
    EXPECT_NE(output.find("application/json"), std::string::npos);
}

TEST(HttpResponseTest, SetsCustomHeaders)
{
    auto resp = net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setHeader("X-Custom", "test-value")
        .setBody("ok", "text/plain");
    std::string output = resp.build();
    EXPECT_NE(output.find("X-Custom"), std::string::npos);
    EXPECT_NE(output.find("test-value"), std::string::npos);
}

// ═════════════════════════════════════════════════════════════════
//  WebSocket upgrade handshake test
// ═════════════════════════════════════════════════════════════════

TEST(WebSocketTest, BuildsUpgradeResponse)
{
    std::string key = "dGhlIHNhbXBsZSBub25jZQ==";
    auto resp = net::HttpResponse();
    std::string upgrade = resp.buildWebSocketUpgrade(key);
    EXPECT_NE(upgrade.find("101"), std::string::npos);
    EXPECT_NE(upgrade.find("Sec-WebSocket-Accept"), std::string::npos);
}

// ═════════════════════════════════════════════════════════════════
//  Main
// ═════════════════════════════════════════════════════════════════

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
