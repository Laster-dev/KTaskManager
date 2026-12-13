#include "test_harness.hpp"

#include "json.hpp"
#include "mcp_server.hpp"

#include <Windows.h>
#include <string>

using namespace ktm;
using namespace ktm::mcp;

namespace {

void test_json_roundtrip_and_escapes() {
    const std::string input = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"test","args":{"text":"hello\n\"world\"\u0041","num":42,"flt":3.5,"ok":true,"nil":null,"arr":[1,2]}}})";
    std::string err;
    auto parsed = parse_json(input, &err);
    KTM_EXPECT_TRUE(parsed.has_value());
    if (!parsed) return;

    KTM_EXPECT_TRUE(parsed->is_object());
    KTM_EXPECT_EQ(parsed->get_string("jsonrpc"), "2.0");
    KTM_EXPECT_EQ(parsed->get_int("id"), 1);
    KTM_EXPECT_EQ(parsed->get_string("method"), "tools/call");

    const auto* params = parsed->find("params");
    KTM_EXPECT_TRUE(params != nullptr && params->is_object());
    const auto* args = params->find("args");
    KTM_EXPECT_TRUE(args != nullptr && args->is_object());
    KTM_EXPECT_EQ(args->get_string("text"), "hello\n\"world\"A");
    KTM_EXPECT_EQ(args->get_int("num"), 42);
    KTM_EXPECT_TRUE(args->get_bool("ok"));
    KTM_EXPECT_TRUE(args->find("nil") != nullptr && args->find("nil")->is_null());

    const std::string dumped = dump_json(*parsed);
    auto reparsed = parse_json(dumped, &err);
    KTM_EXPECT_TRUE(reparsed.has_value());
    if (!reparsed) return;
    KTM_EXPECT_EQ(reparsed->find("params")->find("args")->get_string("text"), "hello\n\"world\"A");
}

void test_json_invalid_inputs() {
    std::string err;
    KTM_EXPECT_FALSE(parse_json("", &err).has_value());
    KTM_EXPECT_FALSE(parse_json("{bad}", &err).has_value());
    KTM_EXPECT_FALSE(parse_json("[1, 2", &err).has_value());
    KTM_EXPECT_FALSE(parse_json("{\"a\":1} trailing", &err).has_value());
}

void test_mcp_lifecycle_and_errors() {
    TaskManagerEngine engine;
    McpServer server(engine, /*initial_delta_wait_ms=*/0);
    KTM_EXPECT_FALSE(server.is_initialized());

    // 1. initialize
    auto init_resp = server.handle_line(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"test","version":"1.0"}}})");
    KTM_EXPECT_TRUE(init_resp.has_value());
    auto init_json = parse_json(*init_resp);
    KTM_EXPECT_TRUE(init_json.has_value());
    KTM_EXPECT_EQ(init_json->get_int("id"), 1);
    const auto* res = init_json->find("result");
    KTM_EXPECT_TRUE(res != nullptr);
    KTM_EXPECT_EQ(res->get_string("protocolVersion"), "2025-03-26");
    KTM_EXPECT_EQ(res->find("serverInfo")->get_string("name"), "ktaskmanager-mcp");

    // 2. notifications/initialized -> no response
    auto notif_resp = server.handle_line(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    KTM_EXPECT_FALSE(notif_resp.has_value());
    KTM_EXPECT_TRUE(server.is_initialized());

    // 3. ping
    auto ping_resp = server.handle_line(R"({"jsonrpc":"2.0","id":"p1","method":"ping"})");
    KTM_EXPECT_TRUE(ping_resp.has_value());
    auto ping_json = parse_json(*ping_resp);
    KTM_EXPECT_TRUE(ping_json.has_value());
    KTM_EXPECT_EQ(ping_json->get_string("id"), "p1");
    KTM_EXPECT_TRUE(ping_json->find("result") != nullptr);

    // 4. unknown method -> -32601
    auto unk_resp = server.handle_line(R"({"jsonrpc":"2.0","id":2,"method":"unknown/method"})");
    KTM_EXPECT_TRUE(unk_resp.has_value());
    auto unk_json = parse_json(*unk_resp);
    KTM_EXPECT_TRUE(unk_json.has_value());
    KTM_EXPECT_EQ(unk_json->find("error")->get_int("code"), -32601);

    // 5. malformed JSON -> -32700
    auto bad_resp = server.handle_line("{not valid json");
    KTM_EXPECT_TRUE(bad_resp.has_value());
    auto bad_json = parse_json(*bad_resp);
    KTM_EXPECT_TRUE(bad_json.has_value());
    KTM_EXPECT_EQ(bad_json->find("error")->get_int("code"), -32700);
}

void test_mcp_tools_list_and_live_calls() {
    TaskManagerEngine engine;
    McpServer server(engine, /*initial_delta_wait_ms=*/0);

    // tools/list
    auto list_resp = server.handle_line(R"({"jsonrpc":"2.0","id":10,"method":"tools/list"})");
    KTM_EXPECT_TRUE(list_resp.has_value());
    auto list_json = parse_json(*list_resp);
    KTM_EXPECT_TRUE(list_json.has_value());
    const auto* tools = list_json->find("result")->find("tools");
    KTM_EXPECT_TRUE(tools != nullptr && tools->is_array());
    KTM_EXPECT_GE(tools->arr_val.size(), static_cast<std::size_t>(10));

    // tools/call: get_system_summary
    auto sum_resp = server.handle_line(
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"get_system_summary","arguments":{}}})");
    KTM_EXPECT_TRUE(sum_resp.has_value());
    auto sum_json = parse_json(*sum_resp);
    KTM_EXPECT_TRUE(sum_json.has_value());
    const auto* sum_res = sum_json->find("result");
    KTM_EXPECT_FALSE(sum_res->get_bool("isError", true));
    const std::string sum_text = sum_res->find("content")->arr_val[0].get_string("text");
    auto sum_payload = parse_json(sum_text);
    KTM_EXPECT_TRUE(sum_payload.has_value());
    KTM_EXPECT_GE(sum_payload->find("counts")->get_int("processes"), 1);

    // tools/call: get_process_details for current process
    const uint32_t self_pid = ::GetCurrentProcessId();
    const std::string req = std::string(R"({"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"get_process_details","arguments":{"pid":)")
        + std::to_string(self_pid) + "}}}";
    auto det_resp = server.handle_line(req);
    KTM_EXPECT_TRUE(det_resp.has_value());
    auto det_json = parse_json(*det_resp);
    KTM_EXPECT_TRUE(det_json.has_value());
    KTM_EXPECT_FALSE(det_json->find("result")->get_bool("isError", true));

    // tools/call: unknown tool -> isError = true
    auto err_resp = server.handle_line(
        R"({"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"no_such_tool","arguments":{}}})");
    KTM_EXPECT_TRUE(err_resp.has_value());
    auto err_json = parse_json(*err_resp);
    KTM_EXPECT_TRUE(err_json.has_value());
    KTM_EXPECT_TRUE(err_json->find("result")->get_bool("isError", false));
}

} // namespace

int main() {
    ktm::test::run_test("json_roundtrip_and_escapes", test_json_roundtrip_and_escapes);
    ktm::test::run_test("json_invalid_inputs", test_json_invalid_inputs);
    ktm::test::run_test("mcp_lifecycle_and_errors", test_mcp_lifecycle_and_errors);
    ktm::test::run_test("mcp_tools_list_and_live_calls", test_mcp_tools_list_and_live_calls);
    return ktm::test::summarize_tests();
}
