#include <chrono>
#include <cstdio>
#include <csignal>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

#include <cpr/cpr.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "ZeroBounce/ZeroBounce.h"
#include "ZeroBounce/ZeroBounceWarmup.h"
#ifndef _WIN32
#include "../src/HttpError.h"
#endif
#include "ZeroBounce/utils.h"

#ifndef _WIN32
#include <sys/resource.h>
#endif

using json = nlohmann::json;

namespace {

struct RecordedRequest {
    std::string method;
    std::string host;
    std::string path;
    std::string apiKey;
    /// The Authorization header, for the Inbox Placement Tester's Bearer key.
    std::string authorization;
    std::map<std::string, std::string> fields;
    /// The full request URL, for assertions on path encoding and query order.
    std::string url;
    /// The raw request body, for assertions on JSON shape.
    std::string body;
};

std::string urlDecode(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(value[i + 1]);
            int lo = hex(value[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(value[i] == '+' ? ' ' : value[i]);
    }
    return out;
}

void parseQuery(const std::string& query, std::map<std::string, std::string>& fields) {
    size_t start = 0;
    while (start < query.size()) {
        size_t amp = query.find('&', start);
        if (amp == std::string::npos) {
            amp = query.size();
        }
        std::string pair = query.substr(start, amp - start);
        size_t eq = pair.find('=');
        if (eq == std::string::npos) {
            fields[urlDecode(pair)] = "";
        } else {
            fields[urlDecode(pair.substr(0, eq))] = urlDecode(pair.substr(eq + 1));
        }
        start = amp + 1;
    }
}

struct ParsedUrl {
    std::string host;
    std::string path;
    std::map<std::string, std::string> query;
};

ParsedUrl parseUrl(const std::string& url) {
    ParsedUrl parsed;
    size_t hostStart = 0;
    auto scheme = url.find("://");
    if (scheme != std::string::npos) {
        hostStart = scheme + 3;
    }
    auto pathStart = url.find('/', hostStart);
    auto queryStart = url.find('?', hostStart);
    if (pathStart == std::string::npos) {
        parsed.host = url.substr(hostStart);
        parsed.path = "/";
    } else {
        parsed.host = url.substr(hostStart, pathStart - hostStart);
        if (queryStart == std::string::npos) {
            parsed.path = url.substr(pathStart);
        } else {
            parsed.path = url.substr(pathStart, queryStart - pathStart);
        }
    }
    if (queryStart != std::string::npos) {
        parseQuery(url.substr(queryStart + 1), parsed.query);
    }
    return parsed;
}

void flattenJson(const json& body, std::map<std::string, std::string>& fields) {
    if (!body.is_object()) {
        return;
    }
    for (auto it = body.begin(); it != body.end(); ++it) {
        if (it.value().is_string()) {
            fields[it.key()] = it.value().get<std::string>();
        } else if (it.value().is_boolean()) {
            fields[it.key()] = it.value().get<bool>() ? "true" : "false";
        } else if (it.value().is_number_integer()) {
            fields[it.key()] = std::to_string(it.value().get<int>());
        } else if (it.value().is_null()) {
            fields[it.key()] = "null";
        } else {
            fields[it.key()] = it.value().dump();
        }
    }
}

std::string htmlAccessDeniedPage() {
    std::string page =
        "<!DOCTYPE html><html lang=\"en-US\"><head><title>Access denied | zerobounce.net | Zero Bounce</title></head><body>";
    page.reserve(page.size() + 20000 * 16);
    for (int i = 0; i < 20000; ++i) {
        page += "<p>blocked</p>";
    }
    page += "</body></html>";
    return page;
}

const std::string& accessDeniedPage() {
    static const std::string page = htmlAccessDeniedPage();
    return page;
}

std::string jsonEscape(const std::string& value) {
    return json(value).dump();
}

class FakeApi : public BaseRequestHandler {
public:
    std::vector<RecordedRequest> take() {
        std::lock_guard<std::mutex> lock(mu_);
        return records_;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mu_);
        records_.clear();
    }

    size_t size() {
        std::lock_guard<std::mutex> lock(mu_);
        return records_.size();
    }

protected:
    cpr::Response doGet(const cpr::Url& url) override { return respond("GET", url.str(), {}, "", {}); }

    cpr::Response doGet(const cpr::Url& url, const cpr::Header& header) override {
        return respond("GET", url.str(), {}, "", header);
    }

    cpr::Response doGetWithParameters(const cpr::Url& url, const cpr::Parameters& parameters) override {
        cpr::CurlHolder holder;
        std::string query = parameters.GetContent(holder);
        return respond("GET", url.str(), {}, query, {});
    }

    cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) override {
        return respond("POST", url.str(), {}, body.str(), header);
    }

    cpr::Response doPut(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) override {
        return respond("PUT", url.str(), {}, std::string(body), header);
    }

    cpr::Response doDelete(const cpr::Url& url, const cpr::Header& header) override {
        return respond("DELETE", url.str(), {}, "", header);
    }

    cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Multipart& multipart) override {
        std::map<std::string, std::string> fields;
        for (const auto& part : multipart.parts) {
            fields[part.name] = part.is_file ? "<file>" : part.value;
        }
        return respond("POST", url.str(), fields, "", header);
    }

private:
    cpr::Response respond(
        const std::string& method,
        const std::string& url,
        std::map<std::string, std::string> fields,
        const std::string& extra,
        const cpr::Header& header
    ) {
        ParsedUrl parsed = parseUrl(url);
        fields.insert(parsed.query.begin(), parsed.query.end());
        if (!extra.empty()) {
            if (!extra.empty() && extra.front() == '{') {
                try {
                    flattenJson(json::parse(extra), fields);
                } catch (...) {
                    fields["__raw"] = extra;
                }
            } else if (extra.find('=') != std::string::npos && extra.front() != '<') {
                parseQuery(extra, fields);
            }
            fields["__raw"] = extra;
        }

        RecordedRequest recorded;
        recorded.method = method;
        recorded.host = parsed.host;
        recorded.path = parsed.path;
        recorded.fields = fields;
        recorded.url = url;
        recorded.body = extra;
        auto authIt = header.find("Authorization");
        recorded.authorization = authIt == header.end() ? "" : authIt->second;
        auto keyIt = fields.find("api_key");
        recorded.apiKey = keyIt == fields.end() ? "" : keyIt->second;
        // The Inbox Placement Tester authenticates with a Bearer header rather
        // than an api_key parameter, so the key can arrive either way.
        if (recorded.apiKey.empty() && recorded.authorization.rfind("Bearer ", 0) == 0) {
            recorded.apiKey = recorded.authorization.substr(7);
        }

        {
            std::lock_guard<std::mutex> lock(mu_);
            records_.push_back(recorded);
        }

        std::mt19937 rng{std::random_device{}()};
        std::uniform_int_distribution<int> delay(0, 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(delay(rng)));

        return answer(recorded);
    }

    static cpr::Response answer(const RecordedRequest& request) {
        const std::string& key = request.apiKey;
        if (key.rfind("transport-throw-", 0) == 0) {
            // A failure inside the transport, before any response exists.
            throw std::runtime_error("connection reset by peer");
        }
        cpr::Response response;
        if (key.rfind("html-403-", 0) == 0 || key.rfind("html-200-", 0) == 0) {
            response.status_code = key.rfind("html-403-", 0) == 0 ? 403 : 200;
            response.text = accessDeniedPage();
            response.header["Content-Type"] = "text/html; charset=UTF-8";
            return response;
        }
        if (key.rfind("success-false-", 0) == 0) {
            // LIVE: an unknown file id comes back as an HTTP 200 whose body
            // says the call failed.
            response.status_code = 200;
            response.text = R"({"success":false,"message":"File cannot be found."})";
            response.header["Content-Type"] = "application/json";
            return response;
        }
        if (key.rfind("return-url-400-", 0) == 0) {
            // LIVE: the body the API answers a /validateS3file without a
            // return_url with, verbatim.
            response.status_code = 400;
            response.text = R"({"error_message":"Provided return URL is not permitted: None"})";
            response.header["Content-Type"] = "application/json";
            return response;
        }
        if (key.rfind("empty-", 0) == 0) {
            response.status_code = 200;
            response.text = "";
            response.header["Content-Type"] = "application/json";
            return response;
        }
        if (key.rfind("malformed-", 0) == 0) {
            response.status_code = 200;
            response.text = "<<<not-json>>>" + std::string(5000, 'x');
            response.header["Content-Type"] = "application/json";
            return response;
        }
        if (key.rfind("cf-json-", 0) == 0) {
            response.status_code = 403;
            response.text =
                R"({"type":"https://developers.cloudflare.com/support/troubleshooting/http-status-codes/cloudflare-1xxx-errors/error-1020/","title":"Error 1020: Access denied","status":403,"detail":"The request was blocked by a Cloudflare firewall rule configured by the site owner.","error_code":1020,"cloudflare_error":true,"what_you_should_do":"Do not retry. This block is intentional."})";
            response.header["Content-Type"] = "application/json";
            return response;
        }
        if (key.rfind("double-error-", 0) == 0) {
            response.status_code = 400;
            response.text = "Error: Error: api_key is invalid";
            response.header["Content-Type"] = "text/plain";
            return response;
        }
        if (request.path.find("validatebatch") != std::string::npos && key.rfind("batch-account-", 0) == 0) {
            response.status_code = 200;
            response.text =
                R"({"email_batch":[],"errors":[{"email_address":"all","error":"Invalid API Key or your account ran out of credits"}]})";
            response.header["Content-Type"] = "application/json";
            return response;
        }
        if (request.path.find("validatebatch") != std::string::npos && key.rfind("batch-partial-", 0) == 0) {
            response.status_code = 200;
            response.text =
                R"({"email_batch":[{"address":"good@example.com","status":"valid"}],"errors":[{"email_address":"bad@","error":"Invalid email address"}]})";
            response.header["Content-Type"] = "application/json";
            return response;
        }

        response.status_code = 200;
        response.header["Content-Type"] = "application/json";
        const std::string quoted = jsonEscape(key);
        auto endsWith = [](const std::string& value, const std::string& suffix) {
            return value.size() >= suffix.size() &&
                value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        if (request.path.find("/api/ipt") != std::string::npos) {
            if (key.rfind("ipt-detail", 0) == 0) {
                // The Inbox Placement Tester (Django REST framework) reports "detail".
                response.status_code = 404;
                response.text = "{\"detail\":\"Inbox placement test not found.\"}";
            } else {
                response.text = "{\"ok\":true,\"echo_api_key\":" + quoted + "}";
            }
        } else if (request.path.find("listS3files") != std::string::npos) {
            response.text = "[{\"name\":" + quoted + ",\"size\":1,\"last_modified\":\"\"}]";
} else if (request.path.find("getfile") != std::string::npos) {
            response.header["Content-Type"] = "application/octet-stream";
            response.text = "email\n" + key + "@example.com\n";
        } else if (request.path.find("validatebatch") != std::string::npos) {
            response.text = "{\"email_batch\":[{\"address\":" + quoted + ",\"status\":\"valid\"}],\"errors\":[]}";
        } else if (endsWith(request.path, "/validate")) {
            response.text = "{\"address\":" + quoted + ",\"status\":\"valid\"}";
        } else if (endsWith(request.path, "/scoring")) {
            response.text = "{\"email\":" + quoted + ",\"score\":10}";
        } else if (request.path.find("getcredits") != std::string::npos) {
            response.text = "{\"Credits\":\"7\"}";
        } else if (request.path.find("getapiusage") != std::string::npos) {
            response.text = "{\"total\":1}";
        } else if (endsWith(request.path, "/activity")) {
            response.text = "{\"found\":true,\"active_in_days\":\"3\"}";
        } else if (request.path.find("filters") != std::string::npos ||
            (request.method == "GET" && request.path.find("listevaluator") != std::string::npos &&
                request.path.find("sendfile") == std::string::npos)) {
            response.text = "{\"echo_api_key\":" + quoted + "}";
        } else if (request.path.find("guessformat") != std::string::npos) {
            response.text = "{\"email\":" + quoted + ",\"domain\":" + quoted + ",\"other_domain_formats\":[]}";
        } else {
            response.text = "{\"success\":true,\"message\":\"ok\",\"file_id\":" + quoted +
                ",\"file_name\":\"f.csv\",\"email\":" + quoted + ",\"domain\":" + quoted +
                ",\"other_domain_formats\":[]}";
        }
        return response;
    }

    std::mutex mu_;
    std::vector<RecordedRequest> records_;
};

class OfflineClient : public ZeroBounce {
public:
    OfflineClient(FakeApi& api, std::string key) {
        initialize(std::move(key));
        requestHandler = &api;
    }
};

struct ErrorCapture {
    bool called = false;
    std::string text;
};

void expectShort(const std::string& message) {
    EXPECT_LT(message.size(), 500u) << message.substr(0, 120);
    EXPECT_EQ(message.find("<html"), std::string::npos);
    EXPECT_EQ(message.find("<!DOCTYPE"), std::string::npos);
    EXPECT_EQ(message.find("<p>blocked</p>"), std::string::npos);
    EXPECT_EQ(message.find("Error: Error:"), std::string::npos);
    EXPECT_EQ(message.find("[json.exception"), std::string::npos);
}

ErrorCapture captureError(const ZBErrorResponse& error) {
    ErrorCapture captured;
    captured.called = true;
    captured.text = error.errors.empty() ? "" : error.errors.front();
    for (const auto& message : error.errors) {
        expectShort(message);
    }
    return captured;
}

RecordedRequest onlyRequest(FakeApi& api) {
    auto records = api.take();
    EXPECT_EQ(records.size(), 1u);
    if (records.empty()) {
        return {};
    }
    return records.front();
}

const char* kCsv = "../email_file.csv";

}  // namespace

TEST(OfflineApi, GetCreditsReachesEndpoint) {
    FakeApi api;
    OfflineClient client(api, "credits-key");
    bool ok = false;
    client.getCredits(
        [&](ZBCreditsResponse response) {
            ok = true;
            EXPECT_EQ(response.credits, 7);
        },
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    EXPECT_TRUE(ok);
    auto request = onlyRequest(api);
    EXPECT_EQ(request.method, "GET");
    EXPECT_EQ(request.host, "api.zerobounce.net");
    EXPECT_EQ(request.path, "/v2/getcredits");
    EXPECT_EQ(request.apiKey, "credits-key");
}

#if ZB_OFFLINE_CURRENT
TEST(OfflineApi, ValidateOmitsUnsetOptionsAndEncodesFalse) {
    FakeApi api;
    OfflineClient client(api, "validate-key");
    ZBValidateOptions options;
    options.activityData = false;
    options.verifyPlus = true;
    std::string echoed;
    client.validate(
        "person@example.com",
        "",
        options,
        [&](ZBValidateResponse response) { echoed = response.address; },
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    EXPECT_EQ(echoed, "validate-key");
    auto request = onlyRequest(api);
    EXPECT_EQ(request.method, "GET");
    EXPECT_EQ(request.path, "/v2/validate");
    EXPECT_EQ(request.fields["email"], "person@example.com");
    EXPECT_EQ(request.fields["ip_address"], "");
    EXPECT_EQ(request.fields["activity_data"], "false");
    EXPECT_EQ(request.fields["verify_plus"], "true");
    EXPECT_EQ(request.fields.count("timeout"), 0u);
}

TEST(OfflineApi, ValidatePostFormAndTimeout) {
    FakeApi api;
    OfflineClient client(api, "post-key");
    ZBValidateOptions options;
    options.usePost = true;
    options.timeout = 15;
    client.validate(
        "person@example.com",
        "203.0.113.5",
        options,
        [&](ZBValidateResponse) {},
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    auto request = onlyRequest(api);
    EXPECT_EQ(request.method, "POST");
    EXPECT_EQ(request.host, "api.zerobounce.net");
    EXPECT_EQ(request.path, "/v2/validate");
    EXPECT_EQ(request.fields["api_key"], "post-key");
    EXPECT_EQ(request.fields["email"], "person@example.com");
    EXPECT_EQ(request.fields["ip_address"], "203.0.113.5");
    EXPECT_EQ(request.fields["timeout"], "15");
    EXPECT_EQ(request.fields.count("activity_data"), 0u);
}

#endif

TEST(OfflineApi, ValidateBatchUsesApiHostAndOmitsUnsetOptions) {
    FakeApi api;
    OfflineClient client(api, "batch-key");
    std::string echoed;
    client.validateBatch(
        {{"a@example.com", ""}, {"b@example.com", "203.0.113.9"}},
        [&](ZBValidateBatchResponse response) {
            ASSERT_EQ(response.emailBatch.size(), 1u);
            echoed = response.emailBatch.front().address;
            EXPECT_TRUE(response.errors.empty());
        },
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    EXPECT_EQ(echoed, "batch-key");
    auto request = onlyRequest(api);
    EXPECT_EQ(request.method, "POST");
    EXPECT_EQ(request.host, "api.zerobounce.net");
    EXPECT_EQ(request.path, "/v2/validatebatch");
    EXPECT_EQ(request.fields["api_key"], "batch-key");
    EXPECT_NE(request.fields["email_batch"].find("\"email_address\":\"a@example.com\""), std::string::npos);
    EXPECT_NE(request.fields["email_batch"].find("\"ip_address\":null"), std::string::npos);
    EXPECT_NE(request.fields["email_batch"].find("\"ip_address\":\"203.0.113.9\""), std::string::npos);
    EXPECT_EQ(request.fields.count("timeout"), 0u);
    EXPECT_EQ(request.fields.count("activity_data"), 0u);
    EXPECT_EQ(request.fields.count("verify_plus"), 0u);
}

#if ZB_OFFLINE_CURRENT
TEST(OfflineApi, ValidateBatchSendsExplicitOptions) {
    FakeApi api;
    OfflineClient client(api, "batch-opt");
    ZBValidateOptions options;
    options.timeout = 30;
    options.activityData = false;
    options.verifyPlus = true;
    client.validateBatch(
        {{"a@example.com"}},
        options,
        [&](ZBValidateBatchResponse) {},
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    auto request = onlyRequest(api);
    EXPECT_EQ(request.fields["timeout"], "30");
    EXPECT_EQ(request.fields["activity_data"], "false");
    EXPECT_EQ(request.fields["verify_plus"], "true");
}

#endif

TEST(OfflineApi, SendFileEncodesBooleansAndKeepsZeroColumn) {
    FakeApi api;
    OfflineClient client(api, "file-key");
    SendFileOptions options;
    options.returnUrl = "https://example.com/hook";
    options.allowPhase2IsSet = true;
    options.allowPhase2 = false;
    options.removeDuplicate = false;
    options.hasHeaderRow = true;
    client.sendFile(
        kCsv,
        0,
        options,
        [&](ZBSendFileResponse response) { EXPECT_EQ(response.fileId, "file-key"); },
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    auto request = onlyRequest(api);
    EXPECT_EQ(request.method, "POST");
    EXPECT_EQ(request.host, "bulkapi.zerobounce.net");
    EXPECT_EQ(request.path, "/v2/sendfile");
    EXPECT_EQ(request.fields["api_key"], "file-key");
    EXPECT_EQ(request.fields["email_address_column"], "0");
    EXPECT_EQ(request.fields["file"], "<file>");
    EXPECT_EQ(request.fields["has_header_row"], "true");
    EXPECT_EQ(request.fields["remove_duplicate"], "false");
    EXPECT_EQ(request.fields["allow_phase_2"], "false");
    EXPECT_EQ(request.fields["return_url"], "https://example.com/hook");
    EXPECT_EQ(request.fields.count("first_name_column"), 0u);
    EXPECT_EQ(request.fields.count("last_name_column"), 0u);
    EXPECT_EQ(request.fields.count("gender_column"), 0u);
    EXPECT_EQ(request.fields.count("ip_address_column"), 0u);
}

TEST(OfflineApi, SendFileSendsSetNameColumn) {
    FakeApi api;
    OfflineClient client(api, "cols");
    SendFileOptions options;
    options.firstNameColumn = 2;
    client.sendFile(kCsv, 1, options, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse error) { FAIL() << error.toString(); });
    auto request = onlyRequest(api);
    EXPECT_EQ(request.fields["email_address_column"], "1");
    EXPECT_EQ(request.fields["first_name_column"], "2");
    EXPECT_EQ(request.fields.count("allow_phase_2"), 0u);
}

TEST(OfflineApi, ScoringSendFileOmitsValidationOnlyFields) {
    FakeApi api;
    OfflineClient client(api, "score-file");
    SendFileOptions options;
    options.firstNameColumn = 2;
    options.allowPhase2IsSet = true;
    options.allowPhase2 = true;
    client.scoringSendFile(kCsv, 1, options, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse error) { FAIL() << error.toString(); });
    auto request = onlyRequest(api);
    EXPECT_EQ(request.host, "bulkapi.zerobounce.net");
    EXPECT_EQ(request.path, "/v2/scoring/sendfile");
    EXPECT_EQ(request.fields.count("first_name_column"), 0u);
    EXPECT_EQ(request.fields.count("allow_phase_2"), 0u);
    EXPECT_EQ(request.fields["has_header_row"], "true");
}

TEST(OfflineApi, FileStatusAndDeleteUseBulkHost) {
    FakeApi api;
    OfflineClient client(api, "status-key");
    client.fileStatus("file-1", [&](ZBFileStatusResponse response) { EXPECT_EQ(response.fileId, "status-key"); }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto status = onlyRequest(api);
    EXPECT_EQ(status.path, "/v2/filestatus");
    EXPECT_EQ(status.host, "bulkapi.zerobounce.net");
    EXPECT_EQ(status.fields["file_id"], "file-1");
    api.clear();
    client.scoringFileStatus("file-2", [&](ZBFileStatusResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/v2/scoring/filestatus");
    api.clear();
    client.deleteFile("file-1", [&](ZBDeleteFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/v2/deletefile");
    api.clear();
    client.scoringDeleteFile("file-2", [&](ZBDeleteFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/v2/scoring/deletefile");
}

TEST(OfflineApi, GetFileWithOptionsParameterOrder) {
    FakeApi api;
    OfflineClient client(api, "getfile-key");
    GetFileOptions options;
    options.downloadType = ZBDownloadType::Phase2;
    options.activityData = true;
    bool ok = false;
    client.getFileWithOptions(
        "file-9",
        "../test/downloads/offline-get.csv",
        options,
        [&](ZBGetFileResponse response) {
            ok = true;
            std::ifstream in(response.localFilePath);
            std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            EXPECT_NE(body.find("getfile-key@example.com"), std::string::npos);
            EXPECT_EQ(body.find("<html"), std::string::npos);
        },
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    EXPECT_TRUE(ok);
    auto request = onlyRequest(api);
    EXPECT_EQ(request.path, "/v2/getfile");
    EXPECT_EQ(request.host, "bulkapi.zerobounce.net");
    EXPECT_EQ(request.fields["file_id"], "file-9");
    EXPECT_EQ(request.fields["download_type"], "phase_2");
    EXPECT_EQ(request.fields["activity_data"], "true");

    api.clear();
    GetFileOptions scoringOptions;
    scoringOptions.downloadType = ZBDownloadType::Phase1;
    scoringOptions.activityData = true;
    client.scoringGetFileWithOptions(
        "file-8",
        "../test/downloads/offline-score.csv",
        scoringOptions,
        [&](ZBGetFileResponse) {},
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    auto scoring = onlyRequest(api);
    EXPECT_EQ(scoring.path, "/v2/scoring/getfile");
    EXPECT_EQ(scoring.fields["download_type"], "phase_1");
    EXPECT_EQ(scoring.fields.count("activity_data"), 0u);
}

TEST(OfflineApi, ActivityUsageAndScoreEndpoints) {
    FakeApi api;
    OfflineClient client(api, "usage-key");
    std::tm start{};
    start.tm_year = 118;
    start.tm_mon = 0;
    start.tm_mday = 1;
    std::tm end{};
    end.tm_year = 118;
    end.tm_mon = 0;
    end.tm_mday = 31;
    client.getApiUsage(start, end, [&](ZBGetApiUsageResponse response) { EXPECT_EQ(response.total, 1); }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto usage = onlyRequest(api);
    EXPECT_EQ(usage.path, "/v2/getapiusage");
    EXPECT_EQ(usage.fields["start_date"], "2018-01-01");
    EXPECT_EQ(usage.fields["end_date"], "2018-01-31");

    api.clear();
    client.getActivityData("person@example.com", [&](ZBActivityDataResponse response) { EXPECT_TRUE(response.found); }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto activity = onlyRequest(api);
    EXPECT_EQ(activity.path, "/v2/activity");
    EXPECT_EQ(activity.fields["email"], "person@example.com");

#if ZB_OFFLINE_CURRENT
    api.clear();
    std::string echoed;
    client.scoreEmail("person@example.com", [&](ZBScoreEmailResponse response) { echoed = response.email.value_or(""); }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(echoed, "usage-key");
    auto score = onlyRequest(api);
    EXPECT_EQ(score.method, "GET");
    EXPECT_EQ(score.path, "/v2/scoring");
    EXPECT_EQ(score.host, "api.zerobounce.net");

    api.clear();
    client.scoreEmailPost("person@example.com", [&](ZBScoreEmailResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto posted = onlyRequest(api);
    EXPECT_EQ(posted.method, "POST");
    EXPECT_EQ(posted.path, "/v2/scoring");
    EXPECT_EQ(posted.fields["email"], "person@example.com");
#endif
}

TEST(OfflineApi, FinderAndDomainSearch) {
    FakeApi api;
    OfflineClient client(api, "finder-key");
    client.findEmailByDomain("example.com", "Ada", "M", "Lovelace", [&](ZBFindEmailResponse response) { EXPECT_EQ(response.email, "finder-key"); }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto byDomain = onlyRequest(api);
    EXPECT_EQ(byDomain.path, "/v2/guessformat");
    EXPECT_EQ(byDomain.fields["domain"], "example.com");
    EXPECT_EQ(byDomain.fields["first_name"], "Ada");
    EXPECT_EQ(byDomain.fields["middle_name"], "M");
    EXPECT_EQ(byDomain.fields["last_name"], "Lovelace");
    EXPECT_EQ(byDomain.fields.count("company_name"), 0u);

    api.clear();
    client.findEmailByCompanyName("ZeroBounce", "Ada", [&](ZBFindEmailResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto byCompany = onlyRequest(api);
    EXPECT_EQ(byCompany.fields["company_name"], "ZeroBounce");
    EXPECT_EQ(byCompany.fields["first_name"], "Ada");
    EXPECT_EQ(byCompany.fields.count("domain"), 0u);
    EXPECT_EQ(byCompany.fields.count("last_name"), 0u);

    api.clear();
    client.searchDomainByDomain("example.com", [&](ZBDomainSearchResponse response) { EXPECT_EQ(response.domain, "finder-key"); }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).fields.count("company_name"), 0u);

    api.clear();
    client.searchDomainByCompanyName("ZeroBounce", [&](ZBDomainSearchResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto company = onlyRequest(api);
    EXPECT_EQ(company.fields["company_name"], "ZeroBounce");
    EXPECT_EQ(company.fields.count("domain"), 0u);
}

#if ZB_OFFLINE_CURRENT
TEST(OfflineApi, Priority3EndpointsAndZeroColumn) {
    FakeApi api;
    OfflineClient client(api, "p3-key");
    EmailFinderSendFileOptions finder;
    finder.hasHeaderRow = false;
    finder.firstNameColumn = 0;
    // A zero column is still "not set", so full_name_column carries the name here.
    finder.fullNameColumn = 3;
    client.sendEmailFinderFile(kCsv, 1, &finder, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto sent = onlyRequest(api);
    EXPECT_EQ(sent.host, "bulkapi.zerobounce.net");
    EXPECT_EQ(sent.path, "/email-finder/sendfile");
    EXPECT_EQ(sent.fields["domain_column"], "1");
    EXPECT_EQ(sent.fields["has_header_row"], "false");
    EXPECT_EQ(sent.fields["full_name_column"], "3");
    EXPECT_EQ(sent.fields.count("first_name_column"), 0u);

    api.clear();
    client.emailFinderFileStatus("fid", [&](ZBFileStatusResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/email-finder/filestatus");
    api.clear();
    client.emailFinderGetFile("fid", "../test/downloads/finder.csv", [&](ZBGetFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/email-finder/getfile");
    api.clear();
    client.emailFinderDeleteFile("fid", [&](ZBDeleteFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/email-finder/deletefile");

    api.clear();
    DomainSearchSendFileOptions domainOpts;
    domainOpts.hasHeaderRow = false;
    client.sendDomainSearchFile(kCsv, 2, &domainOpts, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto domain = onlyRequest(api);
    EXPECT_EQ(domain.path, "/domain-search/sendfile");
    EXPECT_EQ(domain.fields["domain_column"], "2");
    EXPECT_EQ(domain.fields["has_header_row"], "false");

    api.clear();
    client.domainSearchFileStatus("fid", [&](ZBFileStatusResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/domain-search/filestatus");
    api.clear();
    client.domainSearchGetFile("fid", "../test/downloads/domain.csv", [&](ZBGetFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/domain-search/getfile");
    api.clear();
    client.domainSearchDeleteFile("fid", [&](ZBDeleteFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/domain-search/deletefile");

    api.clear();
    client.sendListEvaluatorFile(kCsv, 1, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto evaluator = onlyRequest(api);
    EXPECT_EQ(evaluator.path, "/v2/listevaluator/");
    EXPECT_EQ(evaluator.fields["email_address_column"], "1");

    api.clear();
    std::string raw;
    client.getListEvaluatorResult("fid", [&](std::string body) { raw = body; }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_NE(raw.find("p3-key"), std::string::npos);
    EXPECT_EQ(onlyRequest(api).path, "/v2/listevaluator/fid/");

    api.clear();
    client.sendEvaluatedFile(kCsv, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/v2/send-evaluated-file/");

    api.clear();
    client.addFilter("exclude", "domain", "example.com", [&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto added = onlyRequest(api);
    EXPECT_EQ(added.method, "POST");
    EXPECT_EQ(added.host, "api.zerobounce.net");
    EXPECT_EQ(added.path, "/v2/filters/add");
    EXPECT_EQ(added.fields["rule"], "exclude");
    EXPECT_EQ(added.fields["target"], "domain");
    EXPECT_EQ(added.fields["value"], "example.com");

    api.clear();
    client.listFilters(false, [&](std::string body) { EXPECT_NE(body.find("p3-key"), std::string::npos); }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto listed = onlyRequest(api);
    EXPECT_EQ(listed.method, "GET");
    EXPECT_EQ(listed.path, "/v2/filters/list");

    api.clear();
    client.listFilters(true, [&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).method, "POST");

    api.clear();
    client.deleteFilter("exclude", "domain", "example.com", [&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/v2/filters/delete");

    api.clear();
    ValidateS3FileOptions s3;
    s3.fileName = "inbox.csv";
    s3.emailAddressColumn = 0;
    s3.hasHeaderRow = false;
    s3.removeDuplicates = true;
    s3.returnUrl = "https://example.com/done";
    client.validateS3File(s3, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto validated = onlyRequest(api);
    EXPECT_EQ(validated.method, "POST");
    EXPECT_EQ(validated.host, "bulkapi.zerobounce.net");
    EXPECT_EQ(validated.path, "/validateS3file");
    EXPECT_EQ(validated.fields["file_name"], "inbox.csv");
    EXPECT_EQ(validated.fields["email_address_column"], "0");
    EXPECT_EQ(validated.fields["has_header_row"], "false");
    EXPECT_EQ(validated.fields["remove_duplicates"], "true");
    EXPECT_EQ(validated.fields["return_url"], "https://example.com/done");
    EXPECT_EQ(validated.fields["api_key"], "p3-key");
    // The singular remove_duplicate belongs to the bulk /v2/sendfile upload,
    // not to the S3 jobs; sending both here was never documented.
    EXPECT_EQ(validated.fields.count("remove_duplicate"), 0u);
    EXPECT_EQ(validated.fields.count("first_name_column"), 0u);

    api.clear();
    ScoreS3FileOptions score;
    score.fileName = "inbox.csv";
    score.returnUrl = "https://example.com/done";
    client.scoreS3File(score, [&](ZBSendFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto scored = onlyRequest(api);
    EXPECT_EQ(scored.path, "/scoreS3file");
    EXPECT_EQ(scored.fields["return_url"], "https://example.com/done");
    EXPECT_EQ(scored.fields.count("email_address_column"), 0u);

    api.clear();
    client.exportS3File("fid", std::string("bucket-out"), [&](ZBSendFileResponse) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto exported = onlyRequest(api);
    EXPECT_EQ(exported.path, "/exportS3file");
    EXPECT_EQ(exported.fields["file_id"], "fid");
    EXPECT_EQ(exported.fields["export_bucket"], "bucket-out");

    api.clear();
    client.listS3files(std::nullopt, std::nullopt, [&](std::vector<ZBS3ListFileEntry> files) {
        ASSERT_EQ(files.size(), 1u);
        EXPECT_EQ(files.front().name, "p3-key");
    }, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto listedFiles = onlyRequest(api);
    EXPECT_EQ(listedFiles.path, "/listS3files");
    EXPECT_EQ(listedFiles.fields.count("bucket"), 0u);
    EXPECT_EQ(listedFiles.fields.count("search"), 0u);

    api.clear();
    client.listS3files(std::string("inbox"), std::string("csv"), [&](std::vector<ZBS3ListFileEntry>) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto filtered = onlyRequest(api);
    EXPECT_EQ(filtered.fields["bucket"], "inbox");
    EXPECT_EQ(filtered.fields["search"], "csv");

}

TEST(OfflineApi, S3AndSftpFileJobsSendTheDocumentedFieldsOnly) {
    FakeApi api;
    OfflineClient client(api, "p3-key");
    auto fail = [&](ZBErrorResponse e) { FAIL() << e.toString(); };

    BulkFileJobOptions finder;
    finder.fileName = "lists/leads.csv";
    finder.hasHeaderRow = true;
    finder.returnUrl = "https://example.com/done";
    client.emailFinderS3File(finder, [&](ZBSendFileResponse) {}, fail);
    auto found = onlyRequest(api);
    EXPECT_EQ(found.method, "POST");
    EXPECT_EQ(found.path, "/emailFinderS3file");
    EXPECT_EQ(found.fields["file_name"], "lists/leads.csv");
    // Booleans go on the wire as the strings "true"/"false".
    EXPECT_EQ(found.fields["has_header_row"], "true");
    EXPECT_EQ(found.fields["return_url"], "https://example.com/done");
    // Unset options stay off the request entirely.
    EXPECT_EQ(found.fields.count("remove_duplicates"), 0u);

    api.clear();
    BulkFileJobOptions domains;
    domains.fileName = "lists/leads.csv";
    domains.hasHeaderRow = false;
    domains.removeDuplicates = true;
    domains.returnUrl = "https://example.com/done";
    client.domainSearchS3File(domains, [&](ZBSendFileResponse) {}, fail);
    auto searched = onlyRequest(api);
    EXPECT_EQ(searched.path, "/domainSearchS3file");
    EXPECT_EQ(searched.fields["has_header_row"], "false");
    EXPECT_EQ(searched.fields["remove_duplicates"], "true");
    EXPECT_EQ(searched.fields["return_url"], "https://example.com/done");

    // LIVE: file_name is required here too, although the docs list it as
    // optional for this one endpoint.
    api.clear();
    BulkFileJobOptions named;
    named.fileName = "my_file.txt";
    named.returnUrl = "https://example.com/done";
    client.validateSFTPFile(named, [&](ZBSendFileResponse) {}, fail);
    auto validated = onlyRequest(api);
    EXPECT_EQ(validated.path, "/validateSFTPfile");
    EXPECT_EQ(validated.fields["file_name"], "my_file.txt");
    EXPECT_EQ(validated.fields["has_header_row"], "true");

    api.clear();
    client.scoreSFTPFile(named, [&](ZBSendFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).path, "/scoreSFTPfile");

    api.clear();
    client.emailFinderSFTPFile(named, [&](ZBSendFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).path, "/emailFinderSFTPfile");

    api.clear();
    client.domainSearchSFTPFile(named, [&](ZBSendFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).path, "/domainSearchSFTPfile");

    // exportSFTPfile takes export_path, not the export_bucket exportS3file uses.
    api.clear();
    client.exportSFTPFile("fid", std::string("/exports"), [&](ZBSendFileResponse) {}, fail);
    auto exportedSftp = onlyRequest(api);
    EXPECT_EQ(exportedSftp.path, "/exportSFTPfile");
    EXPECT_EQ(exportedSftp.fields["file_id"], "fid");
    EXPECT_EQ(exportedSftp.fields["export_path"], "/exports");
    EXPECT_EQ(exportedSftp.fields.count("export_bucket"), 0u);

    api.clear();
    client.exportSFTPFile("fid", std::nullopt, [&](ZBSendFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).fields.count("export_path"), 0u);
}

TEST(OfflineApi, S3AndSftpFileJobsRejectInvalidArgumentsBeforeRequest) {
    FakeApi api;
    OfflineClient client(api, "p3-key");
    auto succeeded = [&](ZBSendFileResponse) { FAIL() << "success"; };
    auto expectFileName = [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("file_name"), std::string::npos);
    };

    BulkFileJobOptions missing;
    missing.returnUrl = "https://example.com/done";
    client.emailFinderS3File(missing, succeeded, expectFileName);
    client.domainSearchS3File(missing, succeeded, expectFileName);
    client.scoreSFTPFile(missing, succeeded, expectFileName);
    client.emailFinderSFTPFile(missing, succeeded, expectFileName);
    client.domainSearchSFTPFile(missing, succeeded, expectFileName);
    // The docs list file_name as optional for validateSFTPfile; the API and
    // the SDK both require it.
    client.validateSFTPFile(missing, succeeded, expectFileName);

    BulkFileJobOptions blank;
    blank.fileName = "   ";
    blank.returnUrl = "https://example.com/done";
    client.validateSFTPFile(blank, succeeded, expectFileName);

    // LIVE: return_url is required on every one of these jobs.
    auto expectReturnUrl = [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("return_url"), std::string::npos);
    };
    BulkFileJobOptions noReturnUrl;
    noReturnUrl.fileName = "f.csv";
    client.emailFinderS3File(noReturnUrl, succeeded, expectReturnUrl);
    client.domainSearchS3File(noReturnUrl, succeeded, expectReturnUrl);
    client.validateSFTPFile(noReturnUrl, succeeded, expectReturnUrl);
    client.scoreSFTPFile(noReturnUrl, succeeded, expectReturnUrl);
    client.emailFinderSFTPFile(noReturnUrl, succeeded, expectReturnUrl);
    client.domainSearchSFTPFile(noReturnUrl, succeeded, expectReturnUrl);

    client.exportSFTPFile("  ", std::nullopt, succeeded, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("file_id"), std::string::npos);
    });
    client.exportSFTPFile("fid", std::string(" "), succeeded, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("export_path"), std::string::npos);
    });

    EXPECT_EQ(api.size(), 0u);
}

// LIVE: POST /validateS3file without return_url answers
// 400 {"error_message":"Provided return URL is not permitted: None"}, so the
// two S3 jobs go through the same bulkFileJobFields helper as the other six
// and require it up front.
TEST(OfflineApi, ValidateAndScoreS3FileShareTheBulkFileJobFields) {
    FakeApi api;
    OfflineClient client(api, "s3-shared-key");
    auto fail = [&](ZBErrorResponse e) { FAIL() << e.toString(); };

    ValidateS3FileOptions validate;
    validate.fileName = "uploads/list.csv";
    validate.hasHeaderRow = true;
    validate.removeDuplicates = false;
    validate.returnUrl = "https://example.com/done";
    validate.emailAddressColumn = 0;
    validate.firstNameColumn = 2;
    validate.lastNameColumn = 3;
    validate.genderColumn = 4;
    validate.ipAddressColumn = 5;
    validate.allowPhase2 = true;
    client.validateS3File(validate, [&](ZBSendFileResponse response) {
        EXPECT_TRUE(response.success);
        EXPECT_EQ(response.fileId, "s3-shared-key");
    }, fail);
    auto validated = onlyRequest(api);
    EXPECT_EQ(validated.method, "POST");
    EXPECT_EQ(validated.url, "https://bulkapi.zerobounce.net/validateS3file");
    // The shared fields, in the shape bulkFileJobFields puts them in.
    EXPECT_EQ(validated.fields["file_name"], "uploads/list.csv");
    EXPECT_EQ(validated.fields["has_header_row"], "true");
    EXPECT_EQ(validated.fields["remove_duplicates"], "false");
    EXPECT_EQ(validated.fields["return_url"], "https://example.com/done");
    // The key goes in the form body, not on the query string.
    EXPECT_EQ(validated.fields["api_key"], "s3-shared-key");
    EXPECT_EQ(validated.url.find("api_key"), std::string::npos);
    // The fields only validateS3file takes.
    EXPECT_EQ(validated.fields["email_address_column"], "0");
    EXPECT_EQ(validated.fields["first_name_column"], "2");
    EXPECT_EQ(validated.fields["last_name_column"], "3");
    EXPECT_EQ(validated.fields["gender_column"], "4");
    EXPECT_EQ(validated.fields["ip_address_column"], "5");
    EXPECT_EQ(validated.fields["allow_phase_2"], "true");
    EXPECT_EQ(validated.fields.count("remove_duplicate"), 0u);

    api.clear();
    ScoreS3FileOptions score;
    score.fileName = "uploads/list.csv";
    score.hasHeaderRow = false;
    score.removeDuplicates = true;
    score.returnUrl = "https://example.com/scored";
    score.emailAddressColumn = 2;
    client.scoreS3File(score, [&](ZBSendFileResponse) {}, fail);
    auto scored = onlyRequest(api);
    EXPECT_EQ(scored.method, "POST");
    EXPECT_EQ(scored.url, "https://bulkapi.zerobounce.net/scoreS3file");
    EXPECT_EQ(scored.fields["file_name"], "uploads/list.csv");
    EXPECT_EQ(scored.fields["has_header_row"], "false");
    EXPECT_EQ(scored.fields["remove_duplicates"], "true");
    EXPECT_EQ(scored.fields["return_url"], "https://example.com/scored");
    EXPECT_EQ(scored.fields["api_key"], "s3-shared-key");
    EXPECT_EQ(scored.fields["email_address_column"], "2");
    EXPECT_EQ(scored.fields.count("remove_duplicate"), 0u);
    // allow_phase_2 and the name columns are not scoreS3file's.
    EXPECT_EQ(scored.fields.count("allow_phase_2"), 0u);
    EXPECT_EQ(scored.fields.count("first_name_column"), 0u);

    // An unset or blank return_url is rejected before anything is sent.
    api.clear();
    auto succeeded = [&](ZBSendFileResponse) { FAIL() << "success"; };
    auto expectReturnUrl = [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("return_url"), std::string::npos);
    };
    ValidateS3FileOptions noReturnUrl;
    noReturnUrl.fileName = "uploads/list.csv";
    client.validateS3File(noReturnUrl, succeeded, expectReturnUrl);
    noReturnUrl.returnUrl = "   ";
    client.validateS3File(noReturnUrl, succeeded, expectReturnUrl);
    ScoreS3FileOptions scoreNoReturnUrl;
    scoreNoReturnUrl.fileName = "uploads/list.csv";
    client.scoreS3File(scoreNoReturnUrl, succeeded, expectReturnUrl);
    scoreNoReturnUrl.returnUrl = "\t";
    client.scoreS3File(scoreNoReturnUrl, succeeded, expectReturnUrl);

    auto expectFileName = [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("file_name"), std::string::npos);
    };
    ValidateS3FileOptions blankName;
    blankName.fileName = "   ";
    blankName.returnUrl = "https://example.com/done";
    client.validateS3File(blankName, succeeded, expectFileName);
    ScoreS3FileOptions blankScoreName;
    blankScoreName.returnUrl = "https://example.com/done";
    client.scoreS3File(blankScoreName, succeeded, expectFileName);

    EXPECT_EQ(api.size(), 0u);
}

TEST(OfflineApi, AValidateS3FileReturnUrlRejectionIsReadBack) {
    FakeApi api;
    OfflineClient client(api, "return-url-400-key");
    ValidateS3FileOptions options;
    options.fileName = "uploads/list.csv";
    // The SDK's own check is satisfied; the scripted API still refuses.
    options.returnUrl = "https://example.com/done";
    bool errored = false;
    client.validateS3File(options, [&](ZBSendFileResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        errored = true;
        auto captured = captureError(error);
        EXPECT_EQ(captured.text, "Provided return URL is not permitted: None");
        EXPECT_EQ(error.statusCode, 400);
    });
    EXPECT_TRUE(errored);
    EXPECT_EQ(onlyRequest(api).path, "/validateS3file");
}

// The docs make export_bucket optional, and exportSFTPFile already treats
// export_path that way.
TEST(OfflineApi, ExportS3FileTreatsTheBucketAsOptional) {
    FakeApi api;
    OfflineClient client(api, "export-key");
    auto fail = [&](ZBErrorResponse e) { FAIL() << e.toString(); };

    client.exportS3File("fid", std::nullopt, [&](ZBSendFileResponse response) {
        EXPECT_TRUE(response.success);
    }, fail);
    auto withoutBucket = onlyRequest(api);
    EXPECT_EQ(withoutBucket.method, "POST");
    EXPECT_EQ(withoutBucket.url, "https://bulkapi.zerobounce.net/exportS3file");
    EXPECT_EQ(withoutBucket.fields["file_id"], "fid");
    EXPECT_EQ(withoutBucket.fields["api_key"], "export-key");
    EXPECT_EQ(withoutBucket.fields.count("export_bucket"), 0u);

    api.clear();
    client.exportS3File("fid", std::string("bucket-out"), [&](ZBSendFileResponse) {}, fail);
    auto withBucket = onlyRequest(api);
    EXPECT_EQ(withBucket.fields["export_bucket"], "bucket-out");
    EXPECT_EQ(withBucket.fields.count("export_path"), 0u);

    // A bucket that was passed but is blank is a mistake, not an omission.
    api.clear();
    auto succeeded = [&](ZBSendFileResponse) { FAIL() << "success"; };
    client.exportS3File("fid", std::string("  "), succeeded, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("export_bucket"), std::string::npos);
    });
    client.exportS3File("  ", std::nullopt, succeeded, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("file_id"), std::string::npos);
    });
    EXPECT_EQ(api.size(), 0u);
}

// The bulk email finder upload needs a name to work from: one of
// first_name_column and full_name_column is required.
TEST(OfflineApi, EmailFinderSendFileRequiresAFirstOrFullNameColumn) {
    FakeApi api;
    OfflineClient client(api, "finder-file-key");
    auto fail = [&](ZBErrorResponse e) { FAIL() << e.toString(); };

    EmailFinderSendFileOptions firstName;
    firstName.firstNameColumn = 2;
    firstName.lastNameColumn = 3;
    client.sendEmailFinderFile(kCsv, 1, &firstName, [&](ZBSendFileResponse) {}, fail);
    auto withFirstName = onlyRequest(api);
    EXPECT_EQ(withFirstName.method, "POST");
    EXPECT_EQ(withFirstName.url, "https://bulkapi.zerobounce.net/email-finder/sendfile");
    EXPECT_EQ(withFirstName.fields["domain_column"], "1");
    EXPECT_EQ(withFirstName.fields["first_name_column"], "2");
    EXPECT_EQ(withFirstName.fields["api_key"], "finder-file-key");
    EXPECT_EQ(withFirstName.fields.count("full_name_column"), 0u);

    api.clear();
    EmailFinderSendFileOptions fullName;
    fullName.fullNameColumn = 4;
    client.sendEmailFinderFile(kCsv, 1, &fullName, [&](ZBSendFileResponse) {}, fail);
    auto withFullName = onlyRequest(api);
    EXPECT_EQ(withFullName.fields["full_name_column"], "4");
    EXPECT_EQ(withFullName.fields.count("first_name_column"), 0u);

    api.clear();
    auto succeeded = [&](ZBSendFileResponse) { FAIL() << "success"; };
    auto expectNameColumn = [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("first_name_column or full_name_column"), std::string::npos);
    };
    client.sendEmailFinderFile(kCsv, 1, nullptr, succeeded, expectNameColumn);
    EmailFinderSendFileOptions neither;
    neither.lastNameColumn = 2;
    neither.middleNameColumn = 3;
    client.sendEmailFinderFile(kCsv, 1, &neither, succeeded, expectNameColumn);
    EXPECT_EQ(api.size(), 0u);
}

// The bulk hosts had no setters at all, so every bulk endpoint could only ever
// reach production and none of them could be pointed at a test host.
TEST(OfflineApi, TheBulkBaseUrlsCanBePointedAtATestHost) {
    FakeApi api;
    OfflineClient client(api, "base-url-key");
    auto fail = [&](ZBErrorResponse e) { FAIL() << e.toString(); };
    client.setBulkApiRootUrl("https://bulk.test.example");
    client.setBulkApiBaseUrl("https://bulk.test.example/v2");
    client.setBulkApiScoringBaseUrl("https://bulk.test.example/v2/scoring");

    SendFileOptions sendOptions;
    client.sendFile(kCsv, 1, sendOptions, [&](ZBSendFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).url, "https://bulk.test.example/v2/sendfile");

    api.clear();
    client.scoringSendFile(kCsv, 1, sendOptions, [&](ZBSendFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).url, "https://bulk.test.example/v2/scoring/sendfile");

    api.clear();
    client.fileStatus("fid", [&](ZBFileStatusResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).host, "bulk.test.example");

    api.clear();
    client.scoringFileStatus("fid", [&](ZBFileStatusResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).path, "/v2/scoring/filestatus");

    api.clear();
    BulkFileJobOptions job;
    job.fileName = "uploads/list.csv";
    job.returnUrl = "https://example.com/done";
    client.validateSFTPFile(job, [&](ZBSendFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).url, "https://bulk.test.example/validateSFTPfile");

    api.clear();
    client.emailFinderDeleteFile("fid", [&](ZBDeleteFileResponse) {}, fail);
    EXPECT_EQ(onlyRequest(api).host, "bulk.test.example");

    // The list evaluator and the Inbox Placement Tester are not built from the
    // bulk root, so their own setters still govern them.
    api.clear();
    client.getListEvaluatorResult("fid", [&](std::string) {}, fail);
    EXPECT_EQ(onlyRequest(api).host, "bulkapi.zerobounce.net");
}

#endif

TEST(OfflineApi, RejectsMissingKeyAndInvalidArgumentsBeforeRequest) {
    FakeApi api;
    OfflineClient client(api, "");
    auto reject = [&](const ZBErrorResponse& error) {
        auto captured = captureError(error);
        EXPECT_TRUE(captured.called);
        EXPECT_NE(captured.text.find("initialize"), std::string::npos);
    };
    client.getCredits([&](ZBCreditsResponse) { FAIL() << "success"; }, reject);
    client.findEmailByDomain("example.com", "Ada", [&](ZBFindEmailResponse) { FAIL() << "success"; }, reject);
    client.searchDomainByCompanyName("ZeroBounce", [&](ZBDomainSearchResponse) { FAIL() << "success"; }, reject);
#if ZB_OFFLINE_CURRENT
    client.listFilters(false, [&](std::string) { FAIL() << "success"; }, reject);
    client.emailFinderDeleteFile("fid", [&](ZBDeleteFileResponse) { FAIL() << "success"; }, reject);
    client.sendDomainSearchFile(kCsv, 1, nullptr, [&](ZBSendFileResponse) { FAIL() << "success"; }, reject);
#endif
    EXPECT_EQ(api.size(), 0u);

#if ZB_OFFLINE_CURRENT
    api.clear();
    OfflineClient keyed(api, "keyed");
    keyed.validate("a@example.com", "", ZBValidateOptions{2, std::nullopt, std::nullopt, false}, [&](ZBValidateResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("timeout"), std::string::npos);
    });
    ZBValidateOptions batchTimeout;
    batchTimeout.timeout = 9;
    keyed.validateBatch({{"a@example.com"}}, batchTimeout, [&](ZBValidateBatchResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("timeout"), std::string::npos);
    });
    keyed.sendEmailFinderFile(kCsv, 0, nullptr, [&](ZBSendFileResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("domain_column"), std::string::npos);
    });
    ValidateS3FileOptions missingName;
    keyed.validateS3File(missingName, [&](ZBSendFileResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        EXPECT_NE(error.toString().find("file_name"), std::string::npos);
    });
    EXPECT_EQ(api.size(), 0u);
#endif
}

TEST(OfflineApi, Html403IsAShortError) {
    FakeApi api;
    OfflineClient client(api, "html-403-user");
    bool errored = false;
    client.getCredits([&](ZBCreditsResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        auto captured = captureError(error);
        errored = true;
        EXPECT_NE(captured.text.find("Access denied"), std::string::npos);
        EXPECT_GT(accessDeniedPage().size(), 100000u);
    });
    EXPECT_TRUE(errored);
    EXPECT_EQ(api.size(), 1u);
}

TEST(OfflineApi, Html200OnValidateIsAnError) {
    FakeApi api;
    OfflineClient client(api, "html-200-user");
    bool errored = false;
    client.validate("a@example.com", "", [&](ZBValidateResponse) { FAIL() << "HTML was treated as JSON"; }, [&](ZBErrorResponse error) {
        auto captured = captureError(error);
        errored = true;
        EXPECT_NE(captured.text.find("Access denied"), std::string::npos);
    });
    EXPECT_TRUE(errored);
}

TEST(OfflineApi, Html200GetFileIsNotSavedAsCsv) {
    FakeApi api;
    OfflineClient client(api, "html-200-file");
    const std::string path = "../test/downloads/offline-html.csv";
    std::filesystem::remove(path);
    bool errored = false;
    client.getFile("fid", path, [&](ZBGetFileResponse) { FAIL() << "HTML page was saved as a file"; }, [&](ZBErrorResponse error) {
        auto captured = captureError(error);
        errored = true;
        EXPECT_NE(captured.text.find("Access denied"), std::string::npos);
    });
    EXPECT_TRUE(errored);
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(OfflineApi, CloudflareJson403DoesNotDumpTheBody) {
    FakeApi api;
    OfflineClient client(api, "cf-json-user");
    bool errored = false;
    client.getCredits([&](ZBCreditsResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        auto captured = captureError(error);
        errored = true;
        EXPECT_EQ(captured.text.find("developers.cloudflare.com"), std::string::npos);
        EXPECT_NE(captured.text.find("Access denied"), std::string::npos);
    });
    EXPECT_TRUE(errored);
}

TEST(OfflineApi, EmptyAndMalformedBodiesAreShortErrors) {
    FakeApi api;
    OfflineClient emptyClient(api, "empty-user");
    bool emptyError = false;
    emptyClient.validate("a@example.com", "", [&](ZBValidateResponse) { FAIL() << "empty success"; }, [&](ZBErrorResponse error) {
        auto captured = captureError(error);
        emptyError = true;
        EXPECT_NE(captured.text.find("Empty response"), std::string::npos);
    });
    EXPECT_TRUE(emptyError);

    OfflineClient malformedClient(api, "malformed-user");
    bool malformed = false;
    malformedClient.validate("a@example.com", "", [&](ZBValidateResponse) { FAIL() << "malformed success"; }, [&](ZBErrorResponse error) {
        auto captured = captureError(error);
        malformed = true;
        EXPECT_NE(captured.text.find("not valid JSON"), std::string::npos);
        EXPECT_EQ(captured.text.find("<<<not-json>>>"), std::string::npos);
    });
    EXPECT_TRUE(malformed);
}

TEST(OfflineApi, DoubledErrorPrefixIsCollapsed) {
    FakeApi api;
    OfflineClient client(api, "double-error-user");
    bool errored = false;
    client.getActivityData("a@example.com", [&](ZBActivityDataResponse) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        auto captured = captureError(error);
        errored = true;
        EXPECT_EQ(captured.text, "api_key is invalid");
    });
    EXPECT_TRUE(errored);
}

TEST(OfflineApi, BatchAccountErrorIsNotASuccess) {
    FakeApi api;
    OfflineClient client(api, "batch-account-user");
    bool errored = false;
    client.validateBatch(
        {{"a@example.com"}},
        [&](ZBValidateBatchResponse response) { FAIL() << response.toString(); },
        [&](ZBErrorResponse error) {
            auto captured = captureError(error);
            errored = true;
            EXPECT_NE(captured.text.find("Invalid API Key"), std::string::npos);
            EXPECT_NE(captured.text.find("ran out of credits"), std::string::npos);
        }
    );
    EXPECT_TRUE(errored);
}

TEST(OfflineApi, BatchAccountErrorCarriesTheHttpStatus) {
    // The account-level failure arrives as an HTTP 200, so statusCode is 200,
    // not the 0 that means the request never got an answer.
    FakeApi api;
    OfflineClient client(api, "batch-account-status");
    bool errored = false;
    client.validateBatch(
        {{"a@example.com"}},
        [&](ZBValidateBatchResponse response) { FAIL() << response.toString(); },
        [&](ZBErrorResponse error) {
            errored = true;
            EXPECT_EQ(error.statusCode, 200);
            EXPECT_NE(error.toString().find("statusCode=200"), std::string::npos);
        }
    );
    EXPECT_TRUE(errored);
}

TEST(OfflineApi, GetFileJsonErrorBodyCarriesTheHttpStatus) {
    // A getfile answered with an HTTP 200 JSON body that says success: false
    // is an error, and the error reports that 200.
    FakeApi api;
    OfflineClient client(api, "success-false-getfile");
    const std::string path = "../test/downloads/offline-json-error.csv";
    std::filesystem::remove(path);

    bool errored = false;
    client.getFile("fid", path, [&](ZBGetFileResponse) { FAIL() << "JSON error was saved as a file"; },
        [&](ZBErrorResponse error) {
            errored = true;
            auto captured = captureError(error);
            EXPECT_EQ(captured.text, "File cannot be found.");
            EXPECT_EQ(error.statusCode, 200);
        });
    EXPECT_TRUE(errored);

    errored = false;
    client.scoringGetFile("fid", path, [&](ZBGetFileResponse) { FAIL() << "JSON error was saved as a file"; },
        [&](ZBErrorResponse error) {
            errored = true;
            EXPECT_EQ(error.statusCode, 200);
        });
    EXPECT_TRUE(errored);
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(OfflineApi, BatchPartialErrorsStayOnTheSuccessResult) {
    FakeApi api;
    OfflineClient client(api, "batch-partial-user");
    bool ok = false;
    client.validateBatch(
        {{"good@example.com"}, {"bad@"}},
        [&](ZBValidateBatchResponse response) {
            ok = true;
            ASSERT_EQ(response.emailBatch.size(), 1u);
            EXPECT_EQ(response.emailBatch.front().address, "good@example.com");
            ASSERT_EQ(response.errors.size(), 1u);
            EXPECT_EQ(response.errors.front().emailAddress, "bad@");
            EXPECT_EQ(response.errors.front().error, "Invalid email address");
        },
        [&](ZBErrorResponse error) { FAIL() << error.toString(); }
    );
    EXPECT_TRUE(ok);
}

TEST(OfflineApi, ConcurrentClientsDoNotShareKeys) {
    FakeApi api;
    constexpr int kCalls = 12;
    std::vector<std::string> echoes(kCalls);
    std::vector<std::thread> threads;
    for (int i = 0; i < kCalls; ++i) {
        threads.emplace_back([&, i] {
            const std::string key = "conc-" + std::to_string(i);
            OfflineClient client(api, key);
            client.validate(
                "person@example.com",
                "",
                [&](ZBValidateResponse response) { echoes[i] = response.address; },
                [&](ZBErrorResponse error) { echoes[i] = "ERROR " + error.toString(); }
            );
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    auto records = api.take();
    ASSERT_EQ(records.size(), static_cast<size_t>(kCalls));
    std::map<std::string, int> seen;
    for (const auto& request : records) {
        seen[request.apiKey]++;
        EXPECT_EQ(request.apiKey.rfind("conc-", 0), 0u);
        EXPECT_EQ(request.fields.at("api_key"), request.apiKey);
    }
    for (int i = 0; i < kCalls; ++i) {
        const std::string key = "conc-" + std::to_string(i);
        EXPECT_EQ(seen[key], 1);
        EXPECT_EQ(echoes[i], key);
    }
}

TEST(OfflineApi, ValidateResponseEqualityIncludesSubStatus) {
    ZBValidateResponse left;
    left.address = "a@example.com";
    left.status = ZBValidateStatus::Valid;
    left.subStatus = ZBValidateSubStatus::None;
    ZBValidateResponse right = left;
    right.subStatus = ZBValidateSubStatus::MailboxNotFound;
    EXPECT_NE(left, right);
    right.subStatus = left.subStatus;
    right.catchallDomain = true;
    EXPECT_NE(left, right);
}

TEST(OfflineApi, ValidateSendsTheNewOptionsOnlyWhenSet) {
    FakeApi api;
    OfflineClient client(api, "parity-key");

    client.validate("a@example.com", "", ZBValidateOptions{}, [&](ZBValidateResponse) {},
                    [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto plain = onlyRequest(api);
    EXPECT_EQ(plain.url.find("domain_info"), std::string::npos);
    EXPECT_EQ(plain.url.find("await"), std::string::npos);
    EXPECT_EQ(plain.url.find("greylist_processing"), std::string::npos);
    EXPECT_EQ(plain.url.find("callback_url"), std::string::npos);

    api.clear();
    ZBValidateOptions set;
    set.domainInfo = true;
    set.greylistProcessing = false;
    client.validate("a@example.com", "", set, [&](ZBValidateResponse) {},
                    [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto withOptions = onlyRequest(api);
    EXPECT_NE(withOptions.url.find("domain_info=true"), std::string::npos);
    EXPECT_NE(withOptions.url.find("greylist_processing=false"), std::string::npos);
    EXPECT_EQ(withOptions.url.find("await"), std::string::npos);

    for (bool value : {true, false}) {
        const std::string expected = std::string("await=") + (value ? "true" : "false");
        api.clear();
        ZBValidateOptions awaited;
        awaited.domainInfo = true;
        awaited.awaitDomainInfo = value;
        client.validate("a@example.com", "", awaited, [&](ZBValidateResponse) {},
                        [&](ZBErrorResponse e) { FAIL() << e.toString(); });
        auto got = onlyRequest(api);
        EXPECT_EQ(got.method, "GET");
        EXPECT_NE(got.url.find(expected), std::string::npos) << got.url;

        api.clear();
        awaited.usePost = true;
        client.validate("a@example.com", "", awaited, [&](ZBValidateResponse) {},
                        [&](ZBErrorResponse e) { FAIL() << e.toString(); });
        auto posted = onlyRequest(api);
        EXPECT_EQ(posted.method, "POST");
        EXPECT_NE(posted.body.find(expected), std::string::npos) << posted.body;
    }

    // Only set when asked: a POST without it sends no await.
    api.clear();
    ZBValidateOptions postedPlain;
    postedPlain.domainInfo = true;
    postedPlain.usePost = true;
    client.validate("a@example.com", "", postedPlain, [&](ZBValidateResponse) {},
                    [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).body.find("await"), std::string::npos);

    api.clear();
    ZBValidateOptions posted;
    posted.greylistProcessing = true;
    posted.callbackUrl = std::string("https://example.com/cb");
    posted.usePost = true;
    client.validate("a@example.com", "", posted, [&](ZBValidateResponse) {},
                    [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto form = onlyRequest(api);
    EXPECT_EQ(form.method, "POST");
    EXPECT_NE(form.body.find("greylist_processing=true"), std::string::npos);
    EXPECT_NE(form.body.find("callback_url="), std::string::npos);
}

TEST(OfflineApi, ValidateBatchNeverSendsAwaitOrDomainInfo) {
    FakeApi api;
    OfflineClient client(api, "parity-key");
    ZBValidateOptions all;
    all.domainInfo = true;
    all.awaitDomainInfo = true;
    all.activityData = true;
    client.validateBatch({{"a@example.com"}}, all, [&](ZBValidateBatchResponse) {},
                         [&](ZBErrorResponse) {});
    auto request = onlyRequest(api);
    EXPECT_NE(request.url.find("/validatebatch"), std::string::npos);
    EXPECT_EQ(request.body.find("await"), std::string::npos) << request.body;
    EXPECT_EQ(request.body.find("domain_info"), std::string::npos) << request.body;
    EXPECT_NE(request.body.find("activity_data"), std::string::npos);
}

TEST(OfflineApi, ValidateParsesDomainDetectedServices) {
    const std::string head = R"({"address":"a@example.com","status":"valid")";
    auto parse = [&](const std::string& extra) {
        return ZBValidateResponse::from_json(json::parse(head + extra + "}"));
    };

    ZBValidateResponse full = parse(R"(,"domain_detected_services":{"integrations":[{"name":"Stripe","key":"stripe","category":"Developer & Cloud"}],"services":[{"name":"Microsoft 365","key":"microsoft_365","category":"Productivity & Collaboration"},{"name":"Zendesk","key":"zendesk","category":"Email & Messaging"}]})");
    ASSERT_TRUE(full.domainDetectedServices.has_value());
    ASSERT_EQ(full.domainDetectedServices->integrations.size(), 1u);
    EXPECT_EQ(full.domainDetectedServices->integrations[0].key, "stripe");
    EXPECT_EQ(full.domainDetectedServices->integrations[0].category, "Developer & Cloud");
    ASSERT_EQ(full.domainDetectedServices->services.size(), 2u);
    EXPECT_EQ(full.domainDetectedServices->services[1].name, "Zendesk");
    EXPECT_NE(full.toString().find("domainDetectedServices=ZBDomainDetectedServices{"), std::string::npos);
    EXPECT_NE(full.toString().find("key='microsoft_365'"), std::string::npos);
    ZBValidateResponse changed = full;
    changed.domainDetectedServices->services[0].key = "other";
    EXPECT_NE(full, changed);
    changed.domainDetectedServices.reset();
    EXPECT_NE(full, changed);

    ZBValidateResponse empty = parse(R"(,"domain_detected_services":{"integrations":[],"services":[]})");
    ASSERT_TRUE(empty.domainDetectedServices.has_value());
    EXPECT_TRUE(empty.domainDetectedServices->integrations.empty());
    EXPECT_TRUE(empty.domainDetectedServices->services.empty());

    ZBValidateResponse nulled = parse(R"(,"domain_detected_services":null)");
    EXPECT_FALSE(nulled.domainDetectedServices.has_value());
    EXPECT_NE(nulled.toString().find("domainDetectedServices=null"), std::string::npos);
    EXPECT_FALSE(parse("").domainDetectedServices.has_value());

    // Batch rows share the model.
    ZBValidateBatchResponse batch = ZBValidateBatchResponse::from_json(json::parse(
        R"({"email_batch":[)" + head + R"(,"domain_detected_services":{"integrations":[],"services":[{"name":"Zendesk","key":"zendesk","category":"Email & Messaging"}]}}],"errors":[]})"));
    ASSERT_EQ(batch.emailBatch.size(), 1u);
    ASSERT_TRUE(batch.emailBatch[0].domainDetectedServices.has_value());
    EXPECT_EQ(batch.emailBatch[0].domainDetectedServices->services.size(), 1u);

    // Wrong types, at every level, are rejected.
    for (const char* bad : {
             R"(,"domain_detected_services":"x")", R"(,"domain_detected_services":[])",
             R"(,"domain_detected_services":1)", R"(,"domain_detected_services":{"integrations":{}})",
             R"(,"domain_detected_services":{"services":"x"})",
             R"(,"domain_detected_services":{"services":[1]})",
             R"(,"domain_detected_services":{"integrations":["x"]})",
             R"(,"domain_detected_services":{"services":[{"name":1}]})",
             R"(,"domain_detected_services":{"integrations":[{"key":true}]})",
             R"(,"domain_detected_services":{"services":[{"category":[]}]})"}) {
        EXPECT_THROW(parse(bad), ZBJsonFieldTypeError) << bad;
    }
}

TEST(OfflineApi, CallbackUrlWithoutGreylistProcessingSendsNoRequest) {
    FakeApi api;
    OfflineClient client(api, "parity-key");

    ZBValidateOptions lonely;
    lonely.callbackUrl = std::string("https://example.com/cb");
    bool rejected = false;
    client.validate("a@example.com", "", lonely, [&](ZBValidateResponse) { FAIL() << "success"; },
                    [&](ZBErrorResponse error) {
                        rejected = true;
                        EXPECT_NE(error.toString().find("greylist_processing"), std::string::npos);
                    });
    EXPECT_TRUE(rejected);

    ZBValidateOptions blank;
    blank.greylistProcessing = true;
    blank.callbackUrl = std::string("   ");
    rejected = false;
    client.validate("a@example.com", "", blank, [&](ZBValidateResponse) { FAIL() << "success"; },
                    [&](ZBErrorResponse error) {
                        rejected = true;
                        EXPECT_NE(error.toString().find("callback_url"), std::string::npos);
                    });
    EXPECT_TRUE(rejected);
    EXPECT_EQ(api.size(), 0u);
}

TEST(OfflineApi, InboxPlacementUsesItsOwnHostAndCamelCaseJson) {
    FakeApi api;
    OfflineClient client(api, "ipt-key");

    client.getInboxPlacementProviders([&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto providers = onlyRequest(api);
    EXPECT_EQ(providers.method, "GET");
    EXPECT_EQ(providers.path, "/api/ipt/providers");
    // LIVE: the Inbox Placement Tester authenticates with a Bearer header, and
    // the key must not reach the query string, where it would be logged.
    EXPECT_EQ(providers.authorization, "Bearer ipt-key");
    EXPECT_EQ(providers.url.find("api_key"), std::string::npos);

    api.clear();
    client.getInboxPlacementTestTypes([&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).path, "/api/ipt/test-types");

    api.clear();
    client.createInboxPlacementTest("basic", CreateInboxPlacementTestOptions{}, [&](std::string) {},
                                    [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto created = onlyRequest(api);
    EXPECT_EQ(created.method, "POST");
    EXPECT_EQ(created.path, "/api/ipt/test");
    EXPECT_EQ(created.body, "{\"name\":\"basic\"}");

    api.clear();
    CreateInboxPlacementTestOptions full;
    full.testType = 1;
    full.senderEmail = std::string("from@example.com");
    full.webhookUrl = std::string("https://example.com/hook");
    client.createInboxPlacementTest("full", full, [&](std::string) {},
                                    [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto body = onlyRequest(api).body;
    EXPECT_NE(body.find("\"testType\":1"), std::string::npos);
    EXPECT_NE(body.find("\"senderEmail\":\"from@example.com\""), std::string::npos);
    EXPECT_NE(body.find("\"webhookUrl\""), std::string::npos);

    api.clear();
    client.getInboxPlacementTest("a b/c", [&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_NE(onlyRequest(api).url.find("/api/ipt/test/a%20b%2Fc"), std::string::npos);

    api.clear();
    client.deleteInboxPlacementTest("t1", [&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).method, "DELETE");

    api.clear();
    client.setInboxPlacementWebhook("https://example.com/hook", [&](std::string) {},
                                    [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto webhook = onlyRequest(api);
    EXPECT_EQ(webhook.method, "PUT");
    EXPECT_NE(webhook.body.find("\"webhookUrl\""), std::string::npos);
}

TEST(OfflineApi, InboxPlacementListSendsOnlyTheFiltersThatAreSet) {
    FakeApi api;
    OfflineClient client(api, "ipt-key");

    client.listInboxPlacementTests(ListInboxPlacementTestsOptions{}, [&](std::string) {},
                                   [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto bare = onlyRequest(api);
    EXPECT_EQ(bare.url.find("status="), std::string::npos);
    EXPECT_EQ(bare.url.find("page="), std::string::npos);

    api.clear();
    ListInboxPlacementTestsOptions filters;
    filters.status = std::string("finished");
    filters.createdAfter = std::string("2026-01-01");
    filters.page = 2;
    filters.pageSize = 50;
    client.listInboxPlacementTests(filters, [&](std::string) {},
                                   [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    auto url = onlyRequest(api).url;
    EXPECT_NE(url.find("status=finished"), std::string::npos);
    EXPECT_NE(url.find("createdAfter=2026-01-01"), std::string::npos);
    EXPECT_NE(url.find("page=2"), std::string::npos);
    EXPECT_NE(url.find("page_size=50"), std::string::npos);
}

TEST(OfflineApi, InboxPlacementRejectsInvalidArgumentsBeforeRequest) {
    FakeApi api;
    OfflineClient client(api, "ipt-key");
    auto expectRejected = [&](auto call) {
        bool rejected = false;
        call([&](std::string) { FAIL() << "success"; }, [&](ZBErrorResponse) { rejected = true; });
        EXPECT_TRUE(rejected);
    };

    expectRejected([&](auto ok, auto err) { client.createInboxPlacementTest("", {}, ok, err); });
    expectRejected([&](auto ok, auto err) { client.createInboxPlacementTest(std::string(65, 'x'), {}, ok, err); });
    expectRejected([&](auto ok, auto err) {
        CreateInboxPlacementTestOptions bad; bad.testType = 4;
        client.createInboxPlacementTest("t", bad, ok, err);
    });
    expectRejected([&](auto ok, auto err) {
        CreateInboxPlacementTestOptions bad; bad.testType = 1;
        client.createInboxPlacementTest("t", bad, ok, err);
    });
    expectRejected([&](auto ok, auto err) {
        CreateInboxPlacementTestOptions bad;
        bad.providers = std::vector<InboxPlacementProviderSelection>{{1, 0}};
        client.createInboxPlacementTest("t", bad, ok, err);
    });
    expectRejected([&](auto ok, auto err) {
        ListInboxPlacementTestsOptions bad; bad.status = std::string("queued");
        client.listInboxPlacementTests(bad, ok, err);
    });
    expectRejected([&](auto ok, auto err) {
        ListInboxPlacementTestsOptions bad; bad.pageSize = 101;
        client.listInboxPlacementTests(bad, ok, err);
    });
    expectRejected([&](auto ok, auto err) { client.getInboxPlacementTest("  ", ok, err); });
    expectRejected([&](auto ok, auto err) { client.deleteInboxPlacementTest("", ok, err); });
    expectRejected([&](auto ok, auto err) { client.setInboxPlacementWebhook("  ", ok, err); });
    EXPECT_EQ(api.size(), 0u);
}

TEST(OfflineApi, InboxPlacementDetailErrorBecomesTheMessage) {
    FakeApi api;
    OfflineClient client(api, "ipt-detail-key");

    bool rejected = false;
    client.getInboxPlacementProviders([&](std::string) { FAIL() << "success"; }, [&](ZBErrorResponse error) {
        rejected = true;
        EXPECT_NE(error.toString().find("Inbox placement test not found"), std::string::npos);
        EXPECT_LT(error.toString().size(), 500u);
    });
    EXPECT_TRUE(rejected);
}

TEST(OfflineApi, SuccessFalseOnAnHttp200IsAnError) {
    FakeApi api;
    OfflineClient client(api, "success-false-key");

    // LIVE: the API answers an unknown file id with an HTTP 200 whose body
    // says success: false.
    bool rejected = false;
    client.fileStatus("0d1b7a4e-1111-2222-3333-444455556666",
        [&](ZBFileStatusResponse) { FAIL() << "success"; },
        [&](ZBErrorResponse error) {
            rejected = true;
            EXPECT_EQ(error.statusCode, 200);
            EXPECT_NE(error.toString().find("File cannot be found."), std::string::npos);
            EXPECT_LT(error.toString().size(), 500u);
        });
    EXPECT_TRUE(rejected);
}

TEST(OfflineApi, ListEvaluatorUsesItsOwnBaseUrlAndEncodesFileId) {
    FakeApi api;
    OfflineClient client(api, "le-key");

    client.getListEvaluatorResult("a b/c", [&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_NE(onlyRequest(api).url.find("/v2/listevaluator/a%20b%2Fc/"), std::string::npos);

    api.clear();
    client.setListEvaluatorBaseUrl("https://example.com/custom/listevaluator");
    client.getListEvaluatorResult("fid", [&](std::string) {}, [&](ZBErrorResponse e) { FAIL() << e.toString(); });
    EXPECT_NE(onlyRequest(api).url.find("/custom/listevaluator/fid/"), std::string::npos);
}

TEST(OfflineApi, FindEmailResponseToStringEndsWithAClosingQuote) {
    ZBFindEmailResponse response;
    response.email = "a@example.com";
    response.failureReason = "none";
    // 2.2.0 and earlier streamed the multi-character constant '" }', which
    // prints as a number, so the text ended with digits instead of " }.
    EXPECT_EQ(response.toString(),
        "ZBFindEmailResponse{ email=\"a@example.com\", emailConfidence=\"\", domain=\"\", "
        "companyName=\"\", didYouMean=\"\", failureReason=\"none\" }");
}

namespace {

/// Stands for a bug in the caller's own callback.
struct CallerBug : std::runtime_error {
    using std::runtime_error::runtime_error;
};

}  // namespace

TEST(OfflineApi, AnExceptionFromTheSuccessCallbackReachesTheCaller) {
    FakeApi api;
    OfflineClient client(api, "callback-key");
    int errors = 0;
    auto onError = [&](ZBErrorResponse error) { ++errors; ADD_FAILURE() << error.toString(); };
    auto buggy = [](auto) { throw CallerBug("bug in the success callback"); };
    const std::string path = "../test/downloads/offline-callback.csv";

    ZBValidateOptions post;
    post.usePost = true;
    EXPECT_THROW(client.getCredits(buggy, onError), CallerBug);
    EXPECT_THROW(client.validate("a@example.com", "", buggy, onError), CallerBug);
    EXPECT_THROW(client.validate("a@example.com", "", post, buggy, onError), CallerBug);
    EXPECT_THROW(client.validateBatch({{"a@example.com", ""}}, buggy, onError), CallerBug);
    EXPECT_THROW(client.scoreEmailPost("a@example.com", buggy, onError), CallerBug);
    EXPECT_THROW(client.sendFile(kCsv, 1, SendFileOptions{}, buggy, onError), CallerBug);
    EXPECT_THROW(client.getFile("fid", path, buggy, onError), CallerBug);
    EXPECT_THROW(client.emailFinderGetFile("fid", path, buggy, onError), CallerBug);
    EXPECT_THROW(client.sendDomainSearchFile(kCsv, 1, nullptr, buggy, onError), CallerBug);
    EXPECT_THROW(client.listFilters(false, buggy, onError), CallerBug);
    EXPECT_THROW(client.listS3files(std::nullopt, std::nullopt, buggy, onError), CallerBug);
    EXPECT_THROW(client.getInboxPlacementProviders(buggy, onError), CallerBug);
    // The error callback is not called on top of the success callback.
    EXPECT_EQ(errors, 0);
    std::filesystem::remove(path);
}

TEST(OfflineApi, AnExceptionFromTheErrorCallbackReachesTheCallerAfterOneCall) {
    FakeApi api;
    OfflineClient client(api, "success-false-key");
    int errors = 0;
    auto buggy = [&](ZBErrorResponse) {
        ++errors;
        throw CallerBug("bug in the error callback");
    };
    EXPECT_THROW(client.fileStatus("fid", [](ZBFileStatusResponse) { ADD_FAILURE() << "success"; }, buggy),
        CallerBug);
    EXPECT_THROW(client.validate("a@example.com", "", [](ZBValidateResponse) { ADD_FAILURE() << "success"; }, buggy),
        CallerBug);
    // Each call reported its error once, and was not re-reported as an
    // "unexpected JSON response" when the callback threw.
    EXPECT_EQ(errors, 2);
}

TEST(OfflineApi, ATransportFailureStillGoesToTheErrorCallback) {
    FakeApi api;
    OfflineClient client(api, "transport-throw-key");
    int errors = 0;
    auto onError = [&](ZBErrorResponse error) {
        ++errors;
        EXPECT_FALSE(error.errors.empty());
    };
    ZBValidateOptions post;
    post.usePost = true;
    const std::string path = "../test/downloads/offline-transport.csv";
    EXPECT_NO_THROW(client.getCredits([](ZBCreditsResponse) { ADD_FAILURE() << "success"; }, onError));
    EXPECT_NO_THROW(client.validate("a@example.com", "", post,
        [](ZBValidateResponse) { ADD_FAILURE() << "success"; }, onError));
    EXPECT_NO_THROW(client.getFile("fid", path, [](ZBGetFileResponse) { ADD_FAILURE() << "success"; }, onError));
    EXPECT_NO_THROW(client.emailFinderGetFile("fid", path,
        [](ZBGetFileResponse) { ADD_FAILURE() << "success"; }, onError));
    EXPECT_NO_THROW(client.listFilters(false, [](std::string) { ADD_FAILURE() << "success"; }, onError));
    EXPECT_EQ(errors, 5);
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(OfflineApi, DomainFormatToStringNamesItsOwnClass) {
    ZBDomainFormat format;
    format.format = "first.last";
    format.confidence = "high";
    // It printed "ZBDomainSearchResponse{", the name of the class that holds it.
    EXPECT_EQ(format.toString(), "ZBDomainFormat{ confidence=\"high\", format=\"first.last\"}");

    ZBDomainSearchResponse response;
    response.otherDomainFormats.push_back(format);
    EXPECT_NE(response.toString().find("otherDomainFormats=[ZBDomainFormat{ "), std::string::npos)
        << response.toString();
}

TEST(OfflineApi, GetFileSavesTheFileWithoutASuccessCallback) {
    FakeApi api;
    OfflineClient client(api, "no-callback");
    const std::string path = "../test/downloads/offline-no-callback.csv";
    const std::string scoringPath = "../test/downloads/offline-no-callback-scoring.csv";
    std::filesystem::remove(path);
    std::filesystem::remove(scoringPath);
    int errors = 0;
    auto onError = [&](ZBErrorResponse error) { ++errors; ADD_FAILURE() << error.toString(); };

    client.getFile("fid", path, nullptr, onError);
    client.scoringGetFile("fid", scoringPath, nullptr, onError);

    EXPECT_EQ(errors, 0);
    for (const auto& saved : {path, scoringPath}) {
        std::ifstream in(saved, std::ios::binary);
        ASSERT_TRUE(in.good()) << saved << " was not written";
        std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        EXPECT_EQ(body, "email\nno-callback@example.com\n");
        in.close();
        std::filesystem::remove(saved);
    }
}

namespace {

/** A client on the real RequestHandler, for the tests that need a socket. */
class NetworkClient : public ZeroBounce {
public:
    explicit NetworkClient(const std::string& key) { initialize(key); }
};

std::filesystem::path freshTempDir(const std::string& name) {
    auto dir = std::filesystem::temp_directory_path() /
        ("zb-cpp-" + name + "-" + std::to_string(std::random_device{}()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

}  // namespace

TEST(OfflineApi, AGetFileTransportFailureIsAnErrorAndWritesNoFile) {
    // Nothing listens on port 1, so the connection is refused: HTTP status 0.
    NetworkClient client("transport-key");
    client.setBulkApiRootUrl("https://127.0.0.1:1");
    client.setBulkApiBaseUrl("https://127.0.0.1:1/v2");
    client.setBulkApiScoringBaseUrl("https://127.0.0.1:1/v2/scoring");
    const auto dir = freshTempDir("refused");
    int errors = 0;
    auto onError = [&](ZBErrorResponse error) {
        ++errors;
        EXPECT_EQ(error.statusCode, 0);
        ASSERT_FALSE(error.errors.empty());
        EXPECT_NE(error.errors.front().find("Could not reach ZeroBounce"), std::string::npos)
            << error.errors.front();
        EXPECT_EQ(error.toString().find("transport-key"), std::string::npos);
    };
    auto succeeded = [](ZBGetFileResponse) { ADD_FAILURE() << "success on a refused connection"; };
    client.getFile("fid", (dir / "a.csv").string(), succeeded, onError);
    client.scoringGetFile("fid", (dir / "b.csv").string(), succeeded, onError);
    client.emailFinderGetFile("fid", (dir / "c.csv").string(), succeeded, onError);
    client.domainSearchGetFile("fid", (dir / "d.csv").string(), succeeded, onError);
    EXPECT_EQ(errors, 4);
    for (const char* name : {"a.csv", "b.csv", "c.csv", "d.csv"}) {
        EXPECT_FALSE(std::filesystem::exists(dir / name)) << name << " was written";
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, AGetFileThatCannotBeWrittenIsAnError) {
    FakeApi api;
    OfflineClient client(api, "unwritable");
    const auto dir = freshTempDir("unwritable");
    // A regular file used as a directory: nothing can be created under it,
    // whoever runs the test (root included).
    const auto blocker = dir / "not-a-directory";
    std::ofstream(blocker) << "x";
    const std::string underAFile = (blocker / "out.csv").string();
    // A file name longer than any file system allows, in a directory that exists.
    const std::string tooLong = (dir / (std::string(300, 'x') + ".csv")).string();

    for (const std::string& path : {underAFile, tooLong}) {
        int errors = 0;
        auto onError = [&](ZBErrorResponse error) {
            ++errors;
            EXPECT_FALSE(error.errors.empty());
        };
        auto succeeded = [&](ZBGetFileResponse) { ADD_FAILURE() << "success for " << path.substr(0, 80); };
        client.getFile("fid", path, succeeded, onError);
        client.scoringGetFile("fid", path, succeeded, onError);
        client.emailFinderGetFile("fid", path, succeeded, onError);
        client.domainSearchGetFile("fid", path, succeeded, onError);
        EXPECT_EQ(errors, 4) << path.substr(0, 80);
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, GetFileSavesToABareFileName) {
    FakeApi api;
    OfflineClient client(api, "bare-name");
    const std::string name = "zb-bare-name-" + std::to_string(std::random_device{}()) + ".csv";
    int saved = 0;
    auto onError = [&](ZBErrorResponse error) { ADD_FAILURE() << error.toString(); };
    client.getFile("fid", name, [&](ZBGetFileResponse) { ++saved; }, onError);
    EXPECT_EQ(saved, 1);
    EXPECT_TRUE(std::filesystem::exists(name));
    std::filesystem::remove(name);
    client.emailFinderGetFile("fid", name, [&](ZBGetFileResponse) { ++saved; }, onError);
    EXPECT_EQ(saved, 2);
    EXPECT_TRUE(std::filesystem::exists(name));
    std::filesystem::remove(name);
}

TEST(OfflineApi, ADirtyKeyIsRejectedAndNeverSent) {
    FakeApi api;
    for (const std::string& dirty : {std::string(" padded"), std::string("trailing\n"), std::string("in\x01side")}) {
        OfflineClient client(api, "clean-key");
        // Re-initialising with a rejected key does not quietly keep the old one.
        client.initialize(dirty);
        int errors = 0;
        auto onError = [&](ZBErrorResponse error) {
            ++errors;
            EXPECT_EQ(error.toString().find(dirty), std::string::npos);
            EXPECT_NE(error.toString().find("surrounding whitespace or control characters"), std::string::npos)
                << error.toString();
        };
        client.getCredits([](ZBCreditsResponse) { ADD_FAILURE() << "success"; }, onError);
        client.validate("a@example.com", "", [](ZBValidateResponse) { ADD_FAILURE() << "success"; }, onError);
        client.listFilters(false, [](std::string) { ADD_FAILURE() << "success"; }, onError);
        client.getInboxPlacementProviders([](std::string) { ADD_FAILURE() << "success"; }, onError);
        client.initialize(dirty, ZBApiURL::Default);
        client.getCredits([](ZBCreditsResponse) { ADD_FAILURE() << "success"; }, onError);
        EXPECT_EQ(errors, 5);
        EXPECT_EQ(api.size(), 0u) << "a request was sent";
        api.clear();
    }
}

TEST(OfflineApi, BaseUrlSettersStripTrailingSlashes) {
    FakeApi api;
    OfflineClient client(api, "slash-key");
    auto fail = [&](ZBErrorResponse e) { FAIL() << e.toString(); };
    client.setBulkApiRootUrl("https://bulk.test.example//");
    client.setBulkApiBaseUrl("https://bulk.test.example/v2/");
    client.setBulkApiScoringBaseUrl("https://bulk.test.example/v2/scoring/");
    client.setListEvaluatorBaseUrl("https://bulk.test.example/le/");
    client.setInboxPlacementBaseUrl("https://bulk.test.example/ipt/");

    client.fileStatus("fid", [&](ZBFileStatusResponse) {}, fail);
    EXPECT_EQ(parseUrl(onlyRequest(api).url).path, "/v2/filestatus");
    api.clear();
    client.scoringFileStatus("fid", [&](ZBFileStatusResponse) {}, fail);
    EXPECT_EQ(parseUrl(onlyRequest(api).url).path, "/v2/scoring/filestatus");
    api.clear();
    client.emailFinderFileStatus("fid", [&](ZBFileStatusResponse) {}, fail);
    EXPECT_EQ(parseUrl(onlyRequest(api).url).path, "/email-finder/filestatus");
    api.clear();
    client.getListEvaluatorResult("fid", [&](std::string) {}, fail);
    EXPECT_EQ(parseUrl(onlyRequest(api).url).path, "/le/fid/");
    api.clear();
    client.getInboxPlacementProviders([&](std::string) {}, fail);
    EXPECT_EQ(onlyRequest(api).url, "https://bulk.test.example/ipt/providers");
}

namespace {

/** Answers every request with one scripted HTTP 200 response. */
class ScriptedApi : public BaseRequestHandler {
public:
    std::string body;
    std::string contentType;
    long status = 200;

protected:
    cpr::Response reply() const {
        cpr::Response response;
        response.status_code = status;
        response.text = body;
        response.header["Content-Type"] = contentType;
        return response;
    }
    cpr::Response doGet(const cpr::Url&) override { return reply(); }
    cpr::Response doGet(const cpr::Url&, const cpr::Header&) override { return reply(); }
    cpr::Response doGetWithParameters(const cpr::Url&, const cpr::Parameters&) override { return reply(); }
    cpr::Response doPost(const cpr::Url&, const cpr::Header&, const cpr::Body&) override { return reply(); }
    cpr::Response doPost(const cpr::Url&, const cpr::Header&, const cpr::Multipart&) override { return reply(); }
};

class ScriptedClient : public ZeroBounce {
public:
    explicit ScriptedClient(ScriptedApi& api) {
        initialize("scripted-key");
        requestHandler = &api;
    }
};

}  // namespace

TEST(OfflineApi, AJsonObjectInPlaceOfAFileIsAnErrorWhateverItsKeysOrContentType) {
    // LIVE: an invalid key answers getfile-style calls with {"Message": ...}
    // or {"Error": ...} on an HTTP 200. Any JSON object is the API saying why
    // there is no file, with a JSON content type or not; the email finder and
    // domain search downloads used to check neither.
    ScriptedApi api;
    ScriptedClient client(api);
    const auto dir = freshTempDir("json-body");
    for (const char* body : {R"({"Message":"File not found"})", R"({"Error":"Invalid API key"})",
                             R"( {"error":"x"})", R"({"file_id":"x"})"}) {
        for (const char* type : {"text/csv", "application/json", "application/octet-stream"}) {
            api.body = body;
            api.contentType = type;
            int errors = 0;
            auto onError = [&](ZBErrorResponse error) {
                ++errors;
                EXPECT_EQ(error.statusCode, 200) << body << " " << type;
            };
            auto saved = [&](ZBGetFileResponse) { ADD_FAILURE() << body << " " << type << " was saved"; };
            const std::string path = (dir / "out.csv").string();
            client.getFile("fid", path, saved, onError);
            client.scoringGetFile("fid", path, saved, onError);
            client.emailFinderGetFile("fid", path, saved, onError);
            client.domainSearchGetFile("fid", path, saved, onError);
            EXPECT_EQ(errors, 4) << body << " " << type;
            EXPECT_FALSE(std::filesystem::exists(path)) << body << " " << type;
        }
    }
    // Its message is the API's.
    api.body = R"({"Message":"File not found"})";
    api.contentType = "text/csv";
    std::string message;
    client.getFile("fid", (dir / "out.csv").string(), nullptr,
                   [&](ZBErrorResponse error) { message = error.errors.empty() ? "" : error.errors.front(); });
    EXPECT_EQ(message, "File not found");
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError(R"({"Error":"Invalid API key"})"));
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, AnEmptyBodyInPlaceOfAFileIsAnError) {
    // An empty 200 is not an empty file: every download reports it as an
    // error with the status and writes nothing, whatever the content type.
    ScriptedApi api;
    ScriptedClient client(api);
    const auto dir = freshTempDir("empty-download");
    api.body = "";
    for (const char* type : {"text/csv", "application/octet-stream", ""}) {
        api.contentType = type;
        int errors = 0;
        auto onError = [&](ZBErrorResponse error) {
            ++errors;
            EXPECT_EQ(error.statusCode, 200) << type;
        };
        auto saved = [&](ZBGetFileResponse) { ADD_FAILURE() << "empty body under " << type << " was saved"; };
        const std::string path = (dir / "out.csv").string();
        client.getFile("fid", path, saved, onError);
        client.scoringGetFile("fid", path, saved, onError);
        client.emailFinderGetFile("fid", path, saved, onError);
        client.domainSearchGetFile("fid", path, saved, onError);
        EXPECT_EQ(errors, 4) << type;
        EXPECT_FALSE(std::filesystem::exists(path)) << type;
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, SendFileAlwaysSendsRemoveDuplicate) {
    // remove_duplicate goes out with the caller's value, true by default, as
    // in 3.0.x: an explicit false is never dropped.
    for (bool scoring : {false, true}) {
        FakeApi api;
        OfflineClient client(api, "file-key");
        auto send = [&](const SendFileOptions& options) {
            auto ok = [](ZBSendFileResponse) {};
            auto err = [](ZBErrorResponse error) { FAIL() << error.toString(); };
            if (scoring) {
                client.scoringSendFile(kCsv, 1, options, ok, err);
            } else {
                client.sendFile(kCsv, 1, options, ok, err);
            }
            auto request = onlyRequest(api);
            api.clear();
            return request;
        };
        SendFileOptions options;
        auto request = send(options);
        EXPECT_EQ(request.fields["remove_duplicate"], "true") << scoring;
        EXPECT_EQ(request.fields["has_header_row"], "true") << scoring;
        for (bool value : {false, true}) {
            options.removeDuplicate = value;
            request = send(options);
            EXPECT_EQ(request.fields["remove_duplicate"], value ? "true" : "false") << scoring;
        }
    }
}

// SendFileOptions keeps the 3.0.1 shape: removeDuplicate is a plain bool
// (reading it into a bool and taking a bool pointer compile), and an
// aggregate initialiser written for 3.0.1 compiles and sends the
// removeDuplicate it holds, as 3.0.1 did.
static_assert(std::is_same_v<decltype(SendFileOptions::removeDuplicate), bool>,
              "removeDuplicate must stay a bool");

TEST(OfflineApi, SendFileOptionsStaySourceCompatible) {
    SendFileOptions options;
    bool b = options.removeDuplicate;
    bool* p = &options.removeDuplicate;
    EXPECT_TRUE(b);
    *p = false;
    EXPECT_FALSE(options.removeDuplicate);
    SendFileOptions positional{"", 0, 0, 0, 0, true, false, false, false};
    EXPECT_FALSE(positional.removeDuplicate);

    FakeApi api;
    OfflineClient client(api, "file-key");
    client.sendFile(
        kCsv, 1, positional, [](ZBSendFileResponse) {},
        [](ZBErrorResponse error) { FAIL() << error.toString(); });
    EXPECT_EQ(onlyRequest(api).fields["remove_duplicate"], "false");
}

#ifndef _WIN32

TEST(OfflineApi, AShortWriteIsAnErrorAndLeavesNoPartialFile) {
    // A file size limit stops the write part-way (as a full disk would): the
    // download is an error and the truncated file is removed.
    FakeApi api;
    OfflineClient client(api, "short-write-key");
    const auto dir = freshTempDir("short-write");
    const std::vector<std::pair<std::string, std::function<void(const std::string&, OnErrorCallback)>>> downloads{
        {"getFile", [&](const std::string& p, OnErrorCallback e) { client.getFile("fid", p, nullptr, e); }},
        {"scoringGetFile", [&](const std::string& p, OnErrorCallback e) { client.scoringGetFile("fid", p, nullptr, e); }},
        {"emailFinderGetFile", [&](const std::string& p, OnErrorCallback e) {
            client.emailFinderGetFile("fid", p, nullptr, e);
        }},
        {"domainSearchGetFile", [&](const std::string& p, OnErrorCallback e) {
            client.domainSearchGetFile("fid", p, nullptr, e);
        }},
    };
    struct Outcome {
        int errors = 0;
        std::string message;
        bool exists = false;
    };
    std::vector<Outcome> outcomes(downloads.size());

    rlimit saved{};
    ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &saved), 0);
    auto previous = std::signal(SIGXFSZ, SIG_IGN);
    rlimit tight = saved;
    tight.rlim_cur = 8;  // the body is "email\nshort-write-key@example.com\n"
    ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &tight), 0);
    // Nothing is printed until the limit is lifted again: a test log that is a
    // file is under the same limit.
    for (size_t i = 0; i < downloads.size(); ++i) {
        const std::string path = (dir / (downloads[i].first + ".csv")).string();
        downloads[i].second(path, [&, i](ZBErrorResponse error) {
            outcomes[i].errors++;
            outcomes[i].message = error.errors.empty() ? "" : error.errors.front();
        });
        outcomes[i].exists = std::filesystem::exists(path);
    }
    ::setrlimit(RLIMIT_FSIZE, &saved);
    std::signal(SIGXFSZ, previous);

    for (size_t i = 0; i < downloads.size(); ++i) {
        EXPECT_EQ(outcomes[i].errors, 1) << downloads[i].first;
        EXPECT_NE(outcomes[i].message.find("Could not write"), std::string::npos)
            << downloads[i].first << ": " << outcomes[i].message;
        EXPECT_FALSE(outcomes[i].exists) << downloads[i].first << " left a truncated file";
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, AFailedWriteKeepsTheFileAlreadyAtThePath) {
    // D4: the downloads opened the target with trunc and removed it after a
    // short write, so a file size limit (or a full disk) destroyed a result
    // that was already there. They now write beside it and move the file
    // into place only when complete.
    FakeApi api;
    OfflineClient client(api, "keep-existing-key");
    const auto dir = freshTempDir("keep-existing");
    const std::vector<std::pair<std::string, std::function<void(const std::string&, OnErrorCallback)>>> downloads{
        {"getFile", [&](const std::string& p, OnErrorCallback e) { client.getFile("fid", p, nullptr, e); }},
        {"scoringGetFile", [&](const std::string& p, OnErrorCallback e) { client.scoringGetFile("fid", p, nullptr, e); }},
        {"emailFinderGetFile", [&](const std::string& p, OnErrorCallback e) {
            client.emailFinderGetFile("fid", p, nullptr, e);
        }},
        {"domainSearchGetFile", [&](const std::string& p, OnErrorCallback e) {
            client.domainSearchGetFile("fid", p, nullptr, e);
        }},
    };
    auto readAll = [](const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    auto countEntries = [&]() {
        return std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator{});
    };
    const auto path = dir / "result.csv";
    struct Outcome {
        int errors = 0;
        std::string kept;
        long entries = 0;
    };
    std::vector<Outcome> outcomes(downloads.size());

    rlimit saved{};
    ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &saved), 0);
    auto previous = std::signal(SIGXFSZ, SIG_IGN);
    rlimit tight = saved;
    tight.rlim_cur = 8;
    for (size_t i = 0; i < downloads.size(); ++i) {
        { std::ofstream(path, std::ios::binary) << "OLD"; }
        ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &tight), 0);
        downloads[i].second(path.string(), [&, i](ZBErrorResponse) { outcomes[i].errors++; });
        ::setrlimit(RLIMIT_FSIZE, &saved);
        outcomes[i].kept = readAll(path);
        outcomes[i].entries = static_cast<long>(countEntries());
    }
    std::signal(SIGXFSZ, previous);

    for (size_t i = 0; i < downloads.size(); ++i) {
        EXPECT_EQ(outcomes[i].errors, 1) << downloads[i].first;
        EXPECT_EQ(outcomes[i].kept, "OLD") << downloads[i].first << " destroyed the file already there";
        EXPECT_EQ(outcomes[i].entries, 1) << downloads[i].first << " left a partial file beside it";
    }
    // Without the limit each download replaces the old file.
    for (size_t i = 0; i < downloads.size(); ++i) {
        { std::ofstream(path, std::ios::binary) << "OLD"; }
        downloads[i].second(path.string(), [&](ZBErrorResponse error) { ADD_FAILURE() << error.toString(); });
        EXPECT_NE(readAll(path), "OLD") << downloads[i].first;
        EXPECT_EQ(countEntries(), 1) << downloads[i].first;
    }
    std::filesystem::remove_all(dir);
}
#endif

namespace {

/**
 * Answers every request, PUT and DELETE included, with an HTTP 200 and the
 * body of the call being made. Complete sends the body whole; CutShort
 * promises 500 bytes more than it sends, as a connection closed part-way
 * through does; TimedOut adds libcurl's read-timeout error, its message
 * quoting the request URL with the key in it; NoStatus has the body but
 * status 0, as from a handler that got no HTTP response.
 */
class TruncatingApi : public BaseRequestHandler {
public:
    enum class Mode { Complete, CutShort, TimedOut, NoStatus };
    Mode mode = Mode::Complete;
    std::string body;
    std::string key;

protected:
    cpr::Response reply() const {
        cpr::Response response;
        response.status_code = mode == Mode::NoStatus ? 0 : 200;
        response.text = body;
        const bool isJson = !body.empty() && (body.front() == '{' || body.front() == '[');
        response.header["Content-Type"] = isJson ? "application/json" : "text/csv";
        response.header["Content-Length"] =
            std::to_string(body.size() + (mode == Mode::CutShort ? 500 : 0));
        if (mode == Mode::TimedOut) {
            response.error.code = cpr::ErrorCode::OPERATION_TIMEDOUT;
            response.error.message = "Operation timed out after 120000 milliseconds reading "
                "https://api.zerobounce.net/v2/validate?api_key=" + key;
        }
        return response;
    }
    cpr::Response doGet(const cpr::Url&) override { return reply(); }
    cpr::Response doGet(const cpr::Url&, const cpr::Header&) override { return reply(); }
    cpr::Response doGetWithParameters(const cpr::Url&, const cpr::Parameters&) override { return reply(); }
    cpr::Response doPost(const cpr::Url&, const cpr::Header&, const cpr::Body&) override { return reply(); }
    cpr::Response doPost(const cpr::Url&, const cpr::Header&, const cpr::Multipart&) override { return reply(); }
    cpr::Response doPut(const cpr::Url&, const cpr::Header&, const cpr::Body&) override { return reply(); }
    cpr::Response doDelete(const cpr::Url&, const cpr::Header&) override { return reply(); }
    cpr::Response doDelete(const cpr::Url&, const cpr::Header&, const cpr::Body&) override { return reply(); }
};

class TruncatingClient : public ZeroBounce {
public:
    explicit TruncatingClient(TruncatingApi& api) {
        initialize(api.key);
        requestHandler = &api;
    }
};

/**
 * One call of a public request method. `body` is a complete answer the
 * method accepts as a result; `download` methods write it to `path`.
 */
struct PublicCall {
    std::string name;
    std::string body;
    bool download;
    std::function<void(const std::string& path, std::function<void()> ok, OnErrorCallback err)> run;
};

/**
 * Every public request method of ZeroBounce, overloads included. A name is
 * the method's name, optionally followed by a space and a label for the
 * overload; a label starting with '#' runs an overload already listed with
 * other arguments. EveryPublicRequestMethodIsInTheSweep keeps it complete,
 * overload by overload.
 */
std::vector<PublicCall> everyPublicCall(ZeroBounce& client) {
    using Err = OnErrorCallback;
    using Ok = std::function<void()>;
    // One object every JSON call accepts as a result: the batch call needs
    // its two lists, getCredits its Credits and validate an address and a
    // status (E7).
    const std::string object =
        R"({"success":true,"message":"File Accepted","file_id":"fid","email_batch":[],"errors":[],)"
        R"("Credits":"7","address":"a@example.com","status":"valid"})";
    const std::string csv = "email\nsweep@example.com\n";
    auto call = [](std::string name, std::string body, std::function<void(Ok, Err)> run) {
        return PublicCall{std::move(name), std::move(body), false,
                          [run](const std::string&, Ok ok, Err err) { run(ok, err); }};
    };
    auto download = [&](std::string name, std::function<void(const std::string&, Ok, Err)> run) {
        return PublicCall{std::move(name), csv, true, std::move(run)};
    };
    auto any = [](Ok ok) { return [ok](auto) { ok(); }; };
    std::tm day{};
    day.tm_year = 120;
    day.tm_mday = 1;
    ZBValidateOptions post;
    post.usePost = true;
    SendFileOptions sendOptions;
    GetFileOptions getOptions;
    EmailFinderSendFileOptions finder;
    finder.firstNameColumn = 2;
    BulkFileJobOptions job;
    job.fileName = "f.csv";
    job.returnUrl = "https://example.com/done";
    ValidateS3FileOptions s3;
    s3.fileName = "f.csv";
    s3.returnUrl = "https://example.com/done";
    ScoreS3FileOptions score;
    score.fileName = "f.csv";
    score.returnUrl = "https://example.com/done";
    ZeroBounce& c = client;
    std::vector<PublicCall> calls{
        call("getCredits", object, [&c, any](Ok ok, Err err) { c.getCredits(any(ok), err); }),
        call("getApiUsage", object, [&c, any, day](Ok ok, Err err) { c.getApiUsage(day, day, any(ok), err); }),
        call("validate", object, [&c, any](Ok ok, Err err) { c.validate("a@example.com", "", any(ok), err); }),
        call("validate POST", object, [&c, any, post](Ok ok, Err err) {
            c.validate("a@example.com", "", post, any(ok), err);
        }),
        call("validateBatch", object, [&c, any](Ok ok, Err err) { c.validateBatch({{"a@example.com"}}, any(ok), err); }),
        call("validateBatch options", object, [&c, any](Ok ok, Err err) {
            c.validateBatch({{"a@example.com"}}, ZBValidateOptions{}, any(ok), err);
        }),
        call("getActivityData", object, [&c, any](Ok ok, Err err) { c.getActivityData("a@example.com", any(ok), err); }),
        call("scoreEmail", object, [&c, any](Ok ok, Err err) { c.scoreEmail("a@example.com", any(ok), err); }),
        call("scoreEmailPost", object, [&c, any](Ok ok, Err err) { c.scoreEmailPost("a@example.com", any(ok), err); }),
        call("sendFile", object, [&c, any, sendOptions](Ok ok, Err err) { c.sendFile(kCsv, 1, sendOptions, any(ok), err); }),
        call("fileStatus", object, [&c, any](Ok ok, Err err) { c.fileStatus("fid", any(ok), err); }),
        download("getFile", [&c, any](const std::string& p, Ok ok, Err err) { c.getFile("fid", p, any(ok), err); }),
        download("getFileWithOptions", [&c, any, getOptions](const std::string& p, Ok ok, Err err) {
            c.getFileWithOptions("fid", p, getOptions, any(ok), err);
        }),
        call("deleteFile", object, [&c, any](Ok ok, Err err) { c.deleteFile("fid", any(ok), err); }),
        call("scoringSendFile", object, [&c, any, sendOptions](Ok ok, Err err) {
            c.scoringSendFile(kCsv, 1, sendOptions, any(ok), err);
        }),
        call("scoringFileStatus", object, [&c, any](Ok ok, Err err) { c.scoringFileStatus("fid", any(ok), err); }),
        download("scoringGetFile", [&c, any](const std::string& p, Ok ok, Err err) {
            c.scoringGetFile("fid", p, any(ok), err);
        }),
        download("scoringGetFileWithOptions", [&c, any, getOptions](const std::string& p, Ok ok, Err err) {
            c.scoringGetFileWithOptions("fid", p, getOptions, any(ok), err);
        }),
        call("scoringDeleteFile", object, [&c, any](Ok ok, Err err) { c.scoringDeleteFile("fid", any(ok), err); }),
        call("sendEmailFinderFile", object, [&c, any, finder](Ok ok, Err err) {
            c.sendEmailFinderFile(kCsv, 1, &finder, any(ok), err);
        }),
        call("emailFinderFileStatus", object, [&c, any](Ok ok, Err err) { c.emailFinderFileStatus("fid", any(ok), err); }),
        download("emailFinderGetFile", [&c, any](const std::string& p, Ok ok, Err err) {
            c.emailFinderGetFile("fid", p, any(ok), err);
        }),
        call("emailFinderDeleteFile", object, [&c, any](Ok ok, Err err) { c.emailFinderDeleteFile("fid", any(ok), err); }),
        call("sendDomainSearchFile", object, [&c, any](Ok ok, Err err) {
            c.sendDomainSearchFile(kCsv, 1, nullptr, any(ok), err);
        }),
        call("domainSearchFileStatus", object, [&c, any](Ok ok, Err err) { c.domainSearchFileStatus("fid", any(ok), err); }),
        download("domainSearchGetFile", [&c, any](const std::string& p, Ok ok, Err err) {
            c.domainSearchGetFile("fid", p, any(ok), err);
        }),
        call("domainSearchDeleteFile", object, [&c, any](Ok ok, Err err) { c.domainSearchDeleteFile("fid", any(ok), err); }),
        call("sendListEvaluatorFile", object, [&c, any](Ok ok, Err err) { c.sendListEvaluatorFile(kCsv, 1, any(ok), err); }),
        call("getListEvaluatorResult", object, [&c, any](Ok ok, Err err) { c.getListEvaluatorResult("fid", any(ok), err); }),
        call("sendEvaluatedFile", object, [&c, any](Ok ok, Err err) { c.sendEvaluatedFile("fid", any(ok), err); }),
        call("addFilter", object, [&c, any](Ok ok, Err err) { c.addFilter("allow", "domain", "example.com", any(ok), err); }),
        call("listFilters", object, [&c, any](Ok ok, Err err) { c.listFilters(false, any(ok), err); }),
        call("listFilters #POST", object, [&c, any](Ok ok, Err err) { c.listFilters(true, any(ok), err); }),
        call("deleteFilter", object, [&c, any](Ok ok, Err err) {
            c.deleteFilter("allow", "domain", "example.com", any(ok), err);
        }),
        call("validateS3File", object, [&c, any, s3](Ok ok, Err err) { c.validateS3File(s3, any(ok), err); }),
        call("scoreS3File", object, [&c, any, score](Ok ok, Err err) { c.scoreS3File(score, any(ok), err); }),
        call("exportS3File", object, [&c, any](Ok ok, Err err) { c.exportS3File("fid", std::nullopt, any(ok), err); }),
        call("listS3files", "[]", [&c, any](Ok ok, Err err) { c.listS3files(std::nullopt, std::nullopt, any(ok), err); }),
        call("emailFinderS3File", object, [&c, any, job](Ok ok, Err err) { c.emailFinderS3File(job, any(ok), err); }),
        call("domainSearchS3File", object, [&c, any, job](Ok ok, Err err) { c.domainSearchS3File(job, any(ok), err); }),
        call("validateSFTPFile", object, [&c, any, job](Ok ok, Err err) { c.validateSFTPFile(job, any(ok), err); }),
        call("scoreSFTPFile", object, [&c, any, job](Ok ok, Err err) { c.scoreSFTPFile(job, any(ok), err); }),
        call("emailFinderSFTPFile", object, [&c, any, job](Ok ok, Err err) { c.emailFinderSFTPFile(job, any(ok), err); }),
        call("domainSearchSFTPFile", object, [&c, any, job](Ok ok, Err err) { c.domainSearchSFTPFile(job, any(ok), err); }),
        call("exportSFTPFile", object, [&c, any](Ok ok, Err err) { c.exportSFTPFile("fid", std::nullopt, any(ok), err); }),
        call("getInboxPlacementProviders", object, [&c, any](Ok ok, Err err) { c.getInboxPlacementProviders(any(ok), err); }),
        call("getInboxPlacementTestTypes", object, [&c, any](Ok ok, Err err) { c.getInboxPlacementTestTypes(any(ok), err); }),
        call("createInboxPlacementTest", object, [&c, any](Ok ok, Err err) {
            c.createInboxPlacementTest("t", CreateInboxPlacementTestOptions{}, any(ok), err);
        }),
        call("getInboxPlacementTest", object, [&c, any](Ok ok, Err err) { c.getInboxPlacementTest("t1", any(ok), err); }),
        call("listInboxPlacementTests", object, [&c, any](Ok ok, Err err) {
            c.listInboxPlacementTests(ListInboxPlacementTestsOptions{}, any(ok), err);
        }),
        call("deleteInboxPlacementTest", object, [&c, any](Ok ok, Err err) { c.deleteInboxPlacementTest("t1", any(ok), err); }),
        call("getInboxPlacementWebhook", object, [&c, any](Ok ok, Err err) { c.getInboxPlacementWebhook(any(ok), err); }),
        call("setInboxPlacementWebhook", object, [&c, any](Ok ok, Err err) {
            c.setInboxPlacementWebhook("https://example.com/hook", any(ok), err);
        }),
        call("findEmailByDomain 4", object, [&c, any](Ok ok, Err err) {
            c.findEmailByDomain("example.com", "A", "B", "C", any(ok), err);
        }),
        call("findEmailByDomain 3", object, [&c, any](Ok ok, Err err) { c.findEmailByDomain("example.com", "A", "C", any(ok), err); }),
        call("findEmailByDomain 2", object, [&c, any](Ok ok, Err err) { c.findEmailByDomain("example.com", "A", any(ok), err); }),
        call("findEmailByCompanyName 4", object, [&c, any](Ok ok, Err err) {
            c.findEmailByCompanyName("Co", "A", "B", "C", any(ok), err);
        }),
        call("findEmailByCompanyName 3", object, [&c, any](Ok ok, Err err) {
            c.findEmailByCompanyName("Co", "A", "C", any(ok), err);
        }),
        call("findEmailByCompanyName 2", object, [&c, any](Ok ok, Err err) { c.findEmailByCompanyName("Co", "A", any(ok), err); }),
        call("searchDomainByDomain", object, [&c, any](Ok ok, Err err) { c.searchDomainByDomain("example.com", any(ok), err); }),
        call("searchDomainByCompanyName", object, [&c, any](Ok ok, Err err) { c.searchDomainByCompanyName("Co", any(ok), err); }),
    };
    // GCC allows no #pragma inside the braces above.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    calls.push_back(call("findEmail 4", object, [&c, any](Ok ok, Err err) {
        c.findEmail("example.com", "A", "B", "C", any(ok), err);
    }));
    calls.push_back(call("findEmail 3", object, [&c, any](Ok ok, Err err) {
        c.findEmail("example.com", "A", "C", any(ok), err);
    }));
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    return calls;
}

}  // namespace

TEST(OfflineApi, EveryPublicRequestMethodIsInTheSweep) {
    // The public request methods are read from the header itself, so a new
    // method that everyPublicCall does not cover fails here.
    std::ifstream in(ZB_PUBLIC_HEADER);
    ASSERT_TRUE(in.good()) << ZB_PUBLIC_HEADER;
    std::stringstream text;
    text << in.rdbuf();
    const std::string header = text.str();
    const auto begin = header.find("\nclass ZeroBounce {");
    ASSERT_NE(begin, std::string::npos);
    const auto end = header.find("\n};", begin);
    ASSERT_NE(end, std::string::npos);
    // Each public request method with its number of overloads.
    std::map<std::string, int> declared;
    bool isPublic = false;
    std::istringstream lines(header.substr(begin, end - begin));
    const std::regex access(R"(^\s*(public|protected|private):)");
    const std::regex method(R"(^\s*(?:\[\[[^\]]*\]\]\s*)?void\s+(\w+)\s*\()");
    for (std::string line; std::getline(lines, line);) {
        std::smatch match;
        if (std::regex_search(line, match, access)) {
            isPublic = match[1] == "public";
        } else if (isPublic && std::regex_search(line, match, method)) {
            const std::string name = match[1];
            // Configuration, not requests.
            if (name != "initialize" && name.rfind("set", 0) != 0) {
                ++declared[name];
            }
        }
    }
    EXPECT_GT(declared.size(), 50u);
    // setInboxPlacementWebhook is a request despite its prefix.
    ++declared["setInboxPlacementWebhook"];
    // The overloads are counted, so the scan has to have found them.
    EXPECT_EQ(declared["validateBatch"], 2);
    EXPECT_EQ(declared["findEmailByDomain"], 3);

    ZeroBounce client;
    std::map<std::string, int> swept;
    for (const auto& call : everyPublicCall(client)) {
        const auto space = call.name.find(' ');
        const std::string name = call.name.substr(0, space);
        const bool sameOverload = space != std::string::npos && call.name.compare(space + 1, 1, "#") == 0;
        swept[name] += sameOverload ? 0 : 1;
    }
    for (const auto& [name, overloads] : declared) {
        EXPECT_EQ(swept[name], overloads)
            << name << " has " << overloads << " overloads, everyPublicCall runs " << swept[name];
    }
    for (const auto& [name, overloads] : swept) {
        EXPECT_TRUE(declared.count(name)) << name << " is not a public method of ZeroBounce";
    }
}

TEST(OfflineApi, EveryPublicMethodIsHttpsOnly) {
    // Runs every call in everyPublicCall, which EveryPublicRequestMethodIsInTheSweep
    // keeps complete, so a new request method is swept without being listed here.
    FakeApi api;
    OfflineClient client(api, "https-key");
    // Every base URL a caller can set, set to plain http. The API host itself
    // only comes from ZBApiURL, which has no http value.
    client.setBulkApiRootUrl("http://bulk.test.example");
    client.setBulkApiBaseUrl("HTTP://bulk.test.example/v2");
    client.setBulkApiScoringBaseUrl("http://bulk.test.example/v2/scoring");
    client.setListEvaluatorBaseUrl("http://bulk.test.example/v2/listevaluator");
    client.setInboxPlacementBaseUrl("http://bulk.test.example/api/ipt");

    const auto dir = freshTempDir("https-sweep");
    const std::string path = (dir / "out.csv").string();
    size_t blocked = 0;
    size_t sent = 0;
    for (const auto& call : everyPublicCall(client)) {
        api.clear();
        std::vector<std::string> errors;
        call.run(path, [] {}, [&](ZBErrorResponse error) {
            errors.push_back(error.errors.empty() ? "" : error.errors.front());
        });
        auto records = api.take();
        if (records.empty()) {
            // A method on a settable base URL reports the error and sends nothing.
            ASSERT_EQ(errors.size(), 1u) << call.name << " neither sent a request nor reported an error";
            EXPECT_EQ(errors.front(), "url must be an https:// URL") << call.name;
            ++blocked;
        } else {
            // A method on the API host still goes out, and over https.
            ASSERT_EQ(records.size(), 1u) << call.name;
            EXPECT_EQ(records.front().url.rfind("https://", 0), 0u) << call.name << ": " << records.front().url;
            ++sent;
        }
        EXPECT_FALSE(std::filesystem::exists(path)) << call.name << " saved a file";
    }
    // Both kinds are present, so neither branch above passes by being empty.
    EXPECT_GE(blocked, 40u);
    EXPECT_GE(sent, 20u);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, EveryCallTreatsAResponseCutShortAsAnError) {
    // A 200 whose body stops before its Content-Length, or that timed out
    // part-way, is a transport failure on every path: status 0, the key
    // masked, no result. The JSON calls used to return whatever prefix had
    // arrived as a result whenever it parsed.
    TruncatingApi api;
    api.key = "cut-short-sweep-key";
    TruncatingClient client(api);
    const auto dir = freshTempDir("json-cut-short");
    for (const auto& call : everyPublicCall(client)) {
        api.body = call.body;
        const std::string path = (dir / "out.csv").string();

        api.mode = TruncatingApi::Mode::Complete;
        int successes = 0;
        call.run(path, [&] { ++successes; }, [&](ZBErrorResponse error) {
            ADD_FAILURE() << call.name << " (complete): " << error.toString();
        });
        // The control: the whole body is a result, so the cut-short runs
        // below fail only because of the transport check.
        EXPECT_EQ(successes, 1) << call.name << " (complete)";
        std::filesystem::remove(path);

        for (auto mode : {TruncatingApi::Mode::CutShort, TruncatingApi::Mode::TimedOut,
                          TruncatingApi::Mode::NoStatus}) {
            const char* label = mode == TruncatingApi::Mode::CutShort ? "cut short"
                : mode == TruncatingApi::Mode::TimedOut ? "timed out" : "no status";
            const char* expected = mode == TruncatingApi::Mode::NoStatus ? "Could not reach" : "cut short";
            api.mode = mode;
            int errors = 0;
            call.run(path, [&] { ADD_FAILURE() << call.name << " (" << label << "): success"; },
                [&](ZBErrorResponse error) {
                    ++errors;
                    EXPECT_EQ(error.statusCode, 0) << call.name << " (" << label << ")";
                    ASSERT_FALSE(error.errors.empty());
                    EXPECT_NE(error.errors.front().find(expected), std::string::npos)
                        << call.name << " (" << label << "): " << error.errors.front();
                    EXPECT_EQ(error.toString().find(api.key), std::string::npos)
                        << call.name << " (" << label << "): " << error.toString();
                });
            EXPECT_EQ(errors, 1) << call.name << " (" << label << ")";
            EXPECT_FALSE(std::filesystem::exists(path)) << call.name << " (" << label << ") saved a file";
        }
    }
    std::filesystem::remove_all(dir);
}

namespace {

/**
 * Answers every request, PUT and DELETE included, with one scripted response:
 * a status, a body and its content type.
 */
class EchoingApi : public BaseRequestHandler {
public:
    long status = 200;
    std::string body;
    std::string contentType = "application/json";
    int requests = 0;

protected:
    cpr::Response reply() {
        ++requests;
        cpr::Response response;
        response.status_code = status;
        response.text = body;
        response.header["Content-Type"] = contentType;
        return response;
    }
    cpr::Response doGet(const cpr::Url&) override { return reply(); }
    cpr::Response doGet(const cpr::Url&, const cpr::Header&) override { return reply(); }
    cpr::Response doGetWithParameters(const cpr::Url&, const cpr::Parameters&) override { return reply(); }
    cpr::Response doPost(const cpr::Url&, const cpr::Header&, const cpr::Body&) override { return reply(); }
    cpr::Response doPost(const cpr::Url&, const cpr::Header&, const cpr::Multipart&) override { return reply(); }
    cpr::Response doPut(const cpr::Url&, const cpr::Header&, const cpr::Body&) override { return reply(); }
    cpr::Response doDelete(const cpr::Url&, const cpr::Header&) override { return reply(); }
    cpr::Response doDelete(const cpr::Url&, const cpr::Header&, const cpr::Body&) override { return reply(); }
};

class EchoingClient : public ZeroBounce {
public:
    EchoingClient(EchoingApi& api, const std::string& key) {
        initialize(key);
        requestHandler = &api;
    }
};

}  // namespace

TEST(OfflineApi, NoErrorCarriesTheKey) {
    // Standard section 3: the key is never in an error. Every call gets each
    // body below; none of its errors may carry the key, raw, URL-encoded or
    // JSON-escaped ('/' escaped or not). The key needs escaping in a URL and
    // in JSON, so every form differs.
    const std::string key = R"(leak-K3y/x+y"q%z)";
    const std::string escaped = "leak-K3y%2Fx%2By%22q%25z";
    const std::string json = R"(leak-K3y\/x+y\"q%z)";
    const std::string jsonPlain = R"(leak-K3y/x+y\"q%z)";
    struct Echo {
        long status;
        std::string contentType;
        std::string body;
    };
    const std::vector<Echo> echoes{
        {200, "application/json", R"({"error":"Invalid API key )" + json + R"("})"},
        {200, "application/json", R"({"success":false,"message":"Invalid API key )" + jsonPlain + R"("})"},
        {400, "text/plain", "Bad Request: GET https://api.zerobounce.net/v2/validate?api_key=" + escaped + "&email=a"},
        {400, "application/json", R"({"error":"Bad key )" + json + R"("})"},
        {400, "text/plain", "Rejected key " + escaped},
        {400, "text/plain", R"(Bad Request: {"api_key":")" + json + R"(","k":")" + jsonPlain + R"("} raw )" + key},
    };
    EchoingApi api;
    EchoingClient client(api, key);
    const auto dir = freshTempDir("key-echo");
    const std::string path = (dir / "out.csv").string();
    for (const auto& echo : echoes) {
        api.status = echo.status;
        api.contentType = echo.contentType;
        api.body = echo.body;
        for (const auto& call : everyPublicCall(client)) {
            const std::string label = call.name + " (" + echo.body + ")";
            api.requests = 0;
            int errors = 0;
            call.run(path, [&] { ADD_FAILURE() << label << ": success"; }, [&](ZBErrorResponse error) {
                ++errors;
                const std::string text = error.toString();
                EXPECT_EQ(error.statusCode, echo.status) << label;
                for (const auto& form : {key, escaped, json, jsonPlain}) {
                    EXPECT_EQ(text.find(form), std::string::npos) << label << ": " << text;
                }
                // The message is kept with the key masked, not dropped.
                EXPECT_NE(text.find("***"), std::string::npos) << label << ": " << text;
            });
            EXPECT_EQ(api.requests, 1) << label;
            EXPECT_EQ(errors, 1) << label;
            EXPECT_FALSE(std::filesystem::exists(path)) << label << " saved a file";
        }
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, TheContentTypeAloneMakesA200AnError) {
    // A 200 labelled text/html whose body parses as JSON is a proxy's or a
    // portal's page, not the API's answer; a file-looking body labelled
    // application/json is the API's error in place of a file (and not JSON a
    // JSON call can read). Each is an error with the status on every call, and
    // no file is written: the content-type half of each guard is what
    // catches these bodies.
    struct Answer {
        std::string contentType;
        std::string body;
    };
    const std::vector<Answer> answers{
        {"text/html; charset=UTF-8", R"({"a":1})"},
        {"application/json", "email\nlabelled-json@example.com\n"},
    };
    EchoingApi api;
    EchoingClient client(api, "content-type-key");
    const auto dir = freshTempDir("content-type");
    const std::string path = (dir / "out.csv").string();
    for (const auto& answer : answers) {
        api.status = 200;
        api.contentType = answer.contentType;
        api.body = answer.body;
        for (const auto& call : everyPublicCall(client)) {
            const std::string label = call.name + " (" + answer.contentType + ")";
            api.requests = 0;
            int errors = 0;
            call.run(path, [&] { ADD_FAILURE() << label << ": success"; }, [&](ZBErrorResponse error) {
                ++errors;
                EXPECT_EQ(error.statusCode, 200) << label << ": " << error.toString();
            });
            EXPECT_EQ(api.requests, 1) << label;
            EXPECT_EQ(errors, 1) << label;
            EXPECT_FALSE(std::filesystem::exists(path)) << label << " saved a file";
        }
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, AnEmptyBodyIsASuccessOnlyForAnInboxPlacementDelete) {
    // DELETE answers with an empty body, so an empty 2xx there is a success.
    // From any other call, the other Inbox Placement calls included, it is an
    // error with its status, and an empty non-2xx is an error everywhere.
    EchoingApi api;
    api.body = "";
    EchoingClient client(api, "empty-body-key");
    const auto dir = freshTempDir("empty-body");
    const std::string path = (dir / "out.csv").string();
    for (long status : {200L, 204L, 404L}) {
        api.status = status;
        for (const auto& call : everyPublicCall(client)) {
            const std::string label = call.name + " (HTTP " + std::to_string(status) + ")";
            const bool success = status < 300 && call.name == "deleteInboxPlacementTest";
            int successes = 0;
            int errors = 0;
            call.run(path, [&] { ++successes; }, [&](ZBErrorResponse error) {
                ++errors;
                EXPECT_EQ(error.statusCode, status) << label << ": " << error.toString();
            });
            EXPECT_EQ(successes, success ? 1 : 0) << label;
            EXPECT_EQ(errors, success ? 0 : 1) << label;
        }
    }
    // The empty result is an empty JSON object.
    api.status = 200;
    std::string result = "unset";
    client.deleteInboxPlacementTest("t1", [&](std::string json) { result = json; },
        [&](ZBErrorResponse error) { ADD_FAILURE() << error.toString(); });
    EXPECT_EQ(result, "{}");
    std::filesystem::remove_all(dir);
}

/**
 * The public methods of ZeroBounce that hand the body over as raw JSON
 * (OnRawJsonSuccessCallback), read from the header so that a new one is
 * classified without a hand list. Every other non-download call is typed.
 */
std::set<std::string> rawJsonMethods() {
    std::ifstream in(ZB_PUBLIC_HEADER);
    EXPECT_TRUE(in.good()) << ZB_PUBLIC_HEADER;
    std::set<std::string> raw;
    const std::regex method(R"(^\s*(?:\[\[[^\]]*\]\]\s*)?void\s+(\w+)\s*\()");
    std::string current;
    for (std::string line; std::getline(in, line);) {
        std::smatch match;
        if (std::regex_search(line, match, method)) {
            current = match[1];
        }
        if (!current.empty() && line.find("OnRawJsonSuccessCallback successCallback") != std::string::npos) {
            raw.insert(current);
        }
    }
    // The filters, the list evaluator result and the Inbox Placement calls.
    EXPECT_GE(raw.size(), 12u);
    return raw;
}

bool isTypedCall(const PublicCall& call, const std::set<std::string>& raw) {
    return !call.download && raw.count(call.name.substr(0, call.name.find(' '))) == 0;
}

/// Whether body is the shape a typed call reads: an array for listS3files, an
/// object for every other.
bool hasTypedShape(const PublicCall& call, const std::string& body) {
    const auto first = body.find_first_not_of(" \t\r\n");
    const char want = call.name == "listS3files" ? '[' : '{';
    return first != std::string::npos && body[first] == want;
}

/// One line of the strict-JSON corpus (also defined, identically, in
/// OfflineWarmupTest.cpp).
struct StrictJsonCorpusEntry {
    bool accept;
    std::string body;
    std::string line;
};

/**
 * test/fixtures/strict-json-corpus.tsv is a byte-identical copy of
 * sdk-docs/skills/zerobounce-sdk/references/strict-json-corpus.tsv in
 * zerobounce/sdk-docs (standard section 3, check E7); update it from there.
 * Each line is REJECT or ACCEPT, a tab, and the body as a JSON-encoded string.
 */
std::vector<StrictJsonCorpusEntry> strictJsonCorpus() {
    std::ifstream in(ZB_STRICT_JSON_CORPUS, std::ios::binary);
    EXPECT_TRUE(in.good()) << ZB_STRICT_JSON_CORPUS;
    std::vector<StrictJsonCorpusEntry> entries;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const auto tab = line.find('\t');
        EXPECT_NE(tab, std::string::npos) << line;
        const std::string kind = line.substr(0, tab);
        EXPECT_TRUE(kind == "ACCEPT" || kind == "REJECT") << line;
        entries.push_back({kind == "ACCEPT", json::parse(line.substr(tab + 1)).get<std::string>(), line});
    }
    // 42 REJECT and 9 ACCEPT lines when this was written.
    EXPECT_GE(entries.size(), 51u);
    return entries;
}

TEST(OfflineApi, EveryJsonCallTakesOnlyStrictJson) {
    // Every call, against every corpus body on an HTTP 200 application/json:
    // a REJECT body is an error with status 200, an ACCEPT body is read as
    // JSON. The downloads take any application/json answer as the API's
    // error, and deleteInboxPlacementTest's empty (or blank) 2xx is its
    // documented empty success. A typed call whose result needs fields an
    // ACCEPT body lacks (the batch's lists, a bulk submission's message)
    // reports that, not a JSON error.
    EchoingApi api;
    EchoingClient client(api, "corpus-key");
    const std::set<std::string> raw = rawJsonMethods();
    const auto dir = freshTempDir("strict-json");
    const std::string path = (dir / "out.csv").string();
    api.status = 200;
    api.contentType = "application/json";
    for (const auto& entry : strictJsonCorpus()) {
        api.body = entry.body;
        for (const auto& call : everyPublicCall(client)) {
            const std::string label = call.name + " with " + entry.line;
            // Only a zero-byte body is the documented empty success.
            const bool emptyDelete = entry.body.empty() && call.name == "deleteInboxPlacementTest";
            // A typed call reads an object (listS3files an array): valid JSON
            // of another shape is an error with status 200 (E7).
            // A typed call also refuses an empty object: it is not a result.
            const bool emptyObject = entry.body.find_first_not_of(" \t\r\n{}") == std::string::npos &&
                entry.body.find('{') != std::string::npos;
            const bool rightShape = !isTypedCall(call, raw) || (hasTypedShape(call, entry.body) && !emptyObject);
            const bool success = !call.download && ((entry.accept && rightShape) || emptyDelete);
            api.requests = 0;
            int successes = 0;
            int errors = 0;
            int schemaErrors = 0;
            call.run(path, [&] { ++successes; }, [&](ZBErrorResponse error) {
                if (success && error.errors.size() == 1 &&
                    error.errors.front() == "ZeroBounce returned an unexpected JSON response.") {
                    // Fields the result needs are missing: still an error with
                    // the status the body came with.
                    EXPECT_EQ(error.statusCode, 200) << label << ": " << error.toString();
                    ++schemaErrors;
                    return;
                }
                ++errors;
                EXPECT_EQ(error.statusCode, 200) << label << ": " << error.toString();
            });
            EXPECT_EQ(api.requests, 1) << label;
            EXPECT_EQ(successes + schemaErrors, success ? 1 : 0) << label;
            EXPECT_EQ(errors, success ? 0 : 1) << label;
            EXPECT_FALSE(std::filesystem::exists(path)) << label << " saved a file";
        }
    }
    std::filesystem::remove_all(dir);
}

namespace {

/// One encoding a server or proxy may apply: URL-encoding with a space as %20
/// (0) or '+' (1), JSON escaping (2), JSON escaping with '/' as '\/' (3).
std::string fuzzEncode(const std::string& in, int how) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : in) {
        if (how >= 2) {
            if (c == '"' || c == '\\' || (how == 3 && c == '/')) {
                out += '\\';
            }
            out += static_cast<char>(c);
        } else if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
            out += static_cast<char>(c);
        } else if (c == ' ' && how == 1) {
            out += '+';
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

int fuzzHex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/// One decoding: %XX (0), %XX and '+' (1), JSON unescaping (2).
std::string fuzzDecode(const std::string& in, int how) {
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        if (how < 2 && in[i] == '%' && i + 2 < in.size() && fuzzHex(in[i + 1]) >= 0 && fuzzHex(in[i + 2]) >= 0) {
            out += static_cast<char>(fuzzHex(in[i + 1]) * 16 + fuzzHex(in[i + 2]));
            i += 2;
        } else if (how == 1 && in[i] == '+') {
            out += ' ';
        } else if (how == 2 && in[i] == '\\' && i + 1 < in.size()) {
            const std::string from = "\"\\/bfnrt";
            const std::string to = "\"\\/\b\f\n\r\t";
            const auto at = from.find(in[i + 1]);
            if (at != std::string::npos) {
                out += to[at];
                ++i;
            } else if (in[i + 1] == 'u' && i + 5 < in.size() && fuzzHex(in[i + 2]) >= 0 &&
                       fuzzHex(in[i + 3]) >= 0 && fuzzHex(in[i + 4]) >= 0 && fuzzHex(in[i + 5]) >= 0) {
                const unsigned cp = static_cast<unsigned>((fuzzHex(in[i + 2]) << 12) | (fuzzHex(in[i + 3]) << 8) |
                                                          (fuzzHex(in[i + 4]) << 4) | fuzzHex(in[i + 5]));
                if (cp < 0x80) {
                    out += static_cast<char>(cp);
                } else if (cp < 0x800) {
                    out += static_cast<char>(0xC0 | (cp >> 6));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                } else {
                    out += static_cast<char>(0xE0 | (cp >> 12));
                    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                }
                i += 5;
            } else {
                out += in[i];
            }
        } else {
            out += in[i];
        }
    }
    return out;
}

}  // namespace

/// Whether secret is in text or in any view of it decoded up to layers times,
/// in any order. Written apart from the SDK's own check.
bool fuzzSecretReadable(const std::string& text, const std::string& secret, int layers) {
    if (text.find(secret) != std::string::npos) {
        return true;
    }
    for (int how = 0; how < 3 && layers > 0; ++how) {
        if (fuzzSecretReadable(fuzzDecode(text, how), secret, layers - 1)) {
            return true;
        }
    }
    return false;
}

/// A random composition of up to three encodings of secret; desc gets the
/// sequence, e.g. "2,0".
std::string fuzzSpelling(const std::string& secret, std::mt19937& random, std::string& desc) {
    std::string text = secret;
    desc.clear();
    const int layers = static_cast<int>(random() % 4);
    for (int i = 0; i < layers; ++i) {
        const int how = static_cast<int>(random() % 4);
        text = fuzzEncode(text, how);
        desc += (i ? "," : "") + std::to_string(how);
    }
    return text;
}

/// A body quoting a spelling: a JSON error (one more JSON escape, which the
/// SDK's parser undoes) or a text one.
std::string fuzzBody(const std::string& spelling, int round) {
    return round % 2 ? R"({"error":"Invalid API key )" + fuzzEncode(spelling, 2) + R"("})"
                     : "Bad Request: [" + spelling + "] end";
}

TEST(OfflineApi, RedactionIsClosedUnderEncoding) {
    // Standard section 3: whatever composition of up to three URL and JSON
    // encodings a body uses to quote the key, no decoded view of any error a
    // call gets holds it. Seeded, so a failure repeats.
    const std::string key = "fz a\"b/c\\d+e%f&g=h<i>j'k";
    EchoingApi api;
    EchoingClient client(api, key);
    const auto dir = freshTempDir("redaction-fuzz");
    const std::string path = (dir / "out.csv").string();
    std::mt19937 random(20261112u);
    for (int round = 0; round < 60; ++round) {
        std::string desc;
        const std::string spelling = fuzzSpelling(key, random, desc);
        api.body = fuzzBody(spelling, round);
        api.status = round % 2 ? 200 : 400;
        api.contentType = round % 2 ? "application/json" : "text/plain";
        for (const auto& call : everyPublicCall(client)) {
            const std::string label = call.name + ", encodings [" + desc + "], status " + std::to_string(api.status);
            int errors = 0;
            call.run(path, [&] { ADD_FAILURE() << label << ": success"; }, [&](ZBErrorResponse error) {
                ++errors;
                const std::string text = error.toString();
                EXPECT_FALSE(fuzzSecretReadable(text, key, 3)) << label << ": " << text;
            });
            EXPECT_EQ(errors, 1) << label;
        }
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, TypedCallsRejectJsonOfTheWrongShape) {
    // E7: JSON of a shape no typed call reads (a number, a string, true,
    // null, an array where an object is read, an object where listS3files
    // reads an array) is an API error with status 200 on every typed call,
    // never a result filled with defaults. A raw-JSON call hands it over.
    EchoingApi api;
    EchoingClient client(api, "shape-key");
    const std::set<std::string> raw = rawJsonMethods();
    const auto dir = freshTempDir("wrong-shape");
    const std::string path = (dir / "out.csv").string();
    api.status = 200;
    api.contentType = "application/json";
    int typed = 0;
    // Arrays a decoder could read into a struct by position too.
    for (const std::string body : {"0", "1.5", "true", "false", "null", "\"x\"", "[]", "[{}]", " [ ] ", "{}",
             R"(["x"])", R"(["a@example.com",10])", R"([true,"3"])", R"(["7"])", R"(["a@b.c","valid"])"}) {
        api.body = body;
        for (const auto& call : everyPublicCall(client)) {
            if (call.download) {
                continue;
            }
            const bool isTyped = isTypedCall(call, raw);
            typed += isTyped ? 1 : 0;
            const bool wrong = isTyped && !hasTypedShape(call, body);
            const std::string label = call.name + " with " + body;
            int successes = 0;
            int errors = 0;
            call.run(path, [&] { ++successes; }, [&](ZBErrorResponse error) {
                ++errors;
                EXPECT_EQ(error.statusCode, 200) << label << ": " << error.toString();
            });
            if (wrong) {
                EXPECT_EQ(successes, 0) << label;
                EXPECT_EQ(errors, 1) << label;
            } else {
                EXPECT_EQ(successes + errors, 1) << label;
            }
        }
    }
    EXPECT_GT(typed, 300);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, ADeeplyNestedBodyIsAnErrorOnEveryCall) {
    // Nested deeper than the strict-JSON scanner's limit: an error with
    // status 200 on every call, not a crash.
    EchoingApi api;
    EchoingClient client(api, "depth-key");
    const auto dir = freshTempDir("deep");
    const std::string path = (dir / "out.csv").string();
    api.status = 200;
    api.contentType = "application/json";
    api.body = std::string(200000, '[');
    for (const auto& call : everyPublicCall(client)) {
        int successes = 0;
        int errors = 0;
        call.run(path, [&] { ++successes; }, [&](ZBErrorResponse error) {
            ++errors;
            EXPECT_EQ(error.statusCode, 200) << call.name << ": " << error.toString();
        });
        EXPECT_EQ(successes, 0) << call.name;
        EXPECT_EQ(errors, 1) << call.name;
    }
    std::filesystem::remove_all(dir);
}

namespace {

/// Every byte of in as %XX, lower- or upper-case hex: a spelling the SDK
/// never generates, so only the decode check sees the secret in it.
std::string percentEveryByte(const std::string& in, bool lower) {
    const char* hex = lower ? "0123456789abcdef" : "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : in) {
        out += '%';
        out += hex[c >> 4];
        out += hex[c & 15];
    }
    return out;
}

/// Every byte of an ASCII string as a JSON \u00XX escape.
std::string unicodeEveryByte(const std::string& in) {
    std::string out;
    char buf[8];
    for (unsigned char c : in) {
        std::snprintf(buf, sizeof buf, "\\u%04x", c);
        out += buf;
    }
    return out;
}

/// The error getCredits reports for a 400 text/plain body, with key as the key.
std::string errorFor(const std::string& key, const std::string& body) {
    EchoingApi api;
    EchoingClient client(api, key);
    api.status = 400;
    api.contentType = "text/plain";
    api.body = body;
    std::string text = "no error";
    client.getCredits([](ZBCreditsResponse) {}, [&](ZBErrorResponse error) { text = error.toString(); });
    return text;
}

}  // namespace

TEST(OfflineApi, EachDecodeStepOfTheRedactionCheckIsNeeded) {
    // Every spelling below is one the SDK does not generate, and one decode
    // step (or layer) alone makes the key readable again; removing that step
    // lets the body through. NUL (%00, \u0000) does not end the search.
    const std::string key = "fz a\"b/c\\d+e%f&g=h<i>j'k";
    std::string url4 = key;
    for (int i = 0; i < 4; ++i) {
        url4 = fuzzEncode(url4, 0);
    }
    const std::vector<std::pair<std::string, std::string>> cases{
        {"percent, upper-case hex", percentEveryByte(key, false)},
        {"percent, lower-case hex", percentEveryByte(key, true)},
        {"after invalid UTF-8", "%ff%fe%c3%28 [" + percentEveryByte(key, true)},
        {"plus as space", fuzzEncode(fuzzEncode(key, 1), 0)},
        {"\\u escapes", unicodeEveryByte(key)},
        {"four URL layers", url4},
        {"after %00", "bad %00 then " + percentEveryByte(key, false)},
        {"after \\u0000", "bad \\u0000 then " + unicodeEveryByte(key)},
    };
    for (const auto& [what, spelling] : cases) {
        const std::string text = errorFor(key, "echo [" + spelling + "] end");
        EXPECT_NE(text.find("omitted because it contained a credential"), std::string::npos) << what << ": " << text;
    }
    // A surrogate pair for a character outside the BMP.
    const std::string surrogate = errorFor("k\xF0\x9F\x94\x91y", "echo [k\\ud83d\\udd11y] end");
    EXPECT_NE(surrogate.find("omitted because it contained a credential"), std::string::npos) << surrogate;
    // A \uXXXX escape for each UTF-8 sequence length the decoder writes: 1
    // byte (above), 2 bytes (U+00E9), 3 bytes (U+20AC), 4 bytes (the pair
    // above, and upper-case hex here).
    const std::vector<std::pair<std::string, std::string>> lengths{
        {"k\xC3\xA9y", "echo [k\\u00e9y] end"},
        {"k\xE2\x82\xACy", "echo [k\\u20ACy] end"},
        {"k\xF0\x9F\x94\x91y", "echo [k\\uD83D\\uDD11y] end"},
    };
    for (const auto& [secret, body] : lengths) {
        const std::string text = errorFor(secret, body);
        EXPECT_NE(text.find("omitted because it contained a credential"), std::string::npos) << body << ": " << text;
    }
    // The control: a NUL and escapes with no key behind them stay.
    const std::string control = errorFor(key, "nothing secret %00 here \\u0000 %41");
    EXPECT_EQ(control.find("omitted"), std::string::npos) << control;
    EXPECT_NE(control.find("%00 here"), std::string::npos) << control;
}

TEST(OfflineApi, ANulInTheBodyDoesNotEndTheRedactionCheck) {
    // A %00 before the key, fully percent-encoded, at 400 and on a 200
    // dead-key answer: every call drops the body.
    const std::string key = "fz a\"b/c\\d+e%f&g=h<i>j'k";
    EchoingApi api;
    EchoingClient client(api, key);
    const auto dir = freshTempDir("nul-echo");
    const std::string path = (dir / "out.csv").string();
    const std::string encoded = percentEveryByte(key, false);
    for (long status : {400L, 200L}) {
        api.status = status;
        api.contentType = status == 200 ? "application/json" : "text/plain";
        api.body = status == 200 ? R"({"error":"bad %00 then )" + encoded + R"("})" : "bad %00 then " + encoded;
        for (const auto& call : everyPublicCall(client)) {
            const std::string label = call.name + " (HTTP " + std::to_string(status) + ")";
            int errors = 0;
            call.run(path, [&] { ADD_FAILURE() << label << ": success"; }, [&](ZBErrorResponse error) {
                ++errors;
                const std::string text = error.toString();
                EXPECT_EQ(error.statusCode, status) << label << ": " << text;
                EXPECT_FALSE(fuzzSecretReadable(text, key, 4)) << label << ": " << text;
            });
            EXPECT_EQ(errors, 1) << label;
        }
    }
    std::filesystem::remove_all(dir);
}

// ---- E7: field types are part of the shape -------------------------------

namespace {

/// Runs one typed call against body (HTTP 200, application/json): 1 for a
/// result, -1 for an error with status 200, 0 for anything else.
int outcomeOf(const PublicCall& call, EchoingApi& api, const std::string& body, const std::string& path) {
    api.status = 200;
    api.contentType = "application/json";
    api.body = body;
    int successes = 0;
    int errors200 = 0;
    int others = 0;
    call.run(path, [&] { ++successes; }, [&](ZBErrorResponse error) {
        (error.statusCode == 200 ? errors200 : others)++;
    });
    if (successes == 1 && errors200 == 0 && others == 0) return 1;
    if (successes == 0 && errors200 == 1 && others == 0) return -1;
    return 0;
}

const PublicCall& callNamed(const std::vector<PublicCall>& calls, const std::string& name) {
    for (const auto& call : calls) {
        if (call.name == name) return call;
    }
    throw std::runtime_error("no call " + name);
}

/// Every field name a response model reads, scanned from the model sources
/// (src/ZB*.cpp but the error parser), so a field added later is swept too.
std::set<std::string> modelFieldNames() {
    std::set<std::string> fields;
    const std::regex read(R"re((?:getOrDefault<[^>]*>+\s*\(\s*\w+\s*,|zbRequireString\(\s*\w+\s*,|\[|contains\(|ZBJsonFieldTypeError\()\s*"(\w+)")re");
    for (const auto& entry : std::filesystem::directory_iterator(ZB_SOURCE_DIR)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("ZB", 0) != 0 || name.find("Error") != std::string::npos ||
            entry.path().extension() != ".cpp") {
            continue;
        }
        std::ifstream in(entry.path());
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        for (std::sregex_iterator it(text.begin(), text.end(), read), end; it != end; ++it) {
            fields.insert((*it)[1]);
        }
    }
    return fields;
}

}  // namespace

TEST(OfflineApi, TypedCallsRejectFieldsOfTheWrongType) {
    // checks.md E7: getCredits and validate with a missing, null or
    // wrong-typed field fail with status 200; nothing is coerced or defaulted.
    EchoingApi api;
    EchoingClient client(api, "field-types");
    const auto dir = freshTempDir("field-types");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    for (const std::string body : {R"({})", R"({"Credits":null})", R"({"Credits":true})",
             R"({"Credits":5.5})", R"({"Credits":"abc"})", R"({"Credits":"5.0"})", R"({"Credits":""})",
             R"({"Credits":" 5"})", R"({"Credits":"5abc"})", R"({"Credits":"99999999999999999999"})",
             R"({"Credits":[1]})", R"({"Credits":{}})",
             // A JSON integer is an answer only when it is a whole number in
             // the range of int: no fraction or exponent, nothing past INT_MAX.
             R"({"Credits":5.0})", R"({"Credits":1e3})", R"({"Credits":2147483648})",
             // A string Credits is an int too: one past either end is an error.
             R"({"Credits":"2147483648"})", R"({"Credits":"-2147483649"})",
             R"({"Credits":-2147483649})", R"({"Credits":9223372036854775808})",
             R"({"Credits":99999999999999999999})"}) {
        EXPECT_EQ(outcomeOf(callNamed(calls, "getCredits"), api, body, path), -1) << body;
    }
    for (const std::string body : {R"({})", R"({"address":true,"status":"valid"})",
             R"({"address":"a@b.c","status":5})", R"({"status":"valid"})", R"({"address":"a@b.c"})",
             R"({"address":null,"status":"valid"})", R"({"address":"a@b.c","status":null})",
             R"({"address":"a@b.c","status":"valid","free_email":"maybe"})",
             R"({"address":"a@b.c","status":"valid","domain_age_days":9692})",
             R"({"address":"a@b.c","status":"valid","catchall_domain":"no"})",
             R"({"address":"a@b.c","status":"valid","sub_status":3})"}) {
        EXPECT_EQ(outcomeOf(callNamed(calls, "validate"), api, body, path), -1) << body;
        EXPECT_EQ(outcomeOf(callNamed(calls, "validate POST"), api, body, path), -1) << body;
    }
    EXPECT_EQ(outcomeOf(callNamed(calls, "validateBatch"), api,
                        R"({"email_batch":[{"address":"a@b.c","status":5}],"errors":[]})", path), -1);
    EXPECT_EQ(outcomeOf(callNamed(calls, "validateBatch"), api, R"({"email_batch":"x","errors":[]})", path), -1);
    // Each batch row needs its address and status too.
    for (const std::string row : {R"({})", R"({"status":"valid"})", R"({"address":"a@b.c"})",
             R"({"address":null,"status":"valid"})", R"({"address":"a@b.c","status":null})"}) {
        const std::string body = R"({"email_batch":[)" + row + R"(],"errors":[]})";
        EXPECT_EQ(outcomeOf(callNamed(calls, "validateBatch"), api, body, path), -1) << body;
        EXPECT_EQ(outcomeOf(callNamed(calls, "validateBatch options"), api, body, path), -1) << body;
    }
    EXPECT_EQ(outcomeOf(callNamed(calls, "getApiUsage"), api, R"({"total":5.5})", path), -1);
    EXPECT_EQ(outcomeOf(callNamed(calls, "scoreEmail"), api, R"({"email":"a@b.c","score":true})", path), -1);
    // A score is an integer or the string form of one: 3.0.1 read 5.5 and
    // "5.5" as 5.
    for (const std::string body : {R"({"email":"a@b.c","score":5.5})", R"({"email":"a@b.c","score":"5.5"})",
             R"({"email":"a@b.c","score":"abc"})", R"({"email":"a@b.c","score":"9 "})",
             R"({"email":"a@b.c","score":""})", R"({"email":"a@b.c","score":2147483648})"}) {
        EXPECT_EQ(outcomeOf(callNamed(calls, "scoreEmail"), api, body, path), -1) << body;
    }
    EXPECT_EQ(outcomeOf(callNamed(calls, "scoreEmail"), api, R"({"email":"a@b.c","score":"10"})", path), 1);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, EveryFieldAModelReadsIsTypeChecked) {
    // E7 by construction: every field any model reads (scanned from the
    // sources) given as an object, a type no scalar or list field takes,
    // fails every typed call with 200; and each field alone fails at least
    // one typed call that takes the same body without it.
    EchoingApi api;
    EchoingClient client(api, "field-sweep");
    const auto dir = freshTempDir("field-sweep");
    const std::string path = (dir / "out.csv").string();
    const std::set<std::string> raw = rawJsonMethods();
    const auto calls = everyPublicCall(client);
    const std::set<std::string> fields = modelFieldNames();
    // 76 fields when this was written.
    EXPECT_GE(fields.size(), 70u);
    json all = json::object();
    for (const auto& field : fields) {
        all[field] = json::object();
    }
    int typed = 0;
    for (const auto& call : calls) {
        if (!isTypedCall(call, raw)) continue;
        ++typed;
        const std::string body = call.name == "listS3files" ? json::array({all}).dump() : all.dump();
        EXPECT_EQ(outcomeOf(call, api, body, path), -1) << call.name;
    }
    EXPECT_GT(typed, 40);
    for (const auto& field : fields) {
        // A body every typed call takes, with field (and a row of each list
        // carrying it) given the wrong type.
        auto make = [&](bool withField) {
            json body = {{"success", true}, {"message", "File Accepted"}, {"file_id", "fid"},
                         {"Credits", "7"}, {"address", "a@b.c"}, {"status", "valid"}};
            json row = {{"address", "a@b.c"}, {"status", "valid"}};
            json small = json::object();
            if (withField) {
                // domain_detected_services takes an object, so it is given a string; its
                // entries' fields live one level down, in a list item.
                const bool nestedEntry = field == "name" || field == "key" || field == "category";
                const json bad = field == "domain_detected_services" ? json("x") : json::object();
                if (nestedEntry) {
                    json entry = {{field, json::object()}};
                    json detected = {{"services", json::array({entry})}};
                    body["domain_detected_services"] = detected;
                    row["domain_detected_services"] = detected;
                }
                body[field] = bad;
                row[field] = bad;
                small[field] = bad;
            }
            if (field != "email_batch") body["email_batch"] = json::array({row});
            if (field != "errors") body["errors"] = json::array({small});
            if (field != "other_domain_formats") body["other_domain_formats"] = json::array({small});
            return body;
        };
        int rejected = 0;
        for (const auto& call : calls) {
            if (!isTypedCall(call, raw)) continue;
            auto wrap = [&](const json& body) {
                return call.name == "listS3files" ? json::array({body}).dump() : body.dump();
            };
            if (outcomeOf(call, api, wrap(make(false)), path) != 1) continue;
            rejected += outcomeOf(call, api, wrap(make(true)), path) == -1 ? 1 : 0;
        }
        EXPECT_GT(rejected, 0) << field << " is read without a type check";
    }
    std::filesystem::remove_all(dir);
}

// return_url is sent only when the caller sets one: the default (empty) is left
// out of both sendfile calls.
TEST(OfflineApi, ReturnUrlIsSentOnlyWhenSet) {
    for (bool scoring : {false, true}) {
        FakeApi api;
        OfflineClient client(api, "return-key");
        auto send = [&](const SendFileOptions& options) {
            auto ok = [](ZBSendFileResponse) {};
            auto err = [](ZBErrorResponse error) { FAIL() << error.toString(); };
            if (scoring) {
                client.scoringSendFile(kCsv, 1, options, ok, err);
            } else {
                client.sendFile(kCsv, 1, options, ok, err);
            }
            auto request = onlyRequest(api);
            api.clear();
            return request;
        };
        SendFileOptions options;
        EXPECT_EQ(send(options).fields.count("return_url"), 0u) << scoring;
        options.returnUrl = "https://example.com/hook";
        EXPECT_EQ(send(options).fields["return_url"], "https://example.com/hook") << scoring;
    }
}

// standard section 3: "success" as the string "false", in any letter case, is a
// failure with status 200 on every JSON path. No message is sent, so nothing
// else in the body reports the failure.
TEST(OfflineApi, SuccessStringFalseIsAnErrorOnEveryJsonCall) {
    EchoingApi api;
    EchoingClient client(api, "success-string");
    const auto dir = freshTempDir("success-string");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    for (const std::string body : {R"({"success":"false"})", R"({"success":"False"})", R"({"success":"FALSE"})"}) {
        for (const char* name : {"fileStatus", "scoringFileStatus", "deleteFile", "sendFile", "addFilter",
                                 "listFilters", "deleteFilter"}) {
            EXPECT_EQ(outcomeOf(callNamed(calls, name), api, body, path), -1) << name << " with " << body;
        }
    }
    std::filesystem::remove_all(dir);
}

// standard section 3: a null or missing optional list reads as empty, never an
// error (the batch lists, other_domain_formats), and a null file_id or message
// is the empty value.
TEST(OfflineApi, NullOrMissingOptionalFieldsReadAsEmpty) {
    EchoingApi api;
    EchoingClient client(api, "null-fields");
    const auto dir = freshTempDir("null-fields");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    const std::vector<std::pair<std::string, std::string>> bodies{
        {"validateBatch", R"({"email_batch":null,"errors":null})"},
        {"validateBatch", R"({"errors":[]})"},
        {"validateBatch", R"({"email_batch":[]})"},
        {"searchDomainByDomain", R"({"domain":"example.com","company_name":"","format":"first.last",)"
                                 R"("confidence":"high","did_you_mean":"","failure_reason":"","other_domain_formats":null})"},
        {"sendFile", R"({"success":true,"message":["File Accepted"],"file_name":"f.csv","file_id":null})"},
        {"fileStatus", R"({"success":true,"file_id":null,"file_name":"f.csv","upload_date":null,)"
                       R"("file_status":"Complete","complete_percentage":"100%","return_url":null})"},
    };
    for (const auto& [name, body] : bodies) {
        EXPECT_EQ(outcomeOf(callNamed(calls, name), api, body, path), 1) << name << " with " << body;
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, DocumentedExamplesStillParse) {
    // E7 ACCEPT: the documented example responses (zerobounce.net/docs, as the
    // SDKs' fixtures carry them) still parse, nulls included.
    const std::string row =
        R"({"address":"valid@example.com","status":"valid","sub_status":"","free_email":false,"did_you_mean":null,)"
        R"("account":null,"domain":null,"domain_age_days":"9692","smtp_provider":"example","catchall_domain":false,)"
        R"("mx_found":"true","mx_record":"mx.example.com","firstname":"zero","lastname":"bounce","gender":"male",)"
        R"("country":"United States","region":"Florida","city":"West Palm Beach","zipcode":"33401",)"
        R"("processed_at":"2023-03-23 13:30:28.105"})";
    std::string usage = R"({"total":10,"status_valid":10,"start_date":"1/12/2010","end_date":"12/1/2030")";
    for (const char* name : {"status_invalid", "status_catch_all", "status_do_not_mail", "status_spamtrap",
             "status_unknown", "sub_status_toxic", "sub_status_disposable", "sub_status_role_based",
             "sub_status_possible_trap", "sub_status_global_suppression", "sub_status_timeout_exceeded",
             "sub_status_mail_server_temporary_error", "sub_status_mail_server_did_not_respond",
             "sub_status_greylisted", "sub_status_antispam_system", "sub_status_does_not_accept_mail",
             "sub_status_exception_occurred", "sub_status_failed_syntax_check", "sub_status_mailbox_not_found",
             "sub_status_unroutable_ip_address", "sub_status_possible_typo", "sub_status_no_dns_entries",
             "sub_status_role_based_catch_all", "sub_status_accept_all", "sub_status_mailbox_quota_exceeded",
             "sub_status_forcible_disconnect", "sub_status_failed_smtp_connection", "sub_status_mx_forward",
             "sub_status_alternate", "sub_status_allowed", "sub_status_blocked", "sub_status_gold",
             "sub_status_role_based_accept_all"}) {
        usage += std::string(",\"") + name + "\":0";
    }
    usage += "}";
    const std::vector<std::pair<std::string, std::string>> examples{
        {"getCredits", R"({"Credits":"123456"})"},
        {"getCredits", R"({"Credits":"-1"})"},
        // Credits as a JSON integer: zerobounce.net's own getcredits example,
        // verbatim, and the ends of the int range.
        {"getCredits", R"({"Credits":2375323})"},
        {"getCredits", R"({"Credits":-1})"},
        {"getCredits", R"({"Credits":2147483647})"},
        {"getCredits", R"({"Credits":-2147483648})"},
        {"getApiUsage", usage},
        {"getActivityData", R"({"found":true,"active_in_days":"180"})"},
        {"getActivityData", R"({"found":false,"active_in_days":null})"},
        {"validate", row},
        {"validate", R"({"address":"invalid@example.com","status":"invalid","sub_status":"failed_syntax_check",)"
                     R"("free_email":false,"did_you_mean":null,"account":"","domain":null,"domain_age_days":"",)"
                     R"("smtp_provider":"","mx_found":"false","mx_record":null,"firstname":"","lastname":"",)"
                     R"("gender":"","country":null,"region":null,"city":null,"zipcode":null,)"
                     R"("processed_at":"2023-04-05 08:55:40.661"})"},
        {"validate", R"({"Message":"Greylist validation still in progress. Please try again later."})"},
        {"validate", R"({"address":"a@example.com","Message":"Greylisted email, we will retry"})"},
        {"validateBatch", R"({"email_batch":[)" + row +
                          R"(],"errors":[{"error":"Mock error message","email_address":"invalid@example.com"}]})"},
        {"validateBatch", R"({"email_batch":[],"errors":[{"error":"Mock error message","email_address":"invalid@example.com"}]})"},
        {"validateBatch", R"({"email_batch":[)" + row + R"(],"errors":[]})"},
        {"sendFile", R"({"success":true,"message":"File Accepted","file_name":"emails2.txt",)"
                     R"("file_id":"e90e9b1d-8dc7-40eb-a7d9-999d52086a56"})"},
        {"fileStatus", R"({"success":true,"file_id":"e90e9b1d-8dc7-40eb-a7d9-999d52086a56","file_name":"emails2.txt",)"
                       R"("upload_date":"2023-04-26T17:52:23Z","file_status":"Processing","complete_percentage":"100%",)"
                       R"("error_reason":null,"return_url":"https://mock.value.com/"})"},
        {"fileStatus", R"({"success":true,"file_id":"e90e9b1d-8dc7-40eb-a7d9-999d52086a56","file_name":"emails2.txt",)"
                       R"("upload_date":"2023-04-26T17:52:23Z","file_status":"Deleted","complete_percentage":"0%",)"
                       R"("error_reason":"mock value","return_url":null})"},
        {"deleteFile", R"({"success":true,"message":"File Deleted","file_name":"emails2.txt",)"
                       R"("file_id":"e90e9b1d-8dc7-40eb-a7d9-999d52086a56"})"},
        {"findEmailByDomain 2", R"({"email":"john.doe@example.com","email_confidence":"high","domain":"",)"
                                R"("company_name":"Internet Assigned Numbers Authority","did_you_mean":"","failure_reason":""})"},
        {"findEmailByDomain 2", R"({"email":"","email_confidence":"undetermined","domain":"betheexample.org",)"
                                R"("company_name":"Example Inc","did_you_mean":"","failure_reason":""})"},
        // zerobounce.net: batch validate, three rows and no errors.
        {"validateBatch", R"EX({
      "email_batch": [
          {
              "address": "john.doe@zerobounce.net",
              "status": "valid",
              "sub_status": "",
              "free_email": false,
              "catchall_domain": true,
              "did_you_mean": null,
              "account": "johndoe",
              "domain": "zerobounce.net",
              "domain_age_days": "3431",
              "active_in_days": "30",
              "active_first_seen": "2026-02-25",
              "smtp_provider": "g-suite",
              "mx_found": "true",
              "mx_record": "aspmx.l.google.com",
              "firstname": "dan",
              "lastname": "cotet",
              "gender": "male",
              "country": null,
              "region": null,
              "city": null,
              "zipcode": null,
              "processed_at": "2026-06-18 07:05:00.033"
          },
          {
              "address": "invalid@example.com",
              "status": "invalid",
              "sub_status": "mailbox_not_found",
              "free_email": false,
              "did_you_mean": null,
              "account": null,
              "domain": null,
              "domain_age_days": "9692",
              "active_in_days": "365",
              "active_first_seen": "2026-02-25",
              "smtp_provider": "example",
              "mx_found": "true",
              "mx_record": "mx.example.com",
              "catchall_domain": false,
              "firstname": "zero",
              "lastname": "bounce",
              "gender": "male",
              "country": null,
              "region": null,
              "city": null,
              "zipcode": null,
              "processed_at": "2020-09-17 17:43:11.830"
          },
          {
              "address": "disposable@example.com",
              "status": "do_not_mail",
              "sub_status": "disposable",
              "free_email": false,
              "did_you_mean": null,
              "account": null,
              "domain": null,
              "domain_age_days": "9692",
              "active_in_days": "365",
              "active_first_seen": "2026-02-25",
              "smtp_provider": "example",
              "mx_found": "true",
              "mx_record": "mx.example.com",
              "catchall_domain": false,
              "firstname": "zero",
              "lastname": "bounce",
              "gender": "male",
              "country": null,
              "region": null,
              "city": null,
              "zipcode": null,
              "processed_at": "2020-09-17 17:43:11.830"
          }
      ],
      "errors": []
  })EX"},
        // zerobounce.net: get-api-usage, with the leading-period and alias sub-statuses.
        {"getApiUsage", R"EX({
      "total": 120,
      "status_valid": 17,
      "status_invalid": 69,
      "status_catch_all": 9,
      "status_do_not_mail": 16,
      "status_spamtrap": 0,
      "status_unknown": 6,
      "sub_status_toxic": 0,
      "sub_status_disposable": 1,
      "sub_status_role_based": 1,
      "sub_status_possible_trap": 0,
      "sub_status_global_suppression": 14,
      "sub_status_timeout_exceeded": 0,
      "sub_status_mail_server_temporary_error": 0,
      "sub_status_mail_server_did_not_respond": 0,
      "sub_status_greylisted": 6,
      "sub_status_antispam_system": 0,
      "sub_status_does_not_accept_mail": 27,
      "sub_status_exception_occurred": 0,
      "sub_status_failed_syntax_check": 20,
      "sub_status_mailbox_not_found": 12,
      "sub_status_unroutable_ip_address": 0,
      "sub_status_possible_typo": 0,
      "sub_status_no_dns_entries": 10,
      "sub_status_role_based_catch_all": 0,
      "sub_status_mailbox_quota_exceeded": 0,
      "sub_status_forcible_disconnect": 0,
      "sub_status_failed_smtp_connection": 0,
      "sub_status_leading_period_removed": 0,
      "sub_status_alias_address": 2,
      "sub_status_mx_forward": 0,
      "sub_status_alternate": 0,
      "sub_status_blocked": 0,
      "sub_status_allowed": 0,
      "start_date": "1/1/2023",
      "end_date": "1/30/2024"
    })EX"},
        // zerobounce.net: file status with file_phase_2_status "N/A".
        {"fileStatus", R"EX({
    "success": true,
    "file_id": "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
    "file_name": "Your file name.csv",
    "upload_date": "2023-04-28T15:25:41Z",
    "file_status": "Complete",
    "file_phase_2_status": "N/A",
    "complete_percentage": "100%",
    "return_url": "Your return URL if provided when calling sendfile API"
  })EX"},
        {"searchDomainByDomain", R"({"domain":"example.com","company_name":"","format":"unknown","confidence":"undetermined",)"
                                 R"("did_you_mean":"","failure_reason":"","other_domain_formats":[]})"},
        {"searchDomainByDomain", R"({"domain":"example.com","company_name":"","format":"first.last","confidence":"high",)"
                                 R"("did_you_mean":"","failure_reason":"","other_domain_formats":[{"format":"first_last",)"
                                 R"("confidence":"high"},{"format":"first","confidence":"medium"}]})"},
    };
    EchoingApi api;
    EchoingClient client(api, "documented");
    const auto dir = freshTempDir("documented");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    for (const auto& [name, body] : examples) {
        EXPECT_EQ(outcomeOf(callNamed(calls, name), api, body, path), 1) << name << " with " << body;
    }
    int credits = 0;
    api.body = R"({"Credits":"123456"})";
    client.getCredits([&](ZBCreditsResponse r) { credits = r.credits; }, [](ZBErrorResponse) {});
    EXPECT_EQ(credits, 123456);
    api.body = R"({"Credits":2375323})";
    client.getCredits([&](ZBCreditsResponse r) { credits = r.credits; }, [](ZBErrorResponse) {});
    EXPECT_EQ(credits, 2375323);
    std::filesystem::remove_all(dir);
}

namespace {

/// Every JSON pointer below root in j (objects' members and arrays' items).
void collectPointers(const json& j, const json::json_pointer& at, std::vector<json::json_pointer>& out) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            const auto child = at / it.key();
            out.push_back(child);
            collectPointers(it.value(), child, out);
        }
    } else if (j.is_array()) {
        for (size_t i = 0; i < j.size(); ++i) {
            const auto child = at / i;
            out.push_back(child);
            collectPointers(j[i], child, out);
        }
    }
}

}  // namespace

namespace {

// The documented answers of the typed calls, shared by the sweeps below.
const std::vector<std::pair<std::string, std::string>>& documentedTypedExamples() {
    static const std::vector<std::pair<std::string, std::string>> examples{
        {"getCredits", R"({"Credits":2375323})"},
        {"getCredits", R"({"Credits":"-1"})"},
        {"validate", "{\n      \"address\": \"john.doe@zerobounce.net\",\n      \"status\": \"valid\",\n"
                     "      \"sub_status\": \"\",\n      \"free_email\": false,\n      \"catchall_domain\": true,\n"
                     "      \"did_you_mean\": null,\n      \"account\": \"johndoe\",\n      \"domain\": \"zerobounce.net\",\n"
                     "      \"domain_age_days\": \"3431\",\n      \"active_in_days\": \"30\",\n"
                     "      \"active_first_seen\": \"2026-02-25\",\n      \"smtp_provider\": \"g-suite\",\n"
                     "      \"mx_found\": \"true\",\n      \"mx_record\": \"aspmx.l.google.com\",\n"
                     "      \"firstname\": \"dan\",\n      \"lastname\": \"cotet\",\n      \"gender\": \"male\",\n"
                     "      \"country\": null,\n      \"region\": null,\n      \"city\": null,\n      \"zipcode\": null,\n"
                     "      \"processed_at\": \"2026-06-18 07:05:00.033\"\n  }"},
        {"validate", R"({"address":"a@example.com","Message":"Greylisted email, we will retry"})"},
        {"validate POST", R"({"address":"a@example.com","status":"valid","sub_status":"","free_email":false,)"
                          R"("catchall_domain":false,"domain_age_days":"9692","mx_found":"true","firstname":"zero"})"},
        {"validateBatch", R"({"email_batch":[{"address":"valid@example.com","status":"valid","sub_status":"",)"
                          R"("free_email":false,"did_you_mean":null,"account":null,"domain":null,"domain_age_days":"9692",)"
                          R"("smtp_provider":"example","catchall_domain":false,"mx_found":"true","mx_record":"mx.example.com",)"
                          R"("firstname":"zero","lastname":"bounce","gender":"male","country":"United States",)"
                          R"("region":"Florida","city":"West Palm Beach","zipcode":"33401",)"
                          R"("processed_at":"2023-03-23 13:30:28.105"}],)"
                          R"("errors":[{"error":"Mock error message","email_address":"invalid@example.com"}]})"},
        {"sendFile", "{\n      \"success\": true,\n      \"message\": \"File Accepted\",\n"
                     "      \"file_name\": \"Your file name.csv\",\n"
                     "      \"file_id\": \"aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff\"\n    }"},
        {"sendFile", R"({"success":true,"message":["File Accepted"],"file_name":"f.csv","file_id":"fid"})"},
        {"fileStatus", "{\n    \"success\": true,\n    \"file_id\": \"aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff\",\n"
                       "    \"file_name\": \"Your file name.csv\",\n    \"upload_date\": \"2023-04-28T15:25:41Z\",\n"
                       "    \"file_status\": \"Complete\",\n    \"file_phase_2_status\": \"Complete\",\n"
                       "    \"complete_percentage\": \"100%\",\n"
                       "    \"return_url\": \"Your return URL if provided when calling sendfile API\"\n  }"},
        {"deleteFile", "{\n    \"success\": true,\n    \"message\": \"File Deleted\",\n    \"file_name\": \"test2\",\n"
                       "    \"file_id\": \"b222a0fd-90d5-416c-8f1a-9cc3851fc823\"\n  }"},
        {"scoringSendFile", "{\n          \"success\": true,\n          \"message\": \"File Accepted\",\n"
                            "          \"file_name\": \"Your file name.csv\",\n"
                            "          \"file_id\": \"aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff\"\n      }"},
        {"scoringFileStatus", "{\n          \"success\": true,\n          \"file_id\": \"aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff\",\n"
                              "          \"file_name\": \"Your file name.csv\",\n"
                              "          \"upload_date\": \"2023-04-28T15:25:41Z\",\n          \"file_status\": \"Complete\",\n"
                              "          \"complete_percentage\": \"100%\",\n"
                              "          \"return_url\": \"Your return URL if provided when calling sendfile API\"\n      }"},
        {"scoringDeleteFile", "{\n        \"success\": true,\n        \"message\": \"File Deleted\",\n"
                              "        \"file_name\": \"test2\",\n"
                              "        \"file_id\": \"b222a0fd-90d5-416c-8f1a-9cc3851fc823\"\n    }"},
        {"getApiUsage", R"({"total":10,"status_valid":10,"status_invalid":0,"sub_status_toxic":0,)"
                        R"("start_date":"1/12/2010","end_date":"12/1/2030"})"},
        {"getActivityData", R"({"found":true,"active_in_days":"180"})"},
        {"scoreEmail", R"({"email":"a@example.com","score":10})"},
        {"findEmailByDomain 2", R"({"email":"john.doe@example.com","email_confidence":"high","domain":"",)"
                                R"("company_name":"Internet Assigned Numbers Authority","did_you_mean":"","failure_reason":""})"},
        {"searchDomainByDomain", R"({"domain":"example.com","company_name":"","format":"first.last","confidence":"high",)"
                                 R"("did_you_mean":"","failure_reason":"","other_domain_formats":[{"format":"first_last",)"
                                 R"("confidence":"high"},{"format":"first","confidence":"medium"}]})"},
        // zerobounce.net: batch validate.
        {"validateBatch", R"EX({
      "email_batch": [
          {
              "address": "john.doe@zerobounce.net",
              "status": "valid",
              "sub_status": "",
              "free_email": false,
              "catchall_domain": true,
              "did_you_mean": null,
              "account": "johndoe",
              "domain": "zerobounce.net",
              "domain_age_days": "3431",
              "active_in_days": "30",
              "active_first_seen": "2026-02-25",
              "smtp_provider": "g-suite",
              "mx_found": "true",
              "mx_record": "aspmx.l.google.com",
              "firstname": "dan",
              "lastname": "cotet",
              "gender": "male",
              "country": null,
              "region": null,
              "city": null,
              "zipcode": null,
              "processed_at": "2026-06-18 07:05:00.033"
          },
          {
              "address": "invalid@example.com",
              "status": "invalid",
              "sub_status": "mailbox_not_found",
              "free_email": false,
              "did_you_mean": null,
              "account": null,
              "domain": null,
              "domain_age_days": "9692",
              "active_in_days": "365",
              "active_first_seen": "2026-02-25",
              "smtp_provider": "example",
              "mx_found": "true",
              "mx_record": "mx.example.com",
              "catchall_domain": false,
              "firstname": "zero",
              "lastname": "bounce",
              "gender": "male",
              "country": null,
              "region": null,
              "city": null,
              "zipcode": null,
              "processed_at": "2020-09-17 17:43:11.830"
          },
          {
              "address": "disposable@example.com",
              "status": "do_not_mail",
              "sub_status": "disposable",
              "free_email": false,
              "did_you_mean": null,
              "account": null,
              "domain": null,
              "domain_age_days": "9692",
              "active_in_days": "365",
              "active_first_seen": "2026-02-25",
              "smtp_provider": "example",
              "mx_found": "true",
              "mx_record": "mx.example.com",
              "catchall_domain": false,
              "firstname": "zero",
              "lastname": "bounce",
              "gender": "male",
              "country": null,
              "region": null,
              "city": null,
              "zipcode": null,
              "processed_at": "2020-09-17 17:43:11.830"
          }
      ],
      "errors": []
  })EX"},
        // zerobounce.net: get-api-usage.
        {"getApiUsage", R"EX({
      "total": 120,
      "status_valid": 17,
      "status_invalid": 69,
      "status_catch_all": 9,
      "status_do_not_mail": 16,
      "status_spamtrap": 0,
      "status_unknown": 6,
      "sub_status_toxic": 0,
      "sub_status_disposable": 1,
      "sub_status_role_based": 1,
      "sub_status_possible_trap": 0,
      "sub_status_global_suppression": 14,
      "sub_status_timeout_exceeded": 0,
      "sub_status_mail_server_temporary_error": 0,
      "sub_status_mail_server_did_not_respond": 0,
      "sub_status_greylisted": 6,
      "sub_status_antispam_system": 0,
      "sub_status_does_not_accept_mail": 27,
      "sub_status_exception_occurred": 0,
      "sub_status_failed_syntax_check": 20,
      "sub_status_mailbox_not_found": 12,
      "sub_status_unroutable_ip_address": 0,
      "sub_status_possible_typo": 0,
      "sub_status_no_dns_entries": 10,
      "sub_status_role_based_catch_all": 0,
      "sub_status_mailbox_quota_exceeded": 0,
      "sub_status_forcible_disconnect": 0,
      "sub_status_failed_smtp_connection": 0,
      "sub_status_leading_period_removed": 0,
      "sub_status_alias_address": 2,
      "sub_status_mx_forward": 0,
      "sub_status_alternate": 0,
      "sub_status_blocked": 0,
      "sub_status_allowed": 0,
      "start_date": "1/1/2023",
      "end_date": "1/30/2024"
    })EX"},
        // zerobounce.net: file status, N/A.
        {"fileStatus", R"EX({
    "success": true,
    "file_id": "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
    "file_name": "Your file name.csv",
    "upload_date": "2023-04-28T15:25:41Z",
    "file_status": "Complete",
    "file_phase_2_status": "N/A",
    "complete_percentage": "100%",
    "return_url": "Your return URL if provided when calling sendfile API"
  })EX"},
        {"listS3files", R"([{"name":"emails.csv","size":1024,"last_modified":"2026-01-01T00:00:00Z"}])"},
    };
    return examples;
}

}  // namespace

TEST(OfflineApi, EveryNestedValueOfAnExampleIsTypeChecked) {
    // Standard section 3: a value of another JSON type than the documented
    // one, at any path of an example (a nested object, an array item, a batch
    // row, a row's field), is an API error with status 200. null is taken only
    // for an optional object field; an array item that is null is a wrong
    // type too. Credits and a score also take a JSON integer, sendfile's
    // message a list of strings. The examples are copied verbatim from
    // zerobounce.net/docs where the site has a success example, and from the
    // repo's fixtures for the other typed calls.
    const auto& examples = documentedTypedExamples();
    const std::vector<json> replacements{nullptr, true, 5, 5.5, "x", json::array(), json::object()};
    // A file job's message is a string or a list of strings on every file job
    // answer (send, delete and file status, scoring and finder/domain included).
    const std::set<std::string> fileJobCalls{
        "sendFile", "scoringSendFile", "sendEmailFinderFile", "sendDomainSearchFile",
        "deleteFile", "scoringDeleteFile", "emailFinderDeleteFile", "domainSearchDeleteFile",
        "fileStatus", "scoringFileStatus", "emailFinderFileStatus", "domainSearchFileStatus"};
    EchoingApi api;
    EchoingClient client(api, "nested-sweep");
    const auto dir = freshTempDir("nested-sweep");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    int checked = 0;
    for (const auto& [name, body] : examples) {
        const PublicCall& call = callNamed(calls, name);
        ASSERT_EQ(outcomeOf(call, api, body, path), 1) << name << " with " << body;
        const json root = json::parse(body);
        const bool greylist = root.is_object() && root.contains("Message");
        std::vector<json::json_pointer> pointers;
        collectPointers(root, json::json_pointer(), pointers);
        for (const auto& pointer : pointers) {
            const json& original = root.at(pointer);
            // A null in the example does not show the field's type.
            if (original.is_null()) continue;
            const bool member = root.at(pointer.parent_pointer()).is_object();
            const std::string key = member ? pointer.back() : "";
            for (const auto& value : replacements) {
                if (value.type() == original.type() ||
                    (value.is_number() && original.is_number() && value.is_number_float() == original.is_number_float())) {
                    continue;
                }
                const bool required = greylist ? key == "Message" : (key == "Credits" || key == "address" || key == "status");
                const bool alsoTakes = ((key == "Credits" || key == "score") && value.is_number_integer()) ||
                    (key == "message" && fileJobCalls.count(name) == 1 &&
                     (value.is_array() || value.is_string()));
                const bool ok = (value.is_null() && member && !required) || alsoTakes;
                json changed = root;
                changed[pointer] = value;
                ++checked;
                EXPECT_EQ(outcomeOf(call, api, changed.dump(), path), ok ? 1 : -1)
                    << name << " " << pointer.to_string() << " = " << value.dump() << ": " << changed.dump();
            }
        }
    }
    // 19 examples, about 600 substitutions when this was written.
    EXPECT_GE(checked, 500);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, AMissingNonRequiredFieldReadsAsEmpty) {
    // Standard section 3: a missing optional field reads exactly like a null
    // one, so each documented example with one non-required field left out, at
    // any path of an object, is still an answer. Credits, validate's address
    // and status, and a greylist answer's Message stay required.
    EchoingApi api;
    EchoingClient client(api, "missing-sweep");
    const auto dir = freshTempDir("missing-sweep");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    int checked = 0;
    for (const auto& [name, body] : documentedTypedExamples()) {
        const PublicCall& call = callNamed(calls, name);
        const json root = json::parse(body);
        const bool greylist = root.is_object() && root.contains("Message");
        std::vector<json::json_pointer> pointers;
        collectPointers(root, json::json_pointer(), pointers);
        for (const auto& pointer : pointers) {
            if (!root.at(pointer.parent_pointer()).is_object()) continue;
            const std::string key = pointer.back();
            const bool required = greylist ? key == "Message" : (key == "Credits" || key == "address" || key == "status");
            if (required) continue;
            json changed = root;
            changed[pointer.parent_pointer()].erase(key);
            ++checked;
            EXPECT_EQ(outcomeOf(call, api, changed.dump(), path), 1)
                << name << " without " << pointer.to_string() << ": " << changed.dump();
        }
    }
    // About 150 optional fields across the examples when this was written.
    EXPECT_GE(checked, 120);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, MissingValidateFieldsReadAsEmptyValues) {
    // The values a missing optional field reads as: "" for a string, false for a
    // boolean and no catch-all flag, the same as for null. Only address and
    // status are needed in the answer.
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "application/json";
    api.body = R"({"address":"a@b.c","status":"valid"})";
    bool succeeded = false;
    ZBValidateResponse seen;
    client.validate(
        "a@b.c", "", ZBValidateOptions{},
        [&](ZBValidateResponse response) {
            succeeded = true;
            seen = response;
        },
        [&](ZBErrorResponse error) { FAIL() << error.toString(); });
    EXPECT_TRUE(succeeded);
    EXPECT_EQ(seen.address, "a@b.c");
    EXPECT_EQ(seen.account, "");
    EXPECT_EQ(seen.domain, "");
    EXPECT_EQ(seen.firstName, "");
    EXPECT_EQ(seen.domainWebsiteExists, "");
    EXPECT_EQ(seen.error, "");
    EXPECT_FALSE(seen.freeEmail);
    EXPECT_FALSE(seen.mxFound);
    EXPECT_FALSE(seen.catchallDomain.has_value());
}

TEST(OfflineApi, ADeadKeyOn200IsAnErrorOnEveryCall) {
    // E2: the three dead-key spellings the API answers with on an HTTP 200,
    // over every public request method (the sendFile family of uploads, the
    // S3/SFTP jobs, Inbox Placement and the raw-JSON calls included).
    EchoingApi api;
    EchoingClient client(api, "dead-key-sweep");
    const auto dir = freshTempDir("dead-key-sweep");
    const std::string path = (dir / "out.csv").string();
    for (const std::string body : {R"({"error":"Invalid API key or your account ran out of credits"})",
             R"({"error_message":"Invalid API key or your account ran out of credits"})",
             R"({"Error":"Invalid API key or your account ran out of credits"})"}) {
        for (const auto& call : everyPublicCall(client)) {
            EXPECT_EQ(outcomeOf(call, api, body, path), -1) << call.name << " with " << body;
            EXPECT_FALSE(std::filesystem::exists(path)) << call.name << " saved a file";
        }
    }
    std::filesystem::remove_all(dir);
}

// ---- Round 17: file-job message lists, message-only finder answers, null
// fields and the HTML-sniff markers. ----

namespace {

/// The message of a file-job answer, or "<error>" when the call reported one.
template <typename Fn>
std::string fileJobMessage(Fn call) {
    std::string message = "<no response>";
    call(
        [&](auto response) { message = response.message; },
        [&](ZBErrorResponse error) {
            message = "<error " + std::to_string(error.statusCode) + ">" +
                (error.errors.empty() ? std::string() : error.errors.front());
        });
    return message;
}

}  // namespace

TEST(OfflineApi, FileJobMessageListIsJoinedWithNewlines) {
    // A file job's message is one string or a list of strings; the public
    // type is one string, so a list is joined with "\n" on every file-job
    // answer, as the send calls already keep it.
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "application/json";
    api.body = R"({"success":true,"message":["First line.","Second line."],"file_id":"fid",)"
               R"("file_name":"f.csv","file_status":"Complete"})";
    const std::string expected = "First line.\nSecond line.";
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.deleteFile("fid", s, e); }), expected);
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.scoringDeleteFile("fid", s, e); }), expected);
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.emailFinderDeleteFile("fid", s, e); }), expected);
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.domainSearchDeleteFile("fid", s, e); }), expected);
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.fileStatus("fid", s, e); }), expected);
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.scoringFileStatus("fid", s, e); }), expected);
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.emailFinderFileStatus("fid", s, e); }), expected);
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.domainSearchFileStatus("fid", s, e); }), expected);
    // A one-string message is unchanged, and null is an empty message.
    api.body = R"({"success":true,"message":"Deleted.","file_id":"fid"})";
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.deleteFile("fid", s, e); }), "Deleted.");
    api.body = R"({"success":true,"message":null,"file_id":"fid"})";
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.deleteFile("fid", s, e); }), "");
    // Another JSON type is an error with status 200.
    api.body = R"({"success":true,"message":5,"file_id":"fid"})";
    EXPECT_EQ(fileJobMessage([&](auto s, auto e) { client.deleteFile("fid", s, e); }).rfind("<error 200>", 0), 0u);
}

TEST(OfflineApi, FileJobMessageListWithANonStringItemIsAnError) {
    // A file job's message list holds strings only: a number, a boolean, a
    // null, an object or a nested list among its items is an error with
    // status 200 on every file-job answer, not joined as its text.
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "application/json";
    const std::vector<std::string> bodies = {
        R"({"success":true,"message":[5],"file_id":"fid"})",
        R"({"success":true,"message":["ok",5],"file_id":"fid"})",
        R"({"success":false,"message":[true]})",
        R"({"success":false,"message":["x",null]})",
        R"({"success":false,"message":[{"a":1}]})",
        R"({"success":false,"message":[["x"]]})",
    };
    for (const auto& body : bodies) {
        api.body = body;
        const std::string seen[] = {
            fileJobMessage([&](auto s, auto e) { client.deleteFile("fid", s, e); }),
            fileJobMessage([&](auto s, auto e) { client.scoringDeleteFile("fid", s, e); }),
            fileJobMessage([&](auto s, auto e) { client.emailFinderDeleteFile("fid", s, e); }),
            fileJobMessage([&](auto s, auto e) { client.domainSearchDeleteFile("fid", s, e); }),
            fileJobMessage([&](auto s, auto e) { client.fileStatus("fid", s, e); }),
            fileJobMessage([&](auto s, auto e) { client.scoringFileStatus("fid", s, e); }),
            fileJobMessage([&](auto s, auto e) { client.emailFinderFileStatus("fid", s, e); }),
            fileJobMessage([&](auto s, auto e) { client.domainSearchFileStatus("fid", s, e); }),
        };
        for (const auto& message : seen) {
            EXPECT_EQ(message.rfind("<error 200>", 0), 0u) << body << " gave " << message;
        }
    }
}

TEST(OfflineApi, GetFileJsonErrorListKeepsEveryLine) {
    // getFile's JSON error body: a list of lines is joined with "\n", not cut
    // to its first line.
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "application/json";
    api.body = R"({"success":false,"message":["File cannot be found.","Check the file id."]})";
    const auto dir = freshTempDir("getfile-list");
    const std::string path = (dir / "out.csv").string();
    std::string text;
    client.getFile("fid", path, nullptr, [&](ZBErrorResponse error) {
        text = error.errors.empty() ? "" : error.errors.front();
        EXPECT_EQ(error.statusCode, 200);
    });
    EXPECT_EQ(text, "File cannot be found.\nCheck the file id.");
    EXPECT_FALSE(std::filesystem::exists(path));
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, MessageOnlyFinderAnswersAreErrorsWhateverTheValue) {
    // An email-finder or domain-search body made only of message keys is an
    // error with status 200 whatever the value: a string, a blank, null or a
    // list. Only the keys decide it.
    EchoingApi api;
    EchoingClient client(api, "finder-message-only");
    const auto dir = freshTempDir("finder-message-only");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    const std::vector<std::string> bodies{
        R"({"message":"Not found"})", R"({"message":""})", R"({"message":"   "})", R"({"message":null})",
        R"({"message":["a","b"]})", R"({"message":[]})", R"({"Message":null,"error":""})", R"({"detail":["x"]})",
    };
    for (const auto& body : bodies) {
        for (const char* name : {"findEmailByDomain 4", "findEmailByCompanyName 4", "searchDomainByDomain"}) {
            EXPECT_EQ(outcomeOf(callNamed(calls, name), api, body, path), -1) << name << " with " << body;
        }
    }
    // Control: a finder answer with an email is still a result.
    EXPECT_EQ(outcomeOf(callNamed(calls, "findEmailByDomain 4"), api,
                        R"({"email":"ada@example.com","message":null})", path), 1);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, NullIsAcceptedForEveryNonRequiredField) {
    // Standard section 3: null is never an error on a non-required field. Only
    // Credits, validate's address and status, and each batch row's address and
    // status must be present and non-null. Every field a model reads is set to
    // null here, found by scanning the model sources.
    EchoingApi api;
    EchoingClient client(api, "null-sweep");
    const auto dir = freshTempDir("null-sweep");
    const std::string path = (dir / "out.csv").string();
    const auto calls = everyPublicCall(client);
    const auto raw = rawJsonMethods();
    const std::set<std::string> fields = modelFieldNames();
    EXPECT_GE(fields.size(), 70u);
    const std::set<std::string> required{"Credits", "address", "status"};
    const std::set<std::string> lists{"errors", "other_domain_formats", "email_batch"};
    std::string top;
    std::string row;
    for (const auto& field : fields) {
        if (required.count(field) == 0 && lists.count(field) == 0) {
            top += ",\"" + field + "\":null";
            row += ",\"" + field + "\":null";
        }
    }
    const std::string body =
        R"({"Credits":"7","address":"a@b.c","status":"valid","errors":[],"other_domain_formats":[],)"
        R"("email_batch":[{"address":"a@b.c","status":"valid")" + row + "}]" + top + "}";
    // A file-status body needs one non-null status field of its own (an
    // all-null one is not a status); the rest of the sweep stays null.
    std::string statusBody = body;
    for (size_t at = 0; (at = statusBody.find("\"file_id\":null", at)) != std::string::npos;) {
        statusBody.replace(at, 14, "\"file_id\":\"f1\"");
    }
    for (const auto& call : calls) {
        if (!isTypedCall(call, raw) || call.name == "listS3files") {
            continue;
        }
        const bool status = call.name.find("ileStatus") != std::string::npos;
        const std::string& sent = status ? statusBody : body;
        EXPECT_EQ(outcomeOf(call, api, sent, path), 1) << call.name << " with " << sent;
    }
    EXPECT_EQ(outcomeOf(callNamed(calls, "listS3files"), api,
                        R"([{"name":null,"size":null,"last_modified":null}])", path), 1);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, EachHtmlSniffMarkerRejectsADownload) {
    // zbBodyLooksLikeHtml has four markers: <!doctype html, <html, <head and
    // <body. Each body below carries exactly one, served as text/csv, so only
    // that marker can reject it; dropping any one lets its body be saved.
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "text/csv";
    const auto dir = freshTempDir("html-marker");
    const std::string path = (dir / "out.csv").string();
    for (const char* body : {
             "<!DOCTYPE html>\nemail\nx@example.com\n",
             "<html>x@example.com</html>",
             "<HEAD>x@example.com</HEAD>",
             "<Body>x@example.com</Body>",
         }) {
        api.body = body;
        int errors = 0;
        client.getFile("fid", path, [&](ZBGetFileResponse) { ADD_FAILURE() << body << " was saved"; },
            [&](ZBErrorResponse error) {
                ++errors;
                EXPECT_EQ(error.statusCode, 200) << body;
            });
        EXPECT_EQ(errors, 1) << body;
        EXPECT_FALSE(std::filesystem::exists(path)) << body;
    }
    std::filesystem::remove_all(dir);
}

// -- depth-first audit 1: behaviour fixes -----------------------------------

namespace {

/// A client with its own key over a scripted answer.
class KeyedScriptedClient : public ZeroBounce {
public:
    KeyedScriptedClient(ScriptedApi& api, const std::string& key) {
        initialize(key);
        requestHandler = &api;
    }
};

void writeTextFile(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
}

std::string readTextFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/// Every download call, as a lambda that runs it for the path with the two callbacks.
std::vector<std::pair<std::string, std::function<void(ZeroBounce&, const std::string&,
    OnSuccessCallback<ZBGetFileResponse>, OnErrorCallback)>>> downloadCalls() {
    using Run = std::function<void(ZeroBounce&, const std::string&, OnSuccessCallback<ZBGetFileResponse>,
                                   OnErrorCallback)>;
    return {
        {"getFile", Run([](ZeroBounce& c, const std::string& p, auto ok, auto err) { c.getFile("f", p, ok, err); })},
        {"scoringGetFile",
         Run([](ZeroBounce& c, const std::string& p, auto ok, auto err) { c.scoringGetFile("f", p, ok, err); })},
        {"emailFinderGetFile",
         Run([](ZeroBounce& c, const std::string& p, auto ok, auto err) { c.emailFinderGetFile("f", p, ok, err); })},
        {"domainSearchGetFile",
         Run([](ZeroBounce& c, const std::string& p, auto ok, auto err) { c.domainSearchGetFile("f", p, ok, err); })},
    };
}

}  // namespace

TEST(OfflineApi, HtmlBehindMoreThanTheSniffWindowOfPaddingIsNotAFile) {
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "text/csv";
    const auto dir = freshTempDir("padded-html");
    const std::string path = (dir / "out.csv").string();
    const std::vector<std::string> pads{
        std::string(2500, ' '), std::string(4095, ' '), std::string(5000, ' '), std::string(9000, ' '),
        std::string(2500, '\t') + "\xEF\xBB\xBF" + std::string(2500, ' '), std::string(3000, ' ') + "\xC2\xA0\v\f"};
    for (const auto& call : downloadCalls()) {
        for (const auto& pad : pads) {
            for (const char* page : {"<html><body>blocked</body></html>", "<!DOCTYPE html><title>x</title>"}) {
                writeTextFile(path, "OLD");
                api.body = pad + page;
                int errors = 0;
                call.second(client, path, [&](ZBGetFileResponse) { ADD_FAILURE() << call.first << " saved"; },
                    [&](ZBErrorResponse error) {
                        ++errors;
                        EXPECT_EQ(error.statusCode, 200);
                    });
                EXPECT_EQ(errors, 1) << call.first << " pad " << pad.size();
                EXPECT_EQ(readTextFile(path), "OLD") << call.first;
                size_t files = 0;
                for (const auto& entry : std::filesystem::directory_iterator(dir)) {
                    (void)entry;
                    ++files;
                }
                EXPECT_EQ(files, 1u) << call.first << " left a temp file";
            }
        }
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, ARealFileKeepsItsLeadingSpaces) {
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "text/csv";
    const auto dir = freshTempDir("padded-csv");
    const std::string path = (dir / "out.csv").string();
    api.body = std::string(3000, ' ') + "email\na@example.com\n";
    for (const auto& call : downloadCalls()) {
        std::filesystem::remove(path);
        bool saved = false;
        call.second(client, path, [&](ZBGetFileResponse) { saved = true; },
            [&](ZBErrorResponse error) { ADD_FAILURE() << call.first << ": " << error.toString(); });
        EXPECT_TRUE(saved) << call.first;
        EXPECT_EQ(readTextFile(path), api.body) << call.first;
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, JsonBehindAByteOrderMarkOrNbspIsTheApisAnswerNotAFile) {
    ScriptedApi api;
    ScriptedClient client(api);
    const auto dir = freshTempDir("bom-json");
    const std::string path = (dir / "out.csv").string();
    struct Case {
        std::string body;
        std::string type;
        std::string message;
    };
    const std::vector<Case> cases{
        {"\xEF\xBB\xBF{\"message\":\"File not ready\"}", "text/csv", "File not ready"},
        {"\xC2\xA0\xC2\xA0{\"Message\":\"File not ready\"}", "application/octet-stream", "File not ready"},
        {"\xEF\xBB\xBF" + std::string(3000, ' ') + "{\"error\":\"File not ready\"}", "text/csv", "File not ready"},
        {"[\"File not ready\"]", "text/csv", "File not ready"},
        {"\xEF\xBB\xBF[\"File not ready\",\"Try later\"]", "text/csv", "File not ready\nTry later"},
        {"{\"message\":\"File not ready\"}", "application/problem+json", "File not ready"},
        // Not JSON on a JSON type: a fixed sentence, never the raw body.
        {"File not ready", "application/problem+json", "ZeroBounce returned a response that is not valid JSON."},
    };
    for (const auto& call : downloadCalls()) {
        for (const auto& c : cases) {
            writeTextFile(path, "OLD");
            api.body = c.body;
            api.contentType = c.type;
            std::string message;
            int errors = 0;
            call.second(client, path, [&](ZBGetFileResponse) { ADD_FAILURE() << call.first << " saved " << c.body; },
                [&](ZBErrorResponse error) {
                    ++errors;
                    message = error.errors.empty() ? "" : error.errors.front();
                    EXPECT_EQ(error.statusCode, 200);
                });
            EXPECT_EQ(errors, 1) << call.first << " " << c.body;
            EXPECT_EQ(message, c.message) << call.first << " " << c.body;
            EXPECT_EQ(readTextFile(path), "OLD") << call.first;
        }
    }
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError("\xEF\xBB\xBF{\"message\":\"x\"}"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError("\xC2\xA0 {\"Error\":\"x\"}"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError(std::string(5000, ' ') + "{\"success\":false}"));
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, GetFileJsonIndicatesErrorForListsAndEmptyObjects) {
    // A list is the API saying why there is no file, behind any padding.
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError(R"(["File not ready"])"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError("[]"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError("\xEF\xBB\xBF[\"x\"]"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError("\xC2\xA0 [1]"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError(std::string(5000, ' ') + "[]"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError("{}"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError("\xEF\xBB\xBF{ }"));
    // {"success":false} stays an error; {"success":true} with no error or
    // message key is not.
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError(R"({"success":false})"));
    EXPECT_FALSE(ZeroBounce::getFileJsonIndicatesError(R"({"success":true})"));
    EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError(R"({"success":true,"message":"x"})"));
    // Not JSON, or not a list or object: not an error body.
    EXPECT_FALSE(ZeroBounce::getFileJsonIndicatesError("[oops"));
    EXPECT_FALSE(ZeroBounce::getFileJsonIndicatesError("email\na@example.com\n"));
    EXPECT_FALSE(ZeroBounce::getFileJsonIndicatesError(""));
}

TEST(OfflineApi, ADownloadJsonErrorIsAFixedSentenceNotTheRawBody) {
    ScriptedApi api;
    ScriptedClient client(api);
    const auto dir = freshTempDir("fixed-sentence");
    const std::string path = (dir / "out.csv").string();
    struct Case {
        std::string body;
        std::string type;
        std::string message;
    };
    const std::string notJson = "ZeroBounce returned a response that is not valid JSON.";
    const std::string noMessage = "ZeroBounce returned a JSON error instead of a file.";
    const std::vector<Case> cases{
        {R"({"file_id":"secret-token-1"})", "text/csv", noMessage},
        {R"({"success":true})", "application/json", noMessage},
        {"{}", "application/json", noMessage},
        {R"({"message":null,"detail":{"x":"secret-token-1"}})", "application/json", noMessage},
        {R"(["",1])", "text/csv", noMessage},
        {"{\"message\": broken secret-token-1", "application/json", notJson},
        {"secret-token-1 is not json", "application/json", notJson},
        {"secret-token-1 is not json", "application/problem+json; charset=utf-8", notJson},
        {"[secret-token-1", "text/csv", notJson},
    };
    for (const auto& call : downloadCalls()) {
        for (const auto& c : cases) {
            writeTextFile(path, "OLD");
            api.body = c.body;
            api.contentType = c.type;
            std::string message;
            int errors = 0;
            call.second(client, path, [&](ZBGetFileResponse) { ADD_FAILURE() << call.first << " saved " << c.body; },
                [&](ZBErrorResponse error) {
                    ++errors;
                    message = error.errors.empty() ? "" : error.errors.front();
                    EXPECT_EQ(error.statusCode, 200);
                });
            EXPECT_EQ(errors, 1) << call.first << " " << c.body;
            EXPECT_EQ(message, c.message) << call.first << " " << c.body;
            EXPECT_EQ(message.find("secret-token-1"), std::string::npos) << call.first << " " << c.body;
            EXPECT_EQ(readTextFile(path), "OLD") << call.first;
        }
    }
    EXPECT_EQ(ZeroBounce::formatGetFileErrorMessage(R"({"file_id":"secret-token-1"})"), noMessage);
    EXPECT_EQ(ZeroBounce::formatGetFileErrorMessage("secret-token-1"), notJson);
    EXPECT_EQ(ZeroBounce::formatGetFileErrorMessage(R"({"message":"File not ready"})"), "File not ready");
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, AWhitespaceOnlyDownloadIsAnErrorAndKeepsTheFile) {
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "text/csv";
    const auto dir = freshTempDir("blank-download");
    const std::string path = (dir / "out.csv").string();
    for (const auto& call : downloadCalls()) {
        for (const std::string body : {std::string("   \n\t"), std::string("\xEF\xBB\xBF"), std::string("\xC2\xA0\xC2\xA0 "),
                                       std::string(9000, ' ')}) {
            writeTextFile(path, "OLD");
            api.body = body;
            int errors = 0;
            call.second(client, path, [&](ZBGetFileResponse) { ADD_FAILURE() << call.first << " saved"; },
                [&](ZBErrorResponse error) {
                    ++errors;
                    EXPECT_EQ(error.statusCode, 200);
                });
            EXPECT_EQ(errors, 1) << call.first << " " << body.size();
            EXPECT_EQ(readTextFile(path), "OLD") << call.first;
        }
    }
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, AMessageOnlyOrEmptyOkBodyIsAnErrorOnTypedCalls) {
    ScriptedApi api;
    ScriptedClient client(api);
    api.contentType = "application/json";
    const auto dir = freshTempDir("message-only-typed");
    const std::string upload = (dir / "in.csv").string();
    writeTextFile(upload, "email\na@example.com\n");
    auto fileStatus = [&] {
        int ok = 0;
        int err = 0;
        client.fileStatus("f", [&](ZBFileStatusResponse) { ++ok; }, [&](ZBErrorResponse e) {
            ++err;
            EXPECT_EQ(e.statusCode, 200);
        });
        return std::make_pair(ok, err);
    };
    auto sendFile = [&] {
        int ok = 0;
        int err = 0;
        client.sendFile(upload, 1, SendFileOptions{}, [&](ZBSendFileResponse) { ++ok; }, [&](ZBErrorResponse e) {
            ++err;
            EXPECT_EQ(e.statusCode, 200);
        });
        return std::make_pair(ok, err);
    };
    {
        // Every typed method of the call table (and every download, which
        // takes any JSON answer as an error), not a hand list: a body that is
        // only a message, or empty, is an error with status 200 on each. Only
        // the raw-JSON calls (filters, list evaluator result, Inbox Placement)
        // keep such a body.
        EchoingApi sweepApi;
        EchoingClient sweepClient(sweepApi, "message-only-sweep");
        const std::string path = (dir / "out.csv").string();
        const auto calls = everyPublicCall(sweepClient);
        const auto raw = rawJsonMethods();
        int swept = 0;
        for (const char* body : {R"({"message":"m"})", R"({"Message":"m"})", R"({"detail":"m"})", "{}", "{ }", "{\n}",
                                 R"({"message":"m","file_id":null})", R"({"message":"Invalid domain","domain":null})"}) {
            swept = 0;
            for (const auto& call : calls) {
                if (!call.download && !isTypedCall(call, raw)) {
                    continue;
                }
                // Validate's greylist answer {"Message": ...} is a result.
                if ((call.name == "validate" || call.name == "validate POST") &&
                    std::string(body) == R"({"Message":"m"})") {
                    EXPECT_EQ(outcomeOf(call, sweepApi, body, path), 1) << call.name << " with " << body;
                    continue;
                }
                ++swept;
                EXPECT_EQ(outcomeOf(call, sweepApi, body, path), -1) << call.name << " with " << body;
            }
        }
        // A new typed method joins the sweep by itself; this only guards the
        // sweep against being emptied.
        EXPECT_GT(swept, 40);
        for (const char* body : {R"({"message":"m"})", "{}"}) {
            EXPECT_EQ(outcomeOf(callNamed(calls, "getApiUsage"), sweepApi, body, path), -1) << body;
        }
    }
    for (const char* body : {R"({"message":"m"})", R"({"Message":"m"})", R"({"detail":"m"})", "{}", "{ }", "{\n}",
                             R"({"message":"m","file_id":null})", R"({"message":"Invalid domain","domain":null})"}) {
        api.body = body;
        EXPECT_EQ(fileStatus(), std::make_pair(0, 1)) << "fileStatus " << body;
        EXPECT_EQ(sendFile(), std::make_pair(0, 1)) << "sendFile " << body;
    }
    // Still results.
    api.body = R"({"success":true,"message":"File Accepted"})";
    EXPECT_EQ(sendFile(), std::make_pair(1, 0));
    api.body = R"({"file_status":"Processing"})";
    EXPECT_EQ(fileStatus(), std::make_pair(1, 0));
    std::string status;
    client.fileStatus("f", [&](ZBFileStatusResponse r) { status = r.fileStatus; }, nullptr);
    EXPECT_EQ(status, "Processing");
    for (const char* body : {R"({"foo":1})", R"({"":""})"}) {
        api.body = body;
        EXPECT_EQ(fileStatus(), std::make_pair(0, 1)) << body;
    }
    // A finder / domain-search body with only a null domain has no message: a result.
    api.body = R"({"domain":null})";
    int found = 0;
    client.searchDomainByDomain("example.com", [&](ZBDomainSearchResponse) { ++found; },
        [&](ZBErrorResponse e) { ADD_FAILURE() << e.toString(); });
    EXPECT_EQ(found, 1);
    api.body = R"({"message":"Invalid domain","domain":null})";
    int refused = 0;
    client.searchDomainByDomain("example.com", [&](ZBDomainSearchResponse) { ADD_FAILURE(); },
        [&](ZBErrorResponse) { ++refused; });
    EXPECT_EQ(refused, 1);
    // Greylist: validate's bare message is a result.
    api.body = R"({"Message":"Greylist validation still in progress..."})";
    int validated = 0;
    ZBValidateOptions options;
    options.greylistProcessing = true;
    client.validate("a@b.c", "", options, [&](ZBValidateResponse) { ++validated; },
        [&](ZBErrorResponse e) { ADD_FAILURE() << e.toString(); });
    options.usePost = true;
    client.validate("a@b.c", "", options, [&](ZBValidateResponse) { ++validated; },
        [&](ZBErrorResponse e) { ADD_FAILURE() << e.toString(); });
    EXPECT_EQ(validated, 2);
    // Raw JSON calls keep any object.
    api.body = "{}";
    int raw = 0;
    client.listFilters(false, [&](const std::string&) { ++raw; }, [&](ZBErrorResponse e) { ADD_FAILURE() << e.toString(); });
    EXPECT_EQ(raw, 1);
    std::filesystem::remove_all(dir);
}

TEST(OfflineApi, ValidateOmitsIpAddressWhenNotGivenAndSendsActivityDataOnlyWhenSet) {
    for (bool post : {false, true}) {
        FakeApi api;
        OfflineClient client(api, "validate-fields-key");
        ZBValidateOptions options;
        options.usePost = post;
        client.validate("a@b.c", "", options, [](ZBValidateResponse) {}, [](ZBErrorResponse) {});
        auto request = onlyRequest(api);
        EXPECT_EQ(request.fields.count("ip_address"), 0u) << post;
        EXPECT_EQ(request.fields.count("activity_data"), 0u) << post;
        EXPECT_EQ(request.url.find("ip_address"), std::string::npos) << post;
        EXPECT_EQ(request.body.find("ip_address"), std::string::npos) << post;
        api.clear();
        options.activityData = true;
        client.validate("a@b.c", "203.0.113.9", options, [](ZBValidateResponse) {}, [](ZBErrorResponse) {});
        request = onlyRequest(api);
        EXPECT_EQ(request.fields["activity_data"], "true") << post;
        EXPECT_EQ(request.fields["ip_address"], "203.0.113.9") << post;
        // The field name is pinned on the wire.
        const std::string wire = post ? request.body : request.url;
        EXPECT_NE(wire.find("activity_data=true"), std::string::npos) << wire;
    }
}

TEST(OfflineApi, AKeyEchoedInAnotherLanguagesEscapeIsStillMasked) {
    const std::string key = "ab'cd";
    for (const char* echo : {R"(ab\U0027cd)", R"(ab\u{27}cd)", R"(ab\U{27}cd)", R"(ab\U00000027cd)", R"(ab\047cd)",
                             R"(ab\u{00000027}cd)", R"(ab\U{00000027}cd)", R"(ab\u{0027}cd)",
                             R"(ab\u0027cd)", R"(ab%5CU0027cd)", R"(ab%5Cu%7B27%7Dcd)", R"(ab%5C047cd)"}) {
        ScriptedApi api;
        api.contentType = "application/json";
        // The echo sits inside a JSON string, its backslashes escaped.
        std::string escaped;
        for (const char* c = echo; *c != '\0'; ++c) {
            escaped += *c;
            if (*c == '\\') {
                escaped += '\\';
            }
        }
        api.body = std::string(R"({"error":"bad key )") + escaped + R"("})";
        KeyedScriptedClient client(api, key);
        std::string message;
        client.getCredits([](ZBCreditsResponse) { ADD_FAILURE(); },
            [&](ZBErrorResponse error) { message = error.errors.empty() ? "" : error.errors.front(); });
        EXPECT_FALSE(message.empty()) << echo;
        EXPECT_EQ(message.find("0027"), std::string::npos) << echo << " -> " << message;
        EXPECT_EQ(message.find("047"), std::string::npos) << echo << " -> " << message;
        EXPECT_EQ(message.find("27"), std::string::npos) << echo << " -> " << message;
        EXPECT_EQ(message.find('\''), std::string::npos) << echo << " -> " << message;
        EXPECT_EQ(message.find("ab"), std::string::npos) << echo << " -> " << message;
    }
}

TEST(OfflineApi, ABaseUrlWithUserinfoOrNoHostSendsNothing) {
    FakeApi api;
    OfflineClient client(api, "userinfo-key");
    for (const char* url : {"https://@bulk.example", "https://:@bulk.example", "https://user:pass@bulk.example/v2",
                            "https://user@bulk.example?x=1"}) {
        client.setBulkApiBaseUrl(url);
        std::string message;
        int errors = 0;
        client.fileStatus("f", [](ZBFileStatusResponse) { ADD_FAILURE(); }, [&](ZBErrorResponse error) {
            ++errors;
            message = error.errors.empty() ? "" : error.errors.front();
        });
        EXPECT_EQ(errors, 1) << url;
        EXPECT_EQ(message, "url must not contain a username or password") << url;
        EXPECT_EQ(message.find("bulk.example"), std::string::npos) << url;
        EXPECT_EQ(message.find("user:"), std::string::npos) << url;
        EXPECT_EQ(message.find('@'), std::string::npos) << url;
    }
    EXPECT_EQ(api.size(), 0u);
    // An empty host: nothing, a path or query straight after the scheme, a
    // port with no host in front of it, or empty IPv6 brackets.
    for (const char* url : {"https://", "https:///v2", "https://?x", "https://:443/v2", "https://:443",
                            "https://[]/v2", "https://[]", "https://[]:443/v2"}) {
        client.setBulkApiBaseUrl(url);
        int errors = 0;
        std::string message;
        client.fileStatus("f", [](ZBFileStatusResponse) { ADD_FAILURE(); }, [&](ZBErrorResponse error) {
            ++errors;
            message = error.errors.empty() ? "" : error.errors.front();
        });
        EXPECT_EQ(errors, 1) << url;
        EXPECT_EQ(message, "url must be an https:// URL") << url;
    }
    EXPECT_EQ(api.size(), 0u);
    // An '@' after the authority (in the query) is not userinfo; an IPv6 host is a host.
    for (const char* url : {"https://[::1]:8443/v2", "https://[::1]/v2", "https://[::1]:443/v2"}) {
        api.clear();
        client.setBulkApiBaseUrl(url);
        client.fileStatus("f", [](ZBFileStatusResponse) {}, [](ZBErrorResponse) {});
        EXPECT_EQ(api.size(), 1u) << url;
    }
    api.clear();
    // A query in the base is refused (it is not userinfo, but it is not a base either).
    client.setBulkApiBaseUrl("https://bulk.example/v2?email=a@b.c");
    client.fileStatus("f", [](ZBFileStatusResponse) {}, [](ZBErrorResponse) {});
    EXPECT_EQ(api.size(), 0u);
    // Warmup refuses an empty host at initialize.
    for (const char* url : {"https://:443/v2", "https://[]/v2"}) {
        ZeroBounceWarmup empty;
        empty.initialize("warmup-key", url);
        EXPECT_FALSE(empty.isReady()) << url;
        EXPECT_EQ(empty.getInitializeError(), "base_url must be an https:// URL") << url;
    }
    {
        ZeroBounceWarmup ipv6;
        ipv6.initialize("warmup-key", "https://[::1]:443/v2");
        EXPECT_TRUE(ipv6.isReady());
    }
    // Warmup rejects it before any request, with its own wording.
    ZeroBounceWarmup warmup;
    warmup.initialize("warmup-key", "https://user:pw@warmup.example");
    std::string warmupMessage;
    warmup.getSeeds([](const std::string&) { ADD_FAILURE(); },
        [&](ZBErrorResponse error) { warmupMessage = error.errors.empty() ? "" : error.errors.front(); });
    EXPECT_EQ(warmupMessage, "base_url must not contain a username or password");
}

TEST(OfflineApi, AKeyWithUnicodeWhitespaceOrInvisibleCharactersIsRefusedButAMidKeySpaceIsSent) {
    for (const char* bad : {"ab\xC2\xA0" "cd", "ab\xEF\xBB\xBF" "cd", "ab\xE2\x80\x8B" "cd", "ab\xE2\x80\xAE" "cd",
                            "ab\xE2\x81\xA6" "cd", "ab\xD8\x80" "cd", "ab\xE0\xA2\x90" "cd", "ab\xE0\xA2\x91" "cd",
                            "ab\xC2\xAD" "cd", "ab\xEF\xBF\xB9" "cd", "ab\xF0\x9D\x85\xB3" "cd", "\xC2\xA0" "abcd",
                            "ab\x01" "cd"}) {
        FakeApi api;
        OfflineClient client(api, bad);
        std::string message;
        client.getCredits([](ZBCreditsResponse) { ADD_FAILURE(); },
            [&](ZBErrorResponse error) { message = error.errors.empty() ? "" : error.errors.front(); });
        EXPECT_EQ(message, "api_key has surrounding whitespace or control characters") << bad;
        EXPECT_EQ(api.size(), 0u) << bad;
    }
    // A byte that is not valid UTF-8 is refused too: a stray continuation or
    // lead byte, a truncated sequence, an overlong form, a surrogate, and a
    // code point past U+10FFFF.
    for (const char* bad : {"ab\x80" "cd", "ab\xC0\x80" "cd", "ab\xC1\xBF" "cd", "ab\xE2\x82" "cd",
                            "ab\xE0\x80\x80" "cd", "ab\xED\xA0\x80" "cd", "ab\xF4\x90\x80\x80" "cd",
                            "ab\xF8\x88\x80\x80\x80" "cd", "ab\xFF" "cd", "abcd\xC3"}) {
        FakeApi api;
        OfflineClient client(api, bad);
        std::string message;
        client.getCredits([](ZBCreditsResponse) { ADD_FAILURE(); },
            [&](ZBErrorResponse error) { message = error.errors.empty() ? "" : error.errors.front(); });
        EXPECT_EQ(message, "api_key has surrounding whitespace or control characters") << bad;
        EXPECT_EQ(api.size(), 0u) << bad;
    }
    FakeApi api;
    OfflineClient client(api, "ab cd");
    client.getCredits([](ZBCreditsResponse) {}, [](ZBErrorResponse e) { ADD_FAILURE() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).apiKey, "ab cd");
    // A key with an accented letter is not whitespace.
    api.clear();
    OfflineClient accented(api, "caf\xC3\xA9");
    accented.getCredits([](ZBCreditsResponse) {}, [](ZBErrorResponse e) { ADD_FAILURE() << e.toString(); });
    EXPECT_EQ(onlyRequest(api).apiKey, "caf\xC3\xA9");
}

TEST(OfflineApi, AJsonCallReportsARedirectAndAMissingErrorCallbackDoesNotThrow) {
    ScriptedApi api;
    api.status = 302;
    api.contentType = "text/html";
    api.body = "<html>moved</html>";
    ScriptedClient client(api);
    std::string message;
    long status = 0;
    client.getCredits([](ZBCreditsResponse) { ADD_FAILURE(); }, [&](ZBErrorResponse error) {
        message = error.errors.empty() ? "" : error.errors.front();
        status = error.statusCode;
    });
    EXPECT_EQ(message, "ZeroBounce returned a redirect, which this client does not follow.");
    EXPECT_EQ(status, 302);
    int raw = 0;
    client.listFilters(false, [&](const std::string&) { ADD_FAILURE(); }, [&](ZBErrorResponse error) {
        ++raw;
        EXPECT_EQ(error.statusCode, 302);
    });
    EXPECT_EQ(raw, 1);
    // A null error callback is skipped, not called.
    OnErrorCallback none;
    ZBValidateOptions options;
    options.callbackUrl = "https://example.com/hook";
    EXPECT_NO_THROW(client.validate("a@b.c", "", options, [](ZBValidateResponse) {}, none));
    options.greylistProcessing = true;
    options.callbackUrl = "   ";
    EXPECT_NO_THROW(client.validate("a@b.c", "", options, [](ZBValidateResponse) {}, none));
    EXPECT_NO_THROW(client.sendEmailFinderFile("x.csv", 0, nullptr, [](ZBSendFileResponse) {}, none));
    EmailFinderSendFileOptions finder;
    EXPECT_NO_THROW(client.sendEmailFinderFile("x.csv", 1, &finder, [](ZBSendFileResponse) {}, none));
    EXPECT_NO_THROW(client.sendDomainSearchFile("x.csv", 0, nullptr, [](ZBSendFileResponse) {}, none));
    EXPECT_NO_THROW(client.sendListEvaluatorFile("x.csv", 0, [](ZBSendFileResponse) {}, none));
    ScriptedApi quiet;
    KeyedScriptedClient empty(quiet, "");
    EXPECT_NO_THROW(empty.getCredits([](ZBCreditsResponse) {}, none));
    ZBValidateError item;
    item.error = "e";
    EXPECT_EQ(item.toString().rfind("ZBValidateError{", 0), 0u);
}

// Fixer B: the key echoed in a spelling the first forms miss.
namespace {
std::string maskedErrorFor(const std::string& key, const std::string& echoJsonString, const char* field = "error") {
    ScriptedApi api;
    api.contentType = "application/json";
    api.body = std::string("{\"") + field + "\":\"bad key " + echoJsonString + "\"}";
    KeyedScriptedClient client(api, key);
    std::string message;
    client.getCredits([](ZBCreditsResponse) { ADD_FAILURE(); },
        [&](ZBErrorResponse error) { message = error.errors.empty() ? "" : error.errors.front(); });
    return message;
}
}  // namespace

TEST(OfflineApi, AKeyEchoedInAnotherCaseIsMasked) {
    // Lesson 86: compared under Unicode full case folding, not byte-for-byte.
    const std::string uppercased = maskedErrorFor("secretk3y", "SECRETK3Y end");
    EXPECT_EQ(uppercased.find("SECRETK3Y"), std::string::npos) << uppercased;
    const std::string accented = maskedErrorFor("P\xC3\xA4ssw\xC3\xB6rd-\xC3\x9F" "eta",
                                                "P\xC3\x84SSW\xC3\x96RD-SSETA end");
    EXPECT_EQ(accented.find("SSETA"), std::string::npos) << accented;
    EXPECT_EQ(accented.find("RD-"), std::string::npos) << accented;
#ifndef _WIN32
    // The match is masked in the ORIGINAL text although the folded lengths differ.
    EXPECT_EQ(zbMaskSecret("x P\xC3\x84SSW\xC3\x96RD-SSETA y", "P\xC3\xA4ssw\xC3\xB6rd-\xC3\x9F" "eta"), "x *** y");
    EXPECT_EQ(zbMaskSecret("x SECRETK3Y y", "secretk3y"), "x *** y");
    EXPECT_EQ(zbMaskSecret("a STRASSE b", "Stra\xC3\x9F" "e"), "a *** b");
#endif
}

TEST(OfflineApi, AKeyEchoedAsHtmlEntitiesOrHexEscapesIsMasked) {
    const std::string key = "ab'cd";
    for (const char* echo : {"ab&#39;cd", "ab&#x27;cd", "ab&#0000039;cd", "ab&#39cd", "ab&apos;cd", "ab&APOS;cd",
                             "ab\\x27cd", "ab\\'cd", "ab&#x0000027;cd", "ab%26%2339%3Bcd", "ab&#37;27cd" }) {
        std::string escaped;
        for (const char* c = echo; *c; ++c) {
            escaped += *c;
            if (*c == '\\') {
                escaped += '\\';
            }
        }
        const std::string message = maskedErrorFor(key, escaped);
        EXPECT_EQ(message.find("ab"), std::string::npos) << echo << " -> " << message;
    }
    // A UTF-8 secret spelled byte by byte with \xHH, and with named entities.
    const std::string accented = maskedErrorFor("caf\xC3\xA9s", "caf\\\\xC3\\\\xA9s");
    EXPECT_EQ(accented.find("caf"), std::string::npos) << accented;
    const std::string named = maskedErrorFor("caf\xC3\xA9s", "caf&eacute;s");
    EXPECT_EQ(named.find("caf"), std::string::npos) << named;
    const std::string amp = maskedErrorFor("a&b<c", "a&amp;b&lt;c");
    EXPECT_EQ(amp.find("a&"), std::string::npos) << amp;
}

TEST(OfflineApi, AKeyInAnHtmlTitleSpelledAsEntitiesIsMasked) {
    ScriptedApi api;
    api.status = 502;
    api.contentType = "text/html";
    api.body = "<html><head><title>Bad key &#83;ECRET&#x4B;3Y here</title></head></html>";
    KeyedScriptedClient client(api, "secretk3y");
    std::string message;
    client.getCredits([](ZBCreditsResponse) { ADD_FAILURE(); },
        [&](ZBErrorResponse error) { message = error.errors.empty() ? "" : error.errors.front(); });
    EXPECT_FALSE(message.empty());
    EXPECT_EQ(message.find("ECRET"), std::string::npos) << message;
    EXPECT_EQ(message.find("ecret"), std::string::npos) << message;
}

TEST(OfflineApi, AKeyWithAnInvisibleFillerOrSelectorIsRefused) {
    // Lesson 82: one character of each range the C SDK and Rust refuse.
    for (const char* bad : {"ab\xCD\x8F" "cd",          // U+034F combining grapheme joiner
                            "ab\xE1\x85\x9F" "cd",      // U+115F
                            "ab\xE1\x85\xA0" "cd",      // U+1160
                            "ab\xE3\x85\xA4" "cd",      // U+3164
                            "ab\xEF\xBE\xA0" "cd",      // U+FFA0
                            "ab\xE2\xA0\x80" "cd",      // U+2800
                            "ab\xEF\xB8\x8F" "cd",      // U+FE0F
                            "ab\xEF\xB8\x80" "cd",      // U+FE00
                            "ab\xE1\xA0\x8B" "cd",      // U+180B
                            "ab\xE1\xA0\x8F" "cd",      // U+180F
                            "ab\xE1\x9E\xB4" "cd",      // U+17B4
                            "ab\xE1\x9E\xB5" "cd",      // U+17B5
                            "ab\xF3\xA0\x84\x80" "cd",  // U+E0100
                            "ab\xF3\xA0\x87\xAF" "cd",  // U+E01EF
                            "ab\xF3\xA0\x80\x80" "cd",  // U+E0000
                            "ab\xF3\xA0\x9F\xBF" "cd"}) {  // U+E0FFF
        FakeApi api;
        OfflineClient client(api, bad);
        std::string message;
        client.getCredits([](ZBCreditsResponse) { ADD_FAILURE(); },
            [&](ZBErrorResponse error) { message = error.errors.empty() ? "" : error.errors.front(); });
        EXPECT_EQ(message, "api_key has surrounding whitespace or control characters") << bad;
        EXPECT_EQ(api.size(), 0u) << bad;
    }
}

#ifndef _WIN32
TEST(OfflineApi, SecureWipeOverwritesBytesPastTheSizeToo) {
    // A string that was longer once keeps its old bytes past size(): the
    // wipe covers the whole capacity.
    std::string secret(100, 'k');
    const char* data = secret.data();
    secret.resize(10);
    zbSecureWipe(secret);
    EXPECT_TRUE(secret.empty());
    for (size_t i = 0; i < 100; ++i) {
        EXPECT_EQ(data[i], '\0') << i;
    }
}

TEST(OfflineApi, SecureWipeOverwritesTheBufferAndClearsTheString) {
    std::string secret(64, 'k');
    const char* data = secret.data();
    zbSecureWipe(secret);
    EXPECT_TRUE(secret.empty());
    // clear() keeps the buffer, so the bytes can be looked at: none is left.
    for (size_t i = 0; i < 64; ++i) {
        EXPECT_EQ(data[i], '\0') << i;
    }
    {
        std::string guarded(64, 'z');
        const char* guardedData = guarded.data();
        {
            ZbWipeGuard guard(guarded);
        }
        EXPECT_TRUE(guarded.empty());
        EXPECT_EQ(guardedData[0], '\0');
        EXPECT_EQ(guardedData[63], '\0');
    }
}
#endif
// ---- "success" reads as a flag only when it is one (lesson 106) -----------

namespace {

struct FlagTally {
    int successes = 0;
    int errors = 0;
};

// Every typed call against one scripted answer. withValidate / withRaw leave
// out validate (a bare message is a result there) and listFilters (a raw JSON
// call keeps any object) for the bodies those two accept.
FlagTally runEveryTypedCall(ScriptedApi& api, bool withValidate, bool withRaw) {
    ScriptedClient client(api);
    FlagTally tally;
    auto bad = [&](ZBErrorResponse) { ++tally.errors; };
    std::tm start{};
    start.tm_year = 118;
    start.tm_mday = 1;
    std::tm end = start;
    end.tm_mday = 31;
    client.getCredits([&](ZBCreditsResponse) { ++tally.successes; }, bad);
    client.getApiUsage(start, end, [&](ZBGetApiUsageResponse) { ++tally.successes; }, bad);
    client.validateBatch({{"a@example.com"}}, [&](ZBValidateBatchResponse) { ++tally.successes; }, bad);
    client.getActivityData("a@example.com", [&](ZBActivityDataResponse) { ++tally.successes; }, bad);
    client.scoreEmail("a@example.com", [&](ZBScoreEmailResponse) { ++tally.successes; }, bad);
    client.scoreEmailPost("a@example.com", [&](ZBScoreEmailResponse) { ++tally.successes; }, bad);
    client.findEmailByDomain("example.com", "Ada", [&](ZBFindEmailResponse) { ++tally.successes; }, bad);
    client.fileStatus("fid", [&](ZBFileStatusResponse) { ++tally.successes; }, bad);
    client.deleteFile("fid", [&](ZBDeleteFileResponse) { ++tally.successes; }, bad);
    if (withValidate) {
        client.validate("a@example.com", "", [&](ZBValidateResponse) { ++tally.successes; }, bad);
    }
    if (withRaw) {
        client.listFilters(false, [&](std::string) { ++tally.successes; }, bad);
    }
    return tally;
}

}  // namespace

TEST(OfflineApi, ASuccessMemberThatIsNoFlagDoesNotSwitchTheErrorRulesOff) {
    ScriptedApi api;
    api.contentType = "application/json";
    for (long status : {200L, 202L}) {
        api.status = status;
        for (const char* value : {"null", "\"\"", "\"maybe\"", "[]", "{}", "2", "-1", "0.5", "\" \""}) {
            for (const char* key : {"error", "Error", "error_message"}) {
                api.body = std::string("{\"") + key + "\":\"Invalid API key\",\"success\":" + value + "}";
                auto tally = runEveryTypedCall(api, true, true);
                EXPECT_EQ(tally.successes, 0) << api.body << " " << status;
                EXPECT_EQ(tally.errors, 11) << api.body << " " << status;
            }
            // A message beside nulls, and a body that is only the non-flag.
            for (std::string body : {std::string("{\"message\":\"m\",\"success\":") + value + "}",
                                     std::string("{\"message\":\"m\",\"domain\":null,\"success\":") + value + "}",
                                     std::string("{\"detail\":\"m\",\"success\":") + value + "}"}) {
                api.body = body;
                auto tally = runEveryTypedCall(api, false, false);
                EXPECT_EQ(tally.successes, 0) << body << " " << status;
                EXPECT_EQ(tally.errors, 9) << body << " " << status;
            }
            api.body = std::string("{\"success\":") + value + "}";
            auto tally = runEveryTypedCall(api, true, false);
            EXPECT_EQ(tally.successes, 0) << api.body << " " << status;
            EXPECT_EQ(tally.errors, 10) << api.body << " " << status;
        }
    }
}

TEST(OfflineApi, AFalseFlagInEverySpellingIsAFailureOnEveryCall) {
    ScriptedApi api;
    api.contentType = "application/json";
    for (long status : {200L, 202L}) {
        api.status = status;
        for (const char* value : {"false", "0", "0.0", "\"false\"", "\" false \"", "\"FALSE\"", "\"False\"", "\"0\"",
                                  "\"\\t0\\n\"", "0e0"}) {
            for (std::string body : {std::string("{\"success\":") + value + "}",
                                     std::string("{\"success\":") + value + ",\"message\":\"nope\"}",
                                     std::string("{\"success\":") + value + ",\"error\":\"nope\"}",
                                     std::string("{\"success\":") + value + ",\"credits\":5,\"file_id\":\"x\"}"}) {
                api.body = body;
                auto tally = runEveryTypedCall(api, true, true);
                EXPECT_EQ(tally.successes, 0) << body << " " << status;
                EXPECT_EQ(tally.errors, 11) << body << " " << status;
            }
        }
    }
}

TEST(OfflineApi, EveryTrueFlagSpellingReadsAsTrueOnTheFileParsers) {
    ScriptedApi api;
    api.contentType = "application/json";
    ScriptedClient client(api);
    for (const char* value : {"true", "1", "1.0", "\"true\"", "\" true \"", "\"TRUE \"", "\"True\"", "\"1\"", "\" 1\""}) {
        api.body = std::string("{\"success\":") + value + ",\"file_id\":\"x\",\"message\":\"ok\"}";
        int seen = 0;
        client.fileStatus("fid", [&](ZBFileStatusResponse r) { ++seen; EXPECT_TRUE(r.success) << value; },
                          [&](ZBErrorResponse e) { ADD_FAILURE() << value << e.toString(); });
        client.deleteFile("fid", [&](ZBDeleteFileResponse r) { ++seen; EXPECT_TRUE(r.success) << value; },
                          [&](ZBErrorResponse e) { ADD_FAILURE() << value << e.toString(); });
        EXPECT_EQ(seen, 2) << value;
    }
    // null is an absent flag (a result whose success is false); any other
    // non-flag beside a real field is a wrong-typed field, an API error.
    api.body = R"({"success":null,"file_id":"x"})";
    int seen = 0;
    client.fileStatus("fid", [&](ZBFileStatusResponse r) { ++seen; EXPECT_FALSE(r.success); },
                      [&](ZBErrorResponse e) { ADD_FAILURE() << e.toString(); });
    EXPECT_EQ(seen, 1);
    for (const char* value : {"2", "\"maybe\"", "[]", "\"yes\"", "{}"}) {
        api.body = std::string("{\"success\":") + value + ",\"file_id\":\"x\"}";
        int errors = 0;
        client.fileStatus("fid", [&](ZBFileStatusResponse) { ADD_FAILURE() << value; },
                          [&](ZBErrorResponse) { ++errors; });
        client.deleteFile("fid", [&](ZBDeleteFileResponse) { ADD_FAILURE() << value; },
                          [&](ZBErrorResponse) { ++errors; });
        EXPECT_EQ(errors, 2) << value;
    }
}

TEST(OfflineApi, ASuccessFlagAloneIsNotAFileStatus) {
    ScriptedApi api;
    api.contentType = "application/json";
    ScriptedClient client(api);
    for (const char* body : {R"({"success":true})", R"({"success":1})", R"({"success":"true","file_id":null})",
                             R"({"success":"maybe","file_id":null})"}) {
        api.body = body;
        int errors = 0;
        client.fileStatus("fid", [&](ZBFileStatusResponse) { ADD_FAILURE() << body; },
                          [&](ZBErrorResponse) { ++errors; });
        EXPECT_EQ(errors, 1) << body;
    }
    api.body = R"({"success":true,"file_id":"x"})";
    int seen = 0;
    client.fileStatus("fid", [&](ZBFileStatusResponse) { ++seen; }, [&](ZBErrorResponse) { ADD_FAILURE(); });
    EXPECT_EQ(seen, 1);
}

TEST(OfflineApi, TheSharedFlagReaderDecidesEachSpelling) {
    struct Case { const char* text; int flag; };
    const Case cases[] = {
        {"true", 1}, {"false", 0}, {"1", 1}, {"0", 0}, {"1.0", 1}, {"0.0", 0}, {"2", -1}, {"-1", -1}, {"0.5", -1},
        {"\"true\"", 1}, {"\" true \"", 1}, {"\"TRUE \"", 1}, {"\"True\"", 1}, {"\"1\"", 1}, {"\" 1 \"", 1},
        {"\"false\"", 0}, {"\" false \"", 0}, {"\"FALSE\"", 0}, {"\"0\"", 0}, {"\"\\t0\\r\\n\"", 0},
        {"\"\"", -1}, {"\" \"", -1}, {"\"maybe\"", -1}, {"\"yes\"", -1}, {"\"2\"", -1}, {"\"truee\"", -1},
        {"null", -1}, {"[]", -1}, {"{}", -1}, {"[true]", -1},
    };
    for (const auto& c : cases) {
        EXPECT_EQ(zbSuccessFlag(json::parse(c.text)), c.flag) << c.text;
    }
}

TEST(OfflineApi, ADownloadBodyWithAFalseOrNonFlagSuccessIsAnError) {
    for (const char* body : {R"({"success":0})", R"({"success":"0"})", R"({"success":" FALSE "})", R"({"success":0.0})",
                             R"({"success":null})", R"({"success":"maybe"})", R"({"success":[]})", R"({"success":2})"}) {
        EXPECT_TRUE(ZeroBounce::getFileJsonIndicatesError(body)) << body;
    }
    for (const char* body : {R"({"success":true})", R"({"success":1})", R"({"success":"TRUE "})"}) {
        EXPECT_FALSE(ZeroBounce::getFileJsonIndicatesError(body)) << body;
    }
}

// ---- an error body with no message text has a message, not an empty list ---

TEST(OfflineApi, AnErrorBodyWithNoMessageKeyGetsTheFixedTextOnTypedCalls) {
    const std::string fixed = "ZeroBounce returned an error with no message text.";
    ScriptedApi api;
    api.contentType = "application/json";
    api.status = 200;
    for (const char* body : {"{}", "{ }", R"({"success":"maybe"})", R"({"success":"0 ","file_id":"x"})",
                             R"({"success":false,"file_id":"x","file_name":"y"})", R"({"message":""})"}) {
        api.body = body;
        ScriptedClient client(api);
        std::vector<ZBErrorResponse> errors;
        auto bad = [&](ZBErrorResponse e) { errors.push_back(e); };
        client.getCredits([](ZBCreditsResponse) {}, bad);
        client.fileStatus("fid", [](ZBFileStatusResponse) {}, bad);
        client.deleteFile("fid", [](ZBDeleteFileResponse) {}, bad);
        client.scoreEmail("a@example.com", [](ZBScoreEmailResponse) {}, bad);
        for (const auto& e : errors) {
            ASSERT_EQ(e.errors.size(), 1u) << body;
            EXPECT_EQ(e.errors[0], fixed) << body;
        }
        EXPECT_FALSE(errors.empty()) << body;
    }
    // A message or error key still wins, and other fields add nothing.
    EXPECT_EQ(ZBErrorResponse::parseError(R"({"success":false,"error":"Invalid API key","file_id":"x"})").errors,
              std::vector<std::string>{"Invalid API key"});
    EXPECT_EQ(ZBErrorResponse::parseError("{}").errors, std::vector<std::string>{fixed});
}

// ---- an error body keeps its own text on the non-2xx path -------------------

TEST(OfflineApi, ParseErrorKeepsAJsonStringAndAnyNonObjectBodyAsText) {
    // A JSON string is its own message, unquoted.
    EXPECT_EQ(ZBErrorResponse::parseError(R"("Invalid API key")", 401).errors, std::vector<std::string>{"Invalid API key"});
    // A number, an array or a literal has no fields: the body is the text.
    for (const char* body : {"404", R"(["a","b"])", "[1,2]", "true", "null"}) {
        EXPECT_EQ(ZBErrorResponse::parseError(body, 500).errors, std::vector<std::string>{body}) << body;
    }
    // Only an object with no message text gets the fixed text.
    const std::string fixed = "ZeroBounce returned an error with no message text.";
    EXPECT_EQ(ZBErrorResponse::parseError(R"({"title":"Too Many Requests","status":429})", 429).errors,
              std::vector<std::string>{fixed});
    EXPECT_EQ(ZBErrorResponse::parseError(R"({"title":"Too Many Requests","status":429})", 429).statusCode, 429);
}

TEST(OfflineApi, NonSuccessBodiesWithoutAMessageFieldKeepTheirText) {
    struct Case { const char* body; long status; const char* expected; };
    const Case cases[] = {
        {R"("Invalid API key")", 401, "Invalid API key"},
        {"404", 404, "404"},
        {"[1,2]", 500, "[1,2]"},
        {R"({"title":"Too Many Requests","status":429})", 429, "ZeroBounce returned an error with no message text."},
        {"", 404, "Empty response from ZeroBounce (HTTP 404)"},
        {"not found", 404, "not found"},
    };
    for (const auto& c : cases) {
        std::vector<std::string> errors;
        long status = 0;
        zbReportHttpError(c.status, c.body, [&](ZBErrorResponse e) { errors = e.errors; status = e.statusCode; });
        ASSERT_EQ(errors.size(), 1u) << c.body;
        EXPECT_EQ(errors[0], c.expected) << c.body;
        EXPECT_EQ(status, c.status) << c.body;
    }
}

// ---- the key is never left in a buffer that grew ---------------------------

namespace {
std::vector<std::string> gWiped;
void recordWiped(const std::string& text) { gWiped.push_back(text); }
}  // namespace

TEST(OfflineApi, ValidateWipesTheBufferHoldingTheKeyWhenLongOptionsGrowIt) {
    for (bool usePost : {false, true}) {
        ScriptedApi api;
        api.contentType = "application/json";
        api.body = R"({"address":"a@b.c","status":"valid"})";
        ScriptedClient client(api);
        ZBValidateOptions options;
        options.usePost = usePost;
        gWiped.clear();
        zbSecureWipeObserver = &recordWiped;
        // Short email, long ip_address: the text passes 4096 bytes only after
        // the options are added.
        client.validate("a@b.c", std::string(5000, '1'), options, [](ZBValidateResponse) {}, [](ZBErrorResponse) {});
        zbSecureWipeObserver = nullptr;
        bool smallerBufferWiped = false;
        for (const auto& text : gWiped) {
            if (text.find("api_key=scripted-key") != std::string::npos && text.size() <= 4096 &&
                text.find("ip_address") == std::string::npos) {
                smallerBufferWiped = true;
            }
        }
        EXPECT_TRUE(smallerBufferWiped) << (usePost ? "POST" : "GET");
    }
}

TEST(OfflineApi, OutcomeCopiesItsKeyRatherThanMovingFromTheArgument) {
    std::ifstream in(std::string(ZB_SOURCE_DIR) + "/HttpError.h");
    ASSERT_TRUE(in.good());
    std::stringstream buffer;
    buffer << in.rdbuf();
    EXPECT_NE(buffer.str().find("explicit ZBOutcome(const std::string& apiKey) : apiKey_(apiKey)"), std::string::npos);
}
