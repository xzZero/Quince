// HTTP request parsing, validated percent-decoding and response serialisation (TD-02).
#include "wsm/http_message.hpp"

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    CHECK(!wsm::http::url_decode("%zz"));
    CHECK(!wsm::http::url_decode("abc%4"));
    CHECK(*wsm::http::url_decode("a%20b+c") == "a b c");
    CHECK(*wsm::http::url_decode("%C3%AB") == "\xC3\xAB");
    auto r = wsm::http::parse_http_request("GET /api/apps/icon?id=%zz HTTP/1.1\r\nHost: 127.0.0.1:17521\r\n\r\n");
    CHECK(r && r->path == "/api/apps/icon" && r->query == "id=%zz" && r->header("host") == "127.0.0.1:17521");
    CHECK(!wsm::http::query_param(r->query, "id"));                 // undecodable, no throw
    CHECK(r->header("authorization").empty());
    CHECK(!wsm::http::parse_http_request("GET /\r\n\r\n"));
    CHECK(!wsm::http::parse_http_request("GET / HTTP/2.0\r\n\r\n"));
    CHECK(!wsm::http::parse_http_request("GET / HTTP/1.1\r\nHost: x\r\n"));
    CHECK(!wsm::http::parse_http_request("POST / HTTP/1.1\r\nContent-Length: 5\r\n\r\nab"));
    CHECK(!wsm::http::parse_http_request("POST / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\na"));
    CHECK(!wsm::http::parse_http_request("POST / HTTP/1.1\r\nContent-Length: 1x\r\n\r\na"));
    CHECK(!wsm::http::parse_http_request("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"));
    auto p = wsm::http::parse_http_request("POST /api/x?a=1&id=b%20c HTTP/1.0\r\ncontent-LENGTH:  2\r\n\r\n{}");
    CHECK(p && p->method == "POST" && p->body == "{}" && p->header("content-length") == "2");
    CHECK(*wsm::http::query_param(p->query, "id") == "b c");
    CHECK(*wsm::http::query_param(p->query, "a") == "1");
    CHECK(!wsm::http::query_param(p->query, "missing"));
    const auto out = wsm::http::serialize_response({404, "{}", "application/json", {}});
    CHECK(out.rfind("HTTP/1.1 404 Not Found\r\n", 0) == 0);
    CHECK(out.find("Access-Control") == std::string::npos);
    CHECK(out.find("Content-Length: 2\r\n") != std::string::npos);
    CHECK(out.find("Cache-Control: no-store\r\n") != std::string::npos);
    CHECK(out.size() >= 6 && out.compare(out.size() - 6, 6, "\r\n\r\n{}") == 0);
    std::cout << "wsmac_http_message_tests passed\n";
    return 0;
}
