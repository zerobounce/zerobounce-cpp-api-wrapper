#include <ctime>
#include <string>

#include <cpr/cpr.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "ZeroBounce/ZeroBounce.h"

using json = nlohmann::json;

/**
 * Class used to handle http requests made with libcpr during tests.
 */
class MockRequestHandler : public BaseRequestHandler {
    private:
        cpr::Response response;

    protected:
        cpr::Response doGet(const cpr::Url& url) {
            lastGetUrl = url.str();
            return response;
        }
        cpr::Response doGet(const cpr::Url& url, const cpr::Header& header) {
            lastGetUrl = url.str();
            return response;
        }
        cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) {
            lastPostUrl = url.str();
            lastPostBody = body.str();
            return response;
        }
        cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Multipart& multipart) {
            lastPostUrl = url.str();
            return response;
        }
        cpr::Response doGetWithParameters(const cpr::Url&, const cpr::Parameters&) {
            return response;
        }

    public:
        std::string lastPostUrl;
        std::string lastPostBody;
        std::string lastGetUrl;

        void setResponse(cpr::Response response) {
            this->response = response;
        }
};

/**
 * The ZeroBounce test class.
 */
class ZeroBounceTest : public ZeroBounce {
    private:
        static ZeroBounceTest* instance;

    public:
        void setRequestHandler(BaseRequestHandler* handler) {
            this->requestHandler = handler;
        }

        static ZeroBounceTest* getInstance() {
            if (ZeroBounceTest::instance == nullptr) {
                ZeroBounceTest::instance = new ZeroBounceTest();
            }
            return ZeroBounceTest::instance;
        }
};

ZeroBounceTest* ZeroBounceTest::instance = nullptr;

/**
 * Function that creates a mock response to be returned by http requests.
 *
 * @param content           content of the response
 * @param statusCode        status code of the response
 * @param contentType       content type of the response
 * @return cpr::Response    generated response
 */
cpr::Response mockResponse(std::string content, long statusCode, std::string contentType = "") {
    cpr::Response reqResponse;

    reqResponse.text = content;
    reqResponse.status_code = statusCode;

    if (!contentType.empty()) {
        reqResponse.header["Content-Type"] = contentType;
    }

    return reqResponse;
}

/**
 * Class that handle tests suite.
 */
class Tests : public ::testing::Test {
    protected:
        const std::string API_KEY = "api-key";
        MockRequestHandler* mockRequestHandler;

        void SetUp() override {
            mockRequestHandler = new MockRequestHandler();
            ZeroBounceTest::getInstance()->initialize(API_KEY);
            ZeroBounceTest::getInstance()->setRequestHandler(mockRequestHandler);
        }

        void TearDown() override {
            delete mockRequestHandler;
        }
};

// --- Initialization and API key ---

TEST_F(Tests, testUninitializedApiKeyCallsErrorCallback) {
    ZeroBounceTest::getInstance()->initialize("");
    ZeroBounceTest::getInstance()->getCredits(
        [&](ZBCreditsResponse) { FAIL() << "Success callback should not be called"; },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_FALSE(errorResponse.errors.empty());
            ASSERT_TRUE(errorResponse.toString().find("initialize") != std::string::npos);
        }
    );
}

TEST_F(Tests, testGetCreditsInvalid) {
    std::string responseJson = "{\"Credits\":\"-1\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->getCredits(
        [&](ZBCreditsResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testGetCreditsValid) {
    std::string responseJson = "{\"Credits\":\"100\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBCreditsResponse expectedResponse = ZBCreditsResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->getCredits(
        [&](ZBCreditsResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testGetApiUsageInvalid) {
    std::string responseJson = "{\"error\":\"Invalid API key\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    std::tm startDate = {0};
    startDate.tm_year = 118;
    startDate.tm_mon = 0;
    startDate.tm_mday = 1;

    std::tm endDate = {0};
    endDate.tm_year = 123;
    endDate.tm_mon = 11;
    endDate.tm_mday = 12;

    ZeroBounceTest::getInstance()->getApiUsage(
        startDate,
        endDate,
        [&](ZBGetApiUsageResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testGetApiUsageValid) {
    std::string responseJson = R"({
        "total": 3,
        "status_valid": 1,
        "status_invalid": 2,
        "status_catch_all": 0,
        "status_do_not_mail": 0,
        "status_spamtrap": 0,
        "status_unknown": 0,
        "sub_status_toxic": 0,
        "sub_status_disposable": 0,
        "sub_status_role_based": 0,
        "sub_status_possible_trap": 0,
        "sub_status_global_suppression": 0,
        "sub_status_timeout_exceeded": 0,
        "sub_status_mail_server_temporary_error": 0,
        "sub_status_mail_server_did_not_respond": 0,
        "sub_status_greylisted": 0,
        "sub_status_antispam_system": 0,
        "sub_status_does_not_accept_mail": 0,
        "sub_status_exception_occurred": 0,
        "sub_status_failed_syntax_check": 0,
        "sub_status_mailbox_not_found": 2,
        "sub_status_unroutable_ip_address": 0,
        "sub_status_possible_typo": 0,
        "sub_status_no_dns_entries": 0,
        "sub_status_role_based_catch_all": 0,
        "sub_status_mailbox_quota_exceeded": 0,
        "sub_status_forcible_disconnect": 0,
        "sub_status_failed_smtp_connection": 0,
        "sub_status_accept_all": 0,
        "sub_status_mx_forward": 0,
        "sub_status_alternate": 0,
        "sub_status_blocked": 0,
        "sub_status_allowed": 0,
        "sub_status_gold": 0,
        "sub_status_role_based_accept_all": 0,
        "start_date": "1/1/2018",
        "end_date": "12/12/2019"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBGetApiUsageResponse expectedResponse = ZBGetApiUsageResponse::from_json(json::parse(responseJson));

    std::tm startDate = {0};
    startDate.tm_year = 118;
    startDate.tm_mon = 0;
    startDate.tm_mday = 1;

    std::tm endDate = {0};
    endDate.tm_year = 123;
    endDate.tm_mon = 11;
    endDate.tm_mday = 12;

    ZeroBounceTest::getInstance()->getApiUsage(
        startDate,
        endDate,
        [&](ZBGetApiUsageResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSingleEmailValidateInvalid) {
    std::string responseJson = "{\"error\":\"Invalid API key or your account ran out of credits\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->validate(
        "valid@example.com",
        "127.0.0.1",
        [&](ZBValidateResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testSingleEmailValidateValid) {
    std::string responseJson = R"({
        "address": "valid@example.com",
        "status": "valid",
        "sub_status": "",
        "free_email": false,
        "did_you_mean": null,
        "account": null,
        "domain": null,
        "domain_age_days": "9692",
        "smtp_provider": "example",
        "catchall_domain": false,
        "mx_found": "true",
        "mx_record": "mx.example.com",
        "firstname": "zero",
        "lastname": "bounce",
        "gender": "male",
        "country": null,
        "region": null,
        "city": null,
        "zipcode": null,
        "processed_at": "2023-04-05 13:29:47.553"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBValidateResponse expectedResponse = ZBValidateResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->validate(
        "valid@example.com",
        "127.0.0.1",
        [&](ZBValidateResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSubStatusAiAgentMailboxValid) {
    std::string responseJson = R"({
        "address": "agent@example.com",
        "status": "valid",
        "sub_status": "ai_agent_mailbox"
    })";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    ZeroBounceTest::getInstance()->validate(
        "agent@example.com",
        "127.0.0.1",
        [&](ZBValidateResponse response) {
            ASSERT_EQ(response.status, ZBValidateStatus::Valid);
            ASSERT_EQ(response.subStatus, ZBValidateSubStatus::AiAgentMailbox);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSubStatusAiAgentMailboxCatchAll) {
    std::string responseJson = R"({
        "address": "agent@example.com",
        "status": "catch-all",
        "sub_status": "ai_agent_mailbox"
    })";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    ZeroBounceTest::getInstance()->validate(
        "agent@example.com",
        "127.0.0.1",
        [&](ZBValidateResponse response) {
            ASSERT_EQ(response.subStatus, ZBValidateSubStatus::AiAgentMailbox);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testUnknownSubStatusFallsBackToNone) {
    // NLOHMANN_JSON_SERIALIZE_ENUM falls back to the first entry in its map,
    // which is None, so a sub_status added to the API after this SDK shipped
    // parses to None instead of throwing.
    std::string responseJson = R"({
        "address": "future@example.com",
        "status": "valid",
        "sub_status": "some_future_sub_status"
    })";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    ZeroBounceTest::getInstance()->validate(
        "future@example.com",
        "127.0.0.1",
        [&](ZBValidateResponse response) {
            ASSERT_EQ(response.status, ZBValidateStatus::Valid);
            ASSERT_EQ(response.subStatus, ZBValidateSubStatus::None);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSingleEmailValidateWithEmptyIpAddress) {
    std::string responseJson = R"({
        "address": "valid@example.com",
        "status": "valid",
        "sub_status": "",
        "free_email": false,
        "did_you_mean": null,
        "account": null,
        "domain": null,
        "domain_age_days": "9692",
        "smtp_provider": "example",
        "catchall_domain": false,
        "mx_found": "true",
        "mx_record": "mx.example.com",
        "firstname": "zero",
        "lastname": "bounce",
        "gender": "male",
        "country": null,
        "region": null,
        "city": null,
        "zipcode": null,
        "processed_at": "2023-04-05 13:29:47.553"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->validate(
        "valid@example.com",
        "",
        [&](ZBValidateResponse response) {
            ASSERT_EQ(response.address, "valid@example.com");
            ASSERT_EQ(response.status, ZBValidateStatus::Valid);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testBatchEmailValidateInvalid) {
    std::string responseJson = "{\"Message\":\"Missing parameter: email_address.\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    std::vector<ZBEmailToValidate> emails;

    ZeroBounceTest::getInstance()->validateBatch(
        emails,
        [&](ZBValidateBatchResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testSingleEmailValidateWithOptions) {
    std::string responseJson = R"({"address":"valid@example.com","status":"valid","sub_status":"","processed_at":"2023-04-05 13:29:47.553"})";
    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBValidateOptions options;
    options.timeout = 30;
    options.activityData = true;
    options.verifyPlus = false;

    ZeroBounceTest::getInstance()->validate(
        "valid@example.com",
        "",
        options,
        [&](ZBValidateResponse response) {
            ASSERT_EQ(response.address, "valid@example.com");
            ASSERT_NE(mockRequestHandler->lastGetUrl.find("timeout=30"), std::string::npos);
            ASSERT_NE(mockRequestHandler->lastGetUrl.find("activity_data=true"), std::string::npos);
            ASSERT_NE(mockRequestHandler->lastGetUrl.find("verify_plus=false"), std::string::npos);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testBatchEmailValidateValid) {
    std::string responseJson = R"({
        "email_batch": [
            {
                "address": "valid@example.com",
                "status": "valid",
                "sub_status": "",
                "free_email": false,
                "did_you_mean": null,
                "account": null,
                "domain": null,
                "domain_age_days": "9692",
                "smtp_provider": "example",
                "mx_found": "true",
                "mx_record": "mx.example.com",
                "firstname": "zero",
                "lastname": "bounce",
                "gender": "male",
                "country": null,
                "region": null,
                "city": null,
                "zipcode": null,
                "processed_at": "2023-04-05 14:35:24.051"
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
                "smtp_provider": "example",
                "mx_found": "true",
                "mx_record": "mx.example.com",
                "firstname": "zero",
                "lastname": "bounce",
                "gender": "male",
                "country": null,
                "region": null,
                "city": null,
                "zipcode": null,
                "processed_at": "2023-04-05 14:35:24.051"
            }
        ],
        "errors": []
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBValidateBatchResponse expectedResponse = ZBValidateBatchResponse::from_json(json::parse(responseJson));

    std::vector<ZBEmailToValidate> emails = {
        {"valid@example.com", "127.0.0.1"},
		{"invalid@example.com"}
    };

    ZBValidateOptions batchOptions;
    batchOptions.timeout = 60;
    batchOptions.verifyPlus = true;

    ZeroBounceTest::getInstance()->validateBatch(
        emails,
        batchOptions,
        [&](ZBValidateBatchResponse response) {
            ASSERT_EQ(response, expectedResponse);
            ASSERT_EQ(mockRequestHandler->lastPostUrl, "https://api.zerobounce.net/v2/validatebatch");
            ASSERT_EQ(mockRequestHandler->lastPostUrl.find("bulkapi"), std::string::npos);
            ASSERT_NE(mockRequestHandler->lastPostBody.find("\"timeout\":\"60\""), std::string::npos);
            ASSERT_NE(mockRequestHandler->lastPostBody.find("\"verify_plus\":true"), std::string::npos);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSendFileInvalid) {
    std::string responseJson = "{\"success\":\"False\",\"message\":[\"api_key is invalid\"]}";

    cpr::Response reqResponse = mockResponse(responseJson, 401);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    SendFileOptions options;

    ZeroBounceTest::getInstance()->sendFile(
        "../email_file.csv",
        1,
        options,
        [&](ZBSendFileResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testSendFileValid) {
    std::string responseJson = R"({
        "success":true,
        "message":"File Accepted",
        "file_name":"email_file.csv",
        "file_id":"aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 201);
    mockRequestHandler->setResponse(reqResponse);

    ZBSendFileResponse expectedResponse = ZBSendFileResponse::from_json(json::parse(responseJson));

    SendFileOptions options;

    ZeroBounceTest::getInstance()->sendFile(
        "../email_file.csv",
        1,
        options,
        [&](ZBSendFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSendFileValidWithOptions) {
    std::string responseJson = R"({
        "success":true,
        "message":"File Accepted",
        "file_name":"email_file.csv",
        "file_id":"bbbbbbbb-zzzz-xxxx-yyyy-5003727fffff"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 201);
    mockRequestHandler->setResponse(reqResponse);

    ZBSendFileResponse expectedResponse = ZBSendFileResponse::from_json(json::parse(responseJson));

    SendFileOptions options;
    options.returnUrl = "https://example.com/callback";
    options.firstNameColumn = 2;
    options.lastNameColumn = 3;
    options.genderColumn = 4;
    options.ipAddressColumn = 5;
    options.hasHeaderRow = true;
    options.removeDuplicate = false;

    ZeroBounceTest::getInstance()->sendFile(
        "../email_file.csv",
        1,
        options,
        [&](ZBSendFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testFileStatusInvalid) {
    std::string responseJson = "{\"success\":\"False\",\"message\":[\"api_key is invalid\"]}";

    cpr::Response reqResponse = mockResponse(responseJson, 401);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->fileStatus(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBFileStatusResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testFileStatusValid) {
    std::string responseJson = R"({
        "success": true,
        "file_id": "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "file_name": "email_file.csv",
        "upload_date": "10/20/2018 4:35:58 PM",
        "file_status": "Complete",
        "complete_percentage": "100%",
        "error_reason": null,
        "return_url": "Your return URL if provided when calling sendfile API"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBFileStatusResponse expectedResponse = ZBFileStatusResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->fileStatus(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBFileStatusResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testGetFileInvalid) {
    std::string responseJson = "{\"success\":false,\"message\":\"File deleted.\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->getFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "test/downloads/file.csv",
        [&](ZBGetFileResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testGetFileValid) {
    std::string responseJson =
        R"("Email Address","First Name","Last Name","Gender","ZB Status","ZB Sub Status","ZB Account","ZB Domain","ZB First Name","ZB Last Name","ZB Gender","ZB Free Email","ZB MX Found","ZB MX Record","ZB SMTP Provider","ZB Did You Mean"
        "valid@example.com","zero","bounce","","valid","","","","zero","bounce","male","False","true","mx.example.com","example",""
        )";

    cpr::Response reqResponse = mockResponse(responseJson, 200, "application/octet-stream");
    mockRequestHandler->setResponse(reqResponse);

    ZBGetFileResponse expectedResponse;
    expectedResponse.success = true;
    expectedResponse.localFilePath = "test/downloads/file.csv";

    ZeroBounceTest::getInstance()->getFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "test/downloads/file.csv",
        [&](ZBGetFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testGetFileJsonErrorHttp200) {
    std::string responseJson = R"({"success":false,"message":"not ready"})";

    cpr::Response reqResponse = mockResponse(responseJson, 200, "application/json");
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError("not ready");

    ZeroBounceTest::getInstance()->getFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "test/downloads/file.csv",
        [&](ZBGetFileResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testGetFileJsonIndicatesErrorStatic) {
    ASSERT_TRUE(ZeroBounce::getFileJsonIndicatesError(R"({"success":false,"message":""})"));
    ASSERT_FALSE(ZeroBounce::getFileJsonIndicatesError(R"({"file_id":"x"})"));
}

TEST_F(Tests, testGetFileWithOptionsValidation) {
    std::string responseJson = "\"Email Address\",\"First Name\"\n\"valid@example.com\",\"zero\"\n";

    cpr::Response reqResponse = mockResponse(responseJson, 200, "application/octet-stream");
    mockRequestHandler->setResponse(reqResponse);

    ZBGetFileResponse expectedResponse;
    expectedResponse.success = true;
    expectedResponse.localFilePath = "test/downloads/file.csv";

    GetFileOptions opts;
    opts.downloadType = ZBDownloadType::Combined;
    opts.activityData = true;

    ZeroBounceTest::getInstance()->getFileWithOptions(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "test/downloads/file.csv",
        opts,
        [&](ZBGetFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testGetFileInvalidWhenPathIsDirectory) {
    std::string csvContent = "email,name\n";
    cpr::Response reqResponse = mockResponse(csvContent, 200, "application/octet-stream");
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError("Invalid file path");

    ZeroBounceTest::getInstance()->getFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        ".",
        [&](ZBGetFileResponse) { FAIL() << "Success callback should not be called for directory path"; },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse.errors.size(), 1u);
            ASSERT_EQ(errorResponse.errors[0], "Invalid file path");
        }
    );
}

TEST_F(Tests, testDeleteFileInvalid) {
    std::string responseJson = "{\"success\":false,\"message\":\"File cannot be found.\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->deleteFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBDeleteFileResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testDeleteFileValid) {
    std::string responseJson = R"({
        "success":true,
        "message":"File Deleted",
        "file_name":"test2",
        "file_id":"b222a0fd-90d5-416c-8f1a-9cc3851fc823"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBDeleteFileResponse expectedResponse = ZBDeleteFileResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->deleteFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBDeleteFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testScoringSendFileInvalid) {
    std::string responseJson = "{\"success\":\"False\",\"message\":[\"api_key is invalid\"]}";

    cpr::Response reqResponse = mockResponse(responseJson, 401);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    SendFileOptions options;

    ZeroBounceTest::getInstance()->scoringSendFile(
        "../email_file.csv",
        1,
        options,
        [&](ZBSendFileResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testScoringSendFileValid) {
    std::string responseJson = R"({
        "success":true,
        "message":"File Accepted",
        "file_name":"email_file.csv",
        "file_id":"aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 201);
    mockRequestHandler->setResponse(reqResponse);

    ZBSendFileResponse expectedResponse = ZBSendFileResponse::from_json(json::parse(responseJson));

    SendFileOptions options;

    ZeroBounceTest::getInstance()->scoringSendFile(
        "../email_file.csv",
        1,
        options,
        [&](ZBSendFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testScoringFileStatusInvalid) {
    std::string responseJson = "{\"success\":\"False\",\"message\":[\"api_key is invalid\"]}";

    cpr::Response reqResponse = mockResponse(responseJson, 401);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->scoringFileStatus(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBFileStatusResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testScoringFileStatusValid) {
    std::string responseJson = R"({
        "success": true,
        "file_id": "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "file_name": "email_file.csv",
        "upload_date": "10/20/2018 4:35:58 PM",
        "file_status": "Complete",
        "complete_percentage": "100%",
        "error_reason": null,
        "return_url": "Your return URL if provided when calling sendfile API"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBFileStatusResponse expectedResponse = ZBFileStatusResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->scoringFileStatus(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBFileStatusResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testScoringGetFileInvalid) {
    std::string responseJson = "{\"success\":false,\"message\":\"File deleted.\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->scoringGetFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "test/downloads/ai_file.csv",
        [&](ZBGetFileResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testScoringGetFileValid) {
    std::string responseJson =
        R"("email","firstname","lastname","ZeroBounceQualityScore"
        "valid@example.com","zero","bounce","10")";

    cpr::Response reqResponse = mockResponse(responseJson, 200, "application/octet-stream");
    mockRequestHandler->setResponse(reqResponse);

    ZBGetFileResponse expectedResponse;
    expectedResponse.success = true;
    expectedResponse.localFilePath = "test/downloads/ai_file.csv";

    ZeroBounceTest::getInstance()->scoringGetFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        "test/downloads/ai_file.csv",
        [&](ZBGetFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testScoringDeleteFileInvalid) {
    std::string responseJson = "{\"success\":false,\"message\":\"File cannot be found.\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->scoringDeleteFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBDeleteFileResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testScoringDeleteFileValid) {
    std::string responseJson = R"({
        "success":true,
        "message":"File Deleted",
        "file_name":"test2",
        "file_id":"b222a0fd-90d5-416c-8f1a-9cc3851fc823"
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBDeleteFileResponse expectedResponse = ZBDeleteFileResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->scoringDeleteFile(
        "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff",
        [&](ZBDeleteFileResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testActivityDataInvalid) {
    std::string responseJson = "{\"error\":\"Invalid API key or your account ran out of credits\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 400);
    mockRequestHandler->setResponse(reqResponse);

    ZBErrorResponse expectedResponse = ZBErrorResponse::parseError(responseJson);

    ZeroBounceTest::getInstance()->getActivityData(
        "valid@example.com",
        [&](ZBActivityDataResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_EQ(errorResponse, expectedResponse);
        }
    );
}

TEST_F(Tests, testActivityDataCapped) {
    // The live API caps the count.
    ZBActivityDataResponse capped = ZBActivityDataResponse::from_json(json::parse(R"({"found":true,"active_in_days":"365+"})"));
    EXPECT_EQ(capped.activeInDays, 365);
    EXPECT_EQ(capped.activeInDaysText, "365+");
    EXPECT_NE(capped.toString().find("activeInDaysText='365+'"), std::string::npos);

    ZBActivityDataResponse exact = ZBActivityDataResponse::from_json(json::parse(R"({"found":true,"active_in_days":"365"})"));
    EXPECT_EQ(exact.activeInDays, 365);
    EXPECT_FALSE(capped == exact);

    ZBActivityDataResponse none = ZBActivityDataResponse::from_json(json::parse(R"({"found":false,"active_in_days":null})"));
    EXPECT_EQ(none.activeInDays, -1);
    EXPECT_EQ(none.activeInDaysText, "");
}

TEST_F(Tests, testActivityDataValid) {
    std::string responseJson = "{\"found\":true,\"active_in_days\":\"180\"}";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBActivityDataResponse expectedResponse = ZBActivityDataResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->getActivityData(
        "valid@example.com",
        [&](ZBActivityDataResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testScoreEmailValid) {
    std::string responseJson = R"({"email":"mark@gmail.com","score":10})";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBScoreEmailResponse expectedResponse = ZBScoreEmailResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->scoreEmail(
        "mark@gmail.com",
        [&](ZBScoreEmailResponse response) {
            ASSERT_EQ(response, expectedResponse);
            ASSERT_TRUE(mockRequestHandler->lastGetUrl.find("/scoring?") != std::string::npos);
            ASSERT_TRUE(mockRequestHandler->lastGetUrl.find("email=") != std::string::npos);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testScoreEmailPostValid) {
    std::string responseJson = R"({"email":"mark@gmail.com","score":10})";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBScoreEmailResponse expectedResponse = ZBScoreEmailResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->scoreEmailPost(
        "mark@gmail.com",
        [&](ZBScoreEmailResponse response) {
            ASSERT_EQ(response, expectedResponse);
            ASSERT_EQ(mockRequestHandler->lastPostUrl, "https://api.zerobounce.net/v2/scoring");
            ASSERT_TRUE(mockRequestHandler->lastPostBody.find("api_key=") != std::string::npos);
            ASSERT_TRUE(mockRequestHandler->lastPostBody.find("email=") != std::string::npos);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testFindMailStatusInvalid) {
    std::string responseJson = "{\n"
        "    \"email\": \"\",\n"
        "    \"email_confidence\": \"\",\n"
        "    \"domain\": \"example.com\",\n"
        "    \"company_name\": \"\",\n"
        "    \"did_you_mean\": \"\",\n"
        "    \"failure_reason\": \"\"\n"
        "}";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBFindEmailResponse expectedResponse = ZBFindEmailResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->findEmailByDomain(
        "example.com",
        "John",
        "Doe",
        [&](ZBFindEmailResponse response) {
            ASSERT_EQ(response, expectedResponse);
            ASSERT_EQ(response.toString(), expectedResponse.toString());
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testFindMailStatusValid) {
    std::string responseJson = "{\n"
        "    \"email\": \"john.doe@example.com\",\n"
        "    \"email_confidence\": \"high\",\n"
        "    \"domain\": \"example.com\",\n"
        "    \"company_name\": \"\",\n"
        "    \"did_you_mean\": \"\",\n"
        "    \"failure_reason\": \"\"\n"
        "}";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBFindEmailResponse expectedResponse = ZBFindEmailResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->findEmailByDomain(
        "example.com",
        "John",
        "Doe",
        [&](ZBFindEmailResponse response) {
            ASSERT_EQ(response, expectedResponse);
            ASSERT_EQ(response.toString(), expectedResponse.toString());
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSearchDomainStatusInvalid) {
    std::string responseJson = "{\n"
        "    \"domain\": \"example.com\",\n"
        "    \"company_name\": \"\",\n"
        "    \"format\": \"unknown\",\n"
        "    \"confidence\": \"undetermined\",\n"
        "    \"did_you_mean\": \"\",\n"
        "    \"failure_reason\": \"\",\n"
        "    \"other_domain_formats\": []\n"
        "}";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBDomainSearchResponse expectedResponse = ZBDomainSearchResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->searchDomainByDomain(
        "example.com",
        [&](ZBDomainSearchResponse response) {
            ASSERT_EQ(response, expectedResponse);
            ASSERT_EQ(response.toString(), expectedResponse.toString());
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testSearchDomainStatusValid) {
    std::string responseJson = "{\n"
        "    \"domain\": \"example.com\",\n"
        "    \"company_name\": \"\",\n"
        "    \"format\": \"first.last\",\n"
        "    \"confidence\": \"high\",\n"
        "    \"did_you_mean\": \"\",\n"
        "    \"failure_reason\": \"\",\n"
        "    \"other_domain_formats\": [\n"
        "        {\n"
        "            \"format\": \"first_last\",\n"
        "            \"confidence\": \"high\"\n"
        "        },\n"
        "        {\n"
        "            \"format\": \"first\",\n"
        "            \"confidence\": \"medium\"\n"
        "        }\n"
        "    ]\n"
        "}";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBDomainSearchResponse expectedResponse = ZBDomainSearchResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->searchDomainByDomain(
        "example.com",
        [&](ZBDomainSearchResponse response) {
            ASSERT_EQ(response, expectedResponse);
            ASSERT_EQ(response.toString(), expectedResponse.toString());
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

// --- findEmailByDomain overloads ---

TEST_F(Tests, testFindEmailByDomainFirstNameOnly) {
    std::string responseJson = R"({
        "email": "jane@example.com",
        "email_confidence": "high",
        "domain": "example.com",
        "company_name": "",
        "did_you_mean": "",
        "failure_reason": ""
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBFindEmailResponse expectedResponse = ZBFindEmailResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->findEmailByDomain(
        "example.com",
        "Jane",
        [&](ZBFindEmailResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testFindEmailByDomainWithMiddleName) {
    std::string responseJson = R"({
        "email": "john.middle.doe@example.com",
        "email_confidence": "high",
        "domain": "example.com",
        "company_name": "",
        "did_you_mean": "",
        "failure_reason": ""
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->findEmailByDomain(
        "example.com",
        "John",
        "Middle",
        "Doe",
        [&](ZBFindEmailResponse response) {
            ASSERT_EQ(response.email, "john.middle.doe@example.com");
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

// --- findEmailByCompanyName ---

TEST_F(Tests, testFindEmailByCompanyNameFull) {
    std::string responseJson = R"({
        "email": "john.doe@acme.com",
        "email_confidence": "high",
        "domain": "acme.com",
        "company_name": "Acme Inc",
        "did_you_mean": "",
        "failure_reason": ""
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->findEmailByCompanyName(
        "Acme Inc",
        "John",
        "Middle",
        "Doe",
        [&](ZBFindEmailResponse response) {
            ASSERT_EQ(response.email, "john.doe@acme.com");
            ASSERT_EQ(response.companyName, "Acme Inc");
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testFindEmailByCompanyNameFirstLast) {
    std::string responseJson = R"({
        "email": "jane@acme.com",
        "email_confidence": "medium",
        "domain": "acme.com",
        "company_name": "Acme Inc",
        "did_you_mean": "",
        "failure_reason": ""
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->findEmailByCompanyName(
        "Acme Inc",
        "Jane",
        "Doe",
        [&](ZBFindEmailResponse response) {
            ASSERT_EQ(response.email, "jane@acme.com");
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testFindEmailByCompanyNameFirstOnly) {
    std::string responseJson = R"({
        "email": "bob@acme.com",
        "email_confidence": "low",
        "domain": "acme.com",
        "company_name": "Acme Inc",
        "did_you_mean": "",
        "failure_reason": ""
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->findEmailByCompanyName(
        "Acme Inc",
        "Bob",
        [&](ZBFindEmailResponse response) {
            ASSERT_EQ(response.email, "bob@acme.com");
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

// --- searchDomainByCompanyName ---

TEST_F(Tests, testSearchDomainByCompanyNameValid) {
    std::string responseJson = R"({
        "domain": "acme.com",
        "company_name": "Acme Inc",
        "format": "first.last",
        "confidence": "high",
        "did_you_mean": "",
        "failure_reason": "",
        "other_domain_formats": []
    })";

    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZBDomainSearchResponse expectedResponse = ZBDomainSearchResponse::from_json(json::parse(responseJson));

    ZeroBounceTest::getInstance()->searchDomainByCompanyName(
        "Acme Inc",
        [&](ZBDomainSearchResponse response) {
            ASSERT_EQ(response, expectedResponse);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

// --- ZBErrorResponse::parseError ---

TEST_F(Tests, testZBErrorResponseParseErrorEmptyString) {
    ZBErrorResponse response = ZBErrorResponse::parseError("");
    ASSERT_TRUE(response.errors.empty());
}

TEST_F(Tests, testZBErrorResponseParseErrorInvalidJsonFallsBackToRawMessage) {
    std::string rawMessage = "Connection refused";
    ZBErrorResponse response = ZBErrorResponse::parseError(rawMessage);
    ASSERT_EQ(response.errors.size(), 1u);
    ASSERT_EQ(response.errors[0], rawMessage);
}

TEST_F(Tests, testZBErrorResponseParseErrorMessageArray) {
    std::string jsonStr = R"({"success": false, "message": ["Error one", "Error two"]})";
    ZBErrorResponse response = ZBErrorResponse::parseError(jsonStr);
    ASSERT_EQ(response.errors.size(), 2u);
    ASSERT_EQ(response.errors[0], "Error one");
    ASSERT_EQ(response.errors[1], "Error two");
}

TEST_F(Tests, testZBErrorResponseParseErrorErrorKey) {
    std::string jsonStr = R"({"error": "Invalid API key"})";
    ZBErrorResponse response = ZBErrorResponse::parseError(jsonStr);
    ASSERT_EQ(response.errors.size(), 1u);
    ASSERT_EQ(response.errors[0], "Invalid API key");
}

TEST_F(Tests, testZBErrorResponseOperatorEquals) {
    ZBErrorResponse a(false, {"err1"});
    ZBErrorResponse b(false, {"err1"});
    ZBErrorResponse c(false, {"err2"});
    ASSERT_EQ(a, b);
    ASSERT_NE(a, c);
}

// --- initialize with ZBApiURL ---

TEST_F(Tests, testInitializeWithApiUrlThenRequestSucceeds) {
    ZeroBounceTest::getInstance()->initialize(API_KEY, ZBApiURL::EU);
    ZeroBounceTest::getInstance()->setRequestHandler(mockRequestHandler);

    std::string responseJson = "{\"Credits\":\"50\"}";
    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->getCredits(
        [&](ZBCreditsResponse response) {
            ASSERT_EQ(response.credits, 50);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

// --- Invalid JSON / exception path ---

TEST_F(Tests, testGetCreditsValidResponseButInvalidJsonCallsErrorCallback) {
    cpr::Response reqResponse = mockResponse("not valid json", 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->getCredits(
        [&](ZBCreditsResponse) { FAIL() << "Success should not be called for invalid JSON"; },
        [&](ZBErrorResponse errorResponse) {
            ASSERT_FALSE(errorResponse.errors.empty());
        }
    );
}

TEST_F(Tests, testValidateS3FileValid) {
    std::string responseJson = R"({"success":true,"file_id":"s3-1","message":""})";
    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ValidateS3FileOptions options;
    options.fileName = "bucket/key.csv";
    // LIVE: the API rejects a job without a return URL.
    options.returnUrl = "https://example.com/done";

    ZeroBounceTest::getInstance()->validateS3File(
        options,
        [&](ZBSendFileResponse response) {
            ASSERT_TRUE(response.success);
            ASSERT_EQ(response.fileId, "s3-1");
            ASSERT_TRUE(mockRequestHandler->lastPostUrl.find("/validateS3file") != std::string::npos);
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}

TEST_F(Tests, testListS3filesValid) {
    std::string responseJson =
        R"([{"name":"uploads/list.csv","size":100,"last_modified":"2024-01-01T00:00:00Z"}])";
    cpr::Response reqResponse = mockResponse(responseJson, 200);
    mockRequestHandler->setResponse(reqResponse);

    ZeroBounceTest::getInstance()->listS3files(
        std::string("my-bucket"),
        std::string("list"),
        [&](std::vector<ZBS3ListFileEntry> entries) {
            ASSERT_EQ(entries.size(), 1u);
            ASSERT_EQ(entries[0].name, "uploads/list.csv");
            ASSERT_EQ(entries[0].size, 100);
            ASSERT_EQ(entries[0].lastModified, "2024-01-01T00:00:00Z");
            ASSERT_EQ(
                mockRequestHandler->lastGetUrl,
                "https://bulkapi.zerobounce.net/listS3files?api_key=api-key&bucket=my-bucket&search=list"
            );
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
}


// --- HTTP 200 carrying only an error body ---
//
// LIVE: an invalid or drained key answers every v2 endpoint with an HTTP 200
// and a body that is nothing but {"error": ...} -- no "success" field to gate
// on. That used to be parsed into a zeroed result struct and handed to the
// success callback, so a caller that never read .error silently got empty
// data as though it were real.

TEST_F(Tests, testGetApiUsageInvalidKeyOn200CallsErrorCallback) {
    std::string responseJson = R"({"error":"Invalid API key"})";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    std::tm startDate = {0};
    startDate.tm_year = 118;
    startDate.tm_mon = 0;
    startDate.tm_mday = 1;

    std::tm endDate = {0};
    endDate.tm_year = 123;
    endDate.tm_mon = 11;
    endDate.tm_mday = 12;

    bool errorCalled = false;
    ZeroBounceTest::getInstance()->getApiUsage(
        startDate,
        endDate,
        [&](ZBGetApiUsageResponse response) {
            FAIL() << "a zeroed result was returned as a success: " << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            errorCalled = true;
            ASSERT_EQ(errorResponse.errors.size(), 1u);
            ASSERT_EQ(errorResponse.errors[0], "Invalid API key");
        }
    );
    ASSERT_TRUE(errorCalled);
}

TEST_F(Tests, testValidateInvalidKeyOn200CallsErrorCallback) {
    std::string responseJson =
        R"({"error":"Invalid API key or your account ran out of credits"})";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    bool errorCalled = false;
    ZeroBounceTest::getInstance()->validate(
        "valid@example.com",
        "127.0.0.1",
        [&](ZBValidateResponse response) {
            FAIL() << "an empty validation was returned as a success: " << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            errorCalled = true;
            ASSERT_EQ(errorResponse.errors.size(), 1u);
            ASSERT_EQ(errorResponse.errors[0], "Invalid API key or your account ran out of credits");
        }
    );
    ASSERT_TRUE(errorCalled);
}

TEST_F(Tests, testErrorMessageFieldOn200CallsErrorCallback) {
    std::string responseJson = R"({"error_message":"Missing parameter: api_key."})";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    bool errorCalled = false;
    ZeroBounceTest::getInstance()->getCredits(
        [&](ZBCreditsResponse response) {
            FAIL() << response.toString();
        },
        [&](ZBErrorResponse errorResponse) {
            errorCalled = true;
            ASSERT_EQ(errorResponse.errors.size(), 1u);
            ASSERT_EQ(errorResponse.errors[0], "Missing parameter: api_key.");
        }
    );
    ASSERT_TRUE(errorCalled);
}

// A truthy "success" still wins over a "message" field: a bulk submit answers
// {"success": true, "message": "File Accepted"} and is a result, not an error.
TEST_F(Tests, testSuccessWithMessageFieldStillSucceeds) {
    std::string responseJson = R"({
        "success":true,
        "message":"File Accepted",
        "file_name":"email_file.csv",
        "file_id":"aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff"
    })";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    SendFileOptions options;
    bool successCalled = false;
    ZeroBounceTest::getInstance()->sendFile(
        "../email_file.csv",
        1,
        options,
        [&](ZBSendFileResponse response) {
            successCalled = true;
            ASSERT_TRUE(response.success);
            ASSERT_EQ(response.fileId, "aaaaaaaa-zzzz-xxxx-yyyy-5003727fffff");
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
    ASSERT_TRUE(successCalled);
}

// A greylist pickup still running carries "Message" with no "success" field.
// It is a result, which is why only "error"/"error_message" decide.
TEST_F(Tests, testGreylistedValidationIsNotAnError) {
    std::string responseJson = R"({
        "address":"valid@example.com",
        "status":"unknown",
        "sub_status":"greylisted",
        "Message":"Greylisted, try again later"
    })";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    bool successCalled = false;
    ZeroBounceTest::getInstance()->validate(
        "valid@example.com",
        "127.0.0.1",
        [&](ZBValidateResponse response) {
            successCalled = true;
            ASSERT_EQ(response.message, "Greylisted, try again later");
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
    ASSERT_TRUE(successCalled);
}

// LIVE: guessformat answers an invalid or drained key with an HTTP 200 and
// nothing but {"Message": ...}. It used to come back as an empty result.
TEST_F(Tests, testFinderMessageOnlyOn200CallsErrorCallback) {
    std::string responseJson = R"({"Message":"Invalid API key or your account ran out of credits"})";
    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    int errors = 0;
    auto expectDrained = [&](ZBErrorResponse errorResponse) {
        errors++;
        ASSERT_EQ(errorResponse.errors.size(), 1u);
        ASSERT_EQ(errorResponse.errors[0], "Invalid API key or your account ran out of credits");
    };
    ZeroBounceTest::getInstance()->findEmailByDomain(
        "example.com", "john",
        [&](ZBFindEmailResponse response) { FAIL() << "empty finder result: " << response.toString(); },
        expectDrained);
    ZeroBounceTest::getInstance()->searchDomainByDomain(
        "example.com",
        [&](ZBDomainSearchResponse response) { FAIL() << "empty domain search: " << response.toString(); },
        expectDrained);
    ZeroBounceTest::getInstance()->findEmail(
        "example.com", "john", "doe",
        [&](ZBFindEmailResponse response) { FAIL() << "empty finder result: " << response.toString(); },
        expectDrained);
    ASSERT_EQ(errors, 3);
}

// LIVE: the filters answer an invalid or drained key with an HTTP 200 and a
// capitalised {"Error": ...}.
TEST_F(Tests, testFiltersCapitalisedErrorOn200CallsErrorCallback) {
    std::string responseJson = R"({  "Error": "Invalid API key or your account ran out of credits"})";
    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    int errors = 0;
    auto expectDrained = [&](ZBErrorResponse errorResponse) {
        errors++;
        ASSERT_EQ(errorResponse.errors.size(), 1u);
        ASSERT_EQ(errorResponse.errors[0], "Invalid API key or your account ran out of credits");
    };
    auto noSuccess = [&](const std::string& body) { FAIL() << "error body returned as a success: " << body; };
    ZeroBounceTest::getInstance()->addFilter("allow", "email", "x@example.com", noSuccess, expectDrained);
    ZeroBounceTest::getInstance()->deleteFilter("allow", "email", "x@example.com", noSuccess, expectDrained);
    ZeroBounceTest::getInstance()->listFilters(false, noSuccess, expectDrained);
    ZeroBounceTest::getInstance()->listFilters(true, noSuccess, expectDrained);
    ASSERT_EQ(errors, 4);
}

// A repeated greylist_processing validate answers with nothing but "Message".
// That is a result, so the finder's message-only rule must not apply here.
TEST_F(Tests, testGreylistStillInProgressValidateIsAResult) {
    std::string responseJson = R"({"Message":"Greylist validation still in progress. Please try again later."})";
    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    bool successCalled = false;
    ZeroBounceTest::getInstance()->validate(
        "valid@example.com", "127.0.0.1",
        [&](ZBValidateResponse response) {
            successCalled = true;
            ASSERT_EQ(response.message, "Greylist validation still in progress. Please try again later.");
        },
        [&](ZBErrorResponse errorResponse) { FAIL() << errorResponse.toString(); });
    ASSERT_TRUE(successCalled);
}

// A filter change answers with a bare Message on success.
TEST_F(Tests, testFilterMessageSuccessIsAResult) {
    std::string responseJson = R"({"Message":"Filter has been added."})";
    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    bool successCalled = false;
    ZeroBounceTest::getInstance()->addFilter(
        "allow", "email", "x@example.com",
        [&](const std::string& body) { successCalled = true; ASSERT_NE(body.find("Filter has been added."), std::string::npos); },
        [&](ZBErrorResponse errorResponse) { FAIL() << errorResponse.toString(); });
    ASSERT_TRUE(successCalled);
}

// Batch validate reports per-address failures in a nested "errors" array while
// the call itself succeeded.
TEST_F(Tests, testBatchNestedErrorsAreNotAFailure) {
    std::string responseJson =
        R"({"email_batch":[],"errors":[{"email_address":"bad@","error":"Invalid email address"}]})";

    mockRequestHandler->setResponse(mockResponse(responseJson, 200));

    std::vector<ZBEmailToValidate> emails;
    emails.push_back(ZBEmailToValidate("bad@", "127.0.0.1"));

    bool successCalled = false;
    ZeroBounceTest::getInstance()->validateBatch(
        emails,
        [&](ZBValidateBatchResponse response) {
            successCalled = true;
            ASSERT_EQ(response.errors.size(), 1u);
            ASSERT_EQ(response.errors.front().error, "Invalid email address");
        },
        [&](ZBErrorResponse errorResponse) {
            FAIL() << errorResponse.toString();
        }
    );
    ASSERT_TRUE(successCalled);
}
