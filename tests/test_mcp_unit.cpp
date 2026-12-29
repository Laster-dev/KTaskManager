#include "test_harness.hpp"

#include "json.hpp"
#include "mcp_server.hpp"

#include <Windows.h>
#include <algorithm>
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

void test_integer_boundaries_and_ids() {
    TaskManagerEngine engine;
    McpServer server(engine, 0);
    for (uint64_t n : {uint64_t{0}, uint64_t{42}, uint64_t{INT64_MAX},
                       (uint64_t{1} << 63), (uint64_t{1} << 63) + 1, UINT64_MAX}) {
        const auto digits = std::to_string(n);
        const auto obj = parse_json(R"({"affinity_mask":)" + digits + "}");
        uint64_t value = 0;
        KTM_EXPECT_TRUE(obj && obj->try_get_u64("affinity_mask", value));
        KTM_EXPECT_EQ(value, n);
        KTM_EXPECT_EQ(dump_json(JsonValue(value)), digits);
        const auto reply = server.handle_line(R"({"jsonrpc":"2.0","method":"ping","id":)" + digits + "}");
        auto parsed = reply ? parse_json(*reply) : std::nullopt;
        KTM_EXPECT_TRUE(parsed && parsed->try_get_u64("id", value));
        KTM_EXPECT_EQ(value, n);
    }
    KTM_EXPECT_FALSE(parse_json("18446744073709551616"));
    KTM_EXPECT_FALSE(parse_json("-9223372036854775809"));
    const auto rounded = parse_json(R"({"mask":9223372036854775809.0})");
    uint64_t mask = 0;
    KTM_EXPECT_TRUE(rounded && !rounded->try_get_u64("mask", mask));
    constexpr double precise = 1.2345678901234567;
    const auto number = parse_json(dump_json(JsonValue(precise)));
    KTM_EXPECT_TRUE(number && number->double_val == precise);
}

void test_connection_filter_and_startup_limit() {
    TaskManagerEngine engine;
    McpServer server(engine, 0);
    auto call = [&](const std::string& tool, const std::string& args, bool error) {
        const auto line = server.handle_line(
            R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
            tool + R"(","arguments":)" + args + "}}");
        const auto parsed = line ? parse_json(*line) : std::nullopt;
        const auto* result = parsed ? parsed->find("result") : nullptr;
        KTM_EXPECT_TRUE(result && result->get_bool("isError", !error) == error);
        const auto* items = result ? result->find("content") : nullptr;
        if (!error && items && !items->arr_val.empty()) {
            auto payload = parse_json(items->arr_val.front().get_string("text"));
            KTM_EXPECT_TRUE(payload.has_value());
            if (payload) return *payload;
        }
        return JsonValue{};
    };
    for (const auto* pid : {"null", "false", R"("42")", "-1", "1.5", "4294967296"}) {
        call("list_connections", std::string(R"({"pid":)") + pid + "}", true);
    }
    for (const auto* limit : {"0", "-1", "1.5", "true", R"("2")"}) {
        const std::string args = std::string(R"({"limit":)") + limit + "}";
        call("list_processes", args, true);
        call("list_services", args, true);
        call("list_connections", args, true);
        call("list_app_history", args, true);
        call("list_wsl_processes", args, true);
    }
    KTM_EXPECT_FALSE(engine.latest_snapshot());
    for (auto args : {"{}", R"({"pid":0})", R"({"pid":4294967295})"}) {
        auto payload = call("list_connections", args, false);
        KTM_EXPECT_TRUE(payload.find("connections"));
    }
    auto full = call("list_startup_apps", "{}", false);
    auto limited = call("list_startup_apps", R"({"limit":1})", false);
    KTM_EXPECT_EQ(limited.get_int("count", -1), std::min<int64_t>(1, full.get_int("count", -1)));
    const auto* items = limited.find("startup_apps");
    KTM_EXPECT_TRUE(items && items->arr_val.size() <= 1);
    call("list_startup_apps", R"({"limit":0})", true);
}

} // namespace

int main() {
    ktm::test::run_test("integer_boundaries_and_ids", test_integer_boundaries_and_ids);
    ktm::test::run_test("connection_filter_and_startup_limit", test_connection_filter_and_startup_limit);
    ktm::test::run_test("json_roundtrip_and_escapes", test_json_roundtrip_and_escapes);
    ktm::test::run_test("json_invalid_inputs", test_json_invalid_inputs);
    ktm::test::run_test("mcp_lifecycle_and_errors", test_mcp_lifecycle_and_errors);
    ktm::test::run_test("mcp_tools_list_and_live_calls", test_mcp_tools_list_and_live_calls);
    return ktm::test::summarize_tests();
}
