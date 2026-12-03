#ifndef ZEROBOUNCE_H
#define ZEROBOUNCE_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "ZeroBounce/ZBErrorResponse.h"
#include "ZeroBounce/ZBCreditsResponse.h"
#include "ZeroBounce/ZBGetApiUsageResponse.h"
#include "ZeroBounce/ZBValidateResponse.h"
#include "ZeroBounce/ZBValidateBatchResponse.h"
#include "ZeroBounce/ZBSendFileResponse.h"
#include "ZeroBounce/ZBFileStatusResponse.h"
#include "ZeroBounce/ZBGetFileResponse.h"
#include "ZeroBounce/ZBDeleteFileResponse.h"
#include "ZeroBounce/ZBActivityDataResponse.h"
#include "ZeroBounce/ZBScoreEmailResponse.h"
#include "ZeroBounce/ZBFindEmailResponse.h"
#include "ZeroBounce/ZBDomainSearchResponse.h"
#include "ZeroBounce/ZBApiURL.h"
#include "ZeroBounce/Priority3Options.h"
#include "ZeroBounce/ZBS3ListFileEntry.h"

#include <cpr/cpr.h>

template<typename T>
using OnSuccessCallback = std::function<void(T response)>;

using OnErrorCallback = std::function<void(ZBErrorResponse errorResponse)>;
using OnRawJsonSuccessCallback = std::function<void(std::string jsonBody)>;

/**
 * Struct representing the options for sending files in requests.
 */
struct SendFileOptions {
    std::string returnUrl = "";
    int firstNameColumn = 0;
    int lastNameColumn = 0;
    int genderColumn = 0;
    int ipAddressColumn = 0;
    bool hasHeaderRow = true;
    /**
     * Always sent as remove_duplicate: true (the default, and the API's)
     * removes duplicate emails, false keeps them.
     */
    bool removeDuplicate = true;
    /** When set, sent as allow_phase_2 on validation sendFile only (not scoringSendFile). */
    bool allowPhase2IsSet = false;
    bool allowPhase2 = false;
};

/** Bulk getfile download_type query values (validation and scoring). */
struct ZBDownloadType {
    static constexpr const char* Phase1 = "phase_1";
    static constexpr const char* Phase2 = "phase_2";
    static constexpr const char* Combined = "combined";
};

/**
 * Optional query parameters for bulk getFile (v2).
 * downloadType empty = omit. activityData nullopt = omit (validation getFile only; ignored for scoring).
 */
struct GetFileOptions {
    std::string downloadType;
    std::optional<bool> activityData;
};

/**
 * Optional query/body parameters for GET /validate and POST /validatebatch.
 */
struct ZBValidateOptions {
    std::optional<int> timeout;
    std::optional<bool> activityData;
    std::optional<bool> verifyPlus;
    /** Adds domainWebsiteExists, domainRegistrantCompanyName and domainDetectedServices to the response. */
    std::optional<bool> domainInfo;
    /** Processes a greylisted address again instead of returning it as unknown. */
    std::optional<bool> greylistProcessing;
    /** Where the result is sent once ready. Only valid with greylistProcessing = true. */
    std::optional<std::string> callbackUrl;
    bool usePost = false;
    /**
     * Single validate only, never sent with validateBatch. Only takes effect with
     * domainInfo = true. The API waits for the domain lookup, which can add up to
     * about 30 s: keep the HTTP timeout at 60 s or more (the default is 120 s).
     * Appended last so positional initialisers keep their meaning.
     */
    std::optional<bool> awaitDomainInfo;
};

/** A per-provider seed cap for createInboxPlacementTest. */
struct InboxPlacementProviderSelection {
    long long id = 0;
    /** At least 1 when given. */
    std::optional<long long> maxSeeds;
};

/** Options for createInboxPlacementTest. Unset fields are not sent. */
struct CreateInboxPlacementTestOptions {
    /** 1 (Email, needs senderEmail), 2 (Unique ID) or 3 (Auto Alias). */
    std::optional<int> testType;
    /** The From address to match; required when testType is 1. */
    std::optional<std::string> senderEmail;
    std::optional<std::vector<long long>> providerIds;
    std::optional<std::vector<long long>> seedIds;
    std::optional<std::vector<InboxPlacementProviderSelection>> providers;
    std::optional<std::string> webhookUrl;
};

/** Filters for listInboxPlacementTests. Unset fields are not sent. */
struct ListInboxPlacementTestsOptions {
    /** "running" or "finished". */
    std::optional<std::string> status;
    /** ISO 8601 date or datetime. */
    std::optional<std::string> createdAfter;
    /** ISO 8601 date or datetime. */
    std::optional<std::string> createdBefore;
    /** From 1. */
    std::optional<int> page;
    /** 1 to 100. */
    std::optional<int> pageSize;
};

namespace zbdetail {
/**
 * Runs one request on a cpr::Session with the options given, like cpr::Get
 * and the others do, and sets CURLOPT_NOSIGNAL on the handle itself: libcurl
 * must not use signals (alarm/SIGALRM from a thread is unsafe in a
 * multi-threaded program), and a cpr built without CPR_CURL_NOSIGNAL (a system
 * copy, say) would leave it off.
 */
/**
 * Test seam: when set, called with the value given to CURLOPT_NOSIGNAL for
 * every request (libcurl cannot read the option back from a handle).
 */
inline std::atomic<void (*)(long)>& noSignalObserver() {
    static std::atomic<void (*)(long)> observer{nullptr};
    return observer;
}

template <typename Method, typename... Ts>
cpr::Response performNoSignal(Method method, Ts&&... ts) {
    cpr::Session session;
    (session.SetOption(std::forward<Ts>(ts)), ...);
    const long noSignal = 1L;
    curl_easy_setopt(session.GetCurlHolder()->handle, CURLOPT_NOSIGNAL, noSignal);
    if (auto observer = noSignalObserver().load()) {
        observer(noSignal);
    }
    return method(session);
}
}  // namespace zbdetail

/**
 * Base class for handling requests.
 */
class BaseRequestHandler {
    public:
        virtual ~BaseRequestHandler() = default;

        template <typename... Ts>
        cpr::Response Get(Ts&&... ts) {
            return doGet(std::forward<Ts>(ts)...);
        }

        cpr::Response getWithParameters(const cpr::Url& url, const cpr::Parameters& parameters) {
            return doGetWithParameters(url, parameters);
        }

        template <typename... Ts>
        cpr::Response Post(Ts&&... ts) {
            return doPost(std::forward<Ts>(ts)...);
        }

        template <typename... Ts>
        cpr::Response Put(Ts&&... ts) {
            return doPut(std::forward<Ts>(ts)...);
        }

        template <typename... Ts>
        cpr::Response Delete(Ts&&... ts) {
            return doDelete(std::forward<Ts>(ts)...);
        }

    protected:
        virtual cpr::Response doGet(const cpr::Url& url) = 0;
        virtual cpr::Response doGet(const cpr::Url& url, const cpr::Header& header) = 0;
        virtual cpr::Response doGetWithParameters(const cpr::Url& url, const cpr::Parameters& parameters) = 0;
        virtual cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) = 0;
        virtual cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Multipart& multipart) = 0;

        // PUT and DELETE are used by the Inbox Placement Tester and the Warmup
        // API. They have defaults rather than being pure so existing
        // subclasses keep compiling.
        virtual cpr::Response doPut(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Put(); }, url, header, body, cpr::Timeout{DefaultTimeoutMs},
                cpr::ConnectTimeout{DefaultConnectTimeoutMs}, cpr::Redirect{false});
        }
        virtual cpr::Response doDelete(const cpr::Url& url, const cpr::Header& header) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Delete(); }, url, header, cpr::Timeout{DefaultTimeoutMs},
                cpr::ConnectTimeout{DefaultConnectTimeoutMs}, cpr::Redirect{false});
        }
        // The Warmup API's DELETE /custom-engagement takes a JSON body.
        virtual cpr::Response doDelete(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Delete(); }, url, header, body, cpr::Timeout{DefaultTimeoutMs},
                cpr::ConnectTimeout{DefaultConnectTimeoutMs}, cpr::Redirect{false});
        }

    public:
        /** The longest one request may take, connecting included (120 s). */
        static constexpr std::int32_t DefaultTimeoutMs = 120000;
        /** The longest connecting may take, the TLS handshake included (30 s). */
        static constexpr std::int32_t DefaultConnectTimeoutMs = 30000;
};

/**
 * Class used to handle http requests made with libcpr.
 *
 * Every request has a total timeout and a connect timeout, and redirects are
 * never followed: a redirect would send the API key on to another host.
 */
class RequestHandler : public BaseRequestHandler {
    public:
        RequestHandler() = default;

        /**
         * The same handler with other timeouts, in milliseconds. Both must be
         * positive: 0 means no timeout in libcurl and a negative value is not a
         * timeout. Throws std::invalid_argument otherwise.
         */
        RequestHandler(std::int32_t timeoutMs, std::int32_t connectTimeoutMs)
            : timeout(checkedTimeout(timeoutMs, "timeoutMs")),
              connectTimeout(checkedTimeout(connectTimeoutMs, "connectTimeoutMs")) {}

        /** The total timeout of every request, in milliseconds (120000 by default). */
        std::int64_t timeoutMs() const { return static_cast<std::int64_t>(timeout.ms.count()); }
        /** The connect timeout of every request, in milliseconds (30000 by default). */
        std::int64_t connectTimeoutMs() const { return static_cast<std::int64_t>(connectTimeout.ms.count()); }

    private:
        static std::int32_t checkedTimeout(std::int32_t ms, const char* name) {
            if (ms <= 0) {
                throw std::invalid_argument(std::string(name) + " must be greater than 0");
            }
            return ms;
        }

    protected:
        cpr::Response doGet(const cpr::Url& url) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Get(); }, url, timeout, connectTimeout, cpr::Redirect{false});
        }
        cpr::Response doGet(const cpr::Url& url, const cpr::Header& header) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Get(); }, url, header, timeout, connectTimeout, cpr::Redirect{false});
        }
        cpr::Response doGetWithParameters(const cpr::Url& url, const cpr::Parameters& parameters) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Get(); }, url, parameters, timeout, connectTimeout, cpr::Redirect{false});
        }
        cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Post(); }, url, header, body, timeout, connectTimeout, cpr::Redirect{false});
        }
        cpr::Response doPost(const cpr::Url& url, const cpr::Header& header, const cpr::Multipart& multipart) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Post(); }, url, header, multipart, timeout, connectTimeout, cpr::Redirect{false});
        }
        cpr::Response doPut(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Put(); }, url, header, body, timeout, connectTimeout, cpr::Redirect{false});
        }
        cpr::Response doDelete(const cpr::Url& url, const cpr::Header& header) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Delete(); }, url, header, timeout, connectTimeout, cpr::Redirect{false});
        }
        cpr::Response doDelete(const cpr::Url& url, const cpr::Header& header, const cpr::Body& body) {
            return zbdetail::performNoSignal([](cpr::Session& s) { return s.Delete(); }, url, header, body, timeout, connectTimeout, cpr::Redirect{false});
        }

    private:
        cpr::Timeout timeout{DefaultTimeoutMs};
        cpr::ConnectTimeout connectTimeout{DefaultConnectTimeoutMs};
};

/**
 * The ZeroBounce main class. All the requests are implemented here.
 */
class ZeroBounce {
    protected:
        std::unique_ptr<BaseRequestHandler> defaultRequestHandler;
        BaseRequestHandler* requestHandler = nullptr;
    private:
        std::string apiKey;
        std::string apiBaseUrl = "https://api.zerobounce.net/v2";
        std::string bulkApiRootUrl = "https://bulkapi.zerobounce.net";
        // The list evaluator and the Inbox Placement Tester are not under the bulk /v2 path.
        std::string listEvaluatorBaseUrl = "https://bulkapi.zerobounce.net/v2/listevaluator";
        std::string inboxPlacementBaseUrl = "https://bulkapi.zerobounce.net/api/ipt";
        std::string bulkApiBaseUrl = "https://bulkapi.zerobounce.net/v2";
        std::string bulkApiScoringBaseUrl = "https://bulkapi.zerobounce.net/v2/scoring";

        /**
         * Checks if the [apiKey] is invalid or not and if it is, then it throws an error through the provided
         * [errorCallback].
         *
         * @param errorCallback the error callback
         * @return **true** if the [apiKey] is null or **false** otherwise
         */
        bool invalidApiKey(OnErrorCallback errorCallback);

        /**
         * The helper method that handles GET requests.
         *
         * @tparam T              type of the response
         * @param urlPath         the url
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         * @param allowMessageOnly true for validate only: its greylist answer is a bare message
         */
        template <typename T>
        void sendRequest(
            std::string urlPath,
            OnSuccessCallback<T> successCallback,
            OnErrorCallback errorCallback,
            bool allowMessageOnly = false
        );

        /**
         * The sendFile API allows user to send a file for bulk email validation. This method implements the actual
         * request logic.
         *
         * @param scoring                 *true* if the AI scoring should be used, or *false* otherwise
         * @param filePath                the path of the file to send
         * @param emailAddressColumnIndex the column index of the email address in the file. Index starts from 1
         * @param options                 the send file options
         * @param successCallback         the success callback
         * @param errorCallback           the error callback
         */
        void sendFileInternal(
            bool scoring,
            std::string filePath,
            int emailAddressColumnIndex,
            SendFileOptions options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Returns the status of a file submitted for email validation. This method implements the actual request logic.
         *
         * @param scoring         *true* if the AI scoring should be used, or *false* otherwise
         * @param fileId          the returned file ID when calling either the sendFile or scoringSendFile APIs
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void fileStatusInternal(
            bool scoring,
            std::string fileId,
            OnSuccessCallback<ZBFileStatusResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * The getFile API allows users to get the validation results file for the file that has  been submitted.
         * This method implements the actual request logic.
         *
         * @param scoring           *true* if the AI scoring should be used, or *false* otherwise
         * @param fileId            the returned file ID when calling sendFile API
         * @param localDownloadPath the path to which to download the file
         * @param successCallback   the success callback
         * @param errorCallback     the error callback
         */
        void getFileInternal(
            bool scoring,
            std::string fileId,
            std::string localDownloadPath,
            const GetFileOptions* getFileOptions,
            OnSuccessCallback<ZBGetFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Delete a file. This method implements the actual request logic.
         *
         * @param scoring         *true* if the AI scoring should be used, or *false* otherwise
         * @param fileId          the returned file ID when calling sendFile API
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void deleteFileInternal(
            bool scoring,
            std::string fileId,
            OnSuccessCallback<ZBDeleteFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to find the email format
         * @param company_name      The company name for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param middle_name       The middle name of the person whose email format is being searched
         * @param last_name         The last name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void findEmailInternal(
            std::string domain,
            std::string company_name,
            std::string first_name,
            std::string middle_name,
            std::string last_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Domain Search - Identifies an email domain
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to identify the domain
         * @param company_name      The company name for which to identify the domain
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void searchDomainInternal(
            std::string domain,
            std::string company_name,
            OnSuccessCallback<ZBDomainSearchResponse> successCallback,
            OnErrorCallback errorCallback
        );

    public:
        BaseRequestHandler* getRequestHandler() { return requestHandler; }
        const std::string& getApiKey() const { return apiKey; }

        ZeroBounce();
        ZeroBounce(const ZeroBounce& obj) = delete;
        /** Wipes the API key from memory before the instance goes away. */
        ~ZeroBounce();

        /**
         * Get pointer to ZeroBounce instance.
         *
         * @return ZeroBounce*
         */
        static ZeroBounce* getInstance();

        /**
         * Initializes the SDK with the default base URL.
         *
         * A key with surrounding whitespace or control characters is rejected:
         * every call then reports "api_key has surrounding whitespace or
         * control characters" to its error callback and sends nothing (the
         * previous key is not kept).
         *
         * @param apiKey the API key
         */
        void initialize(std::string apiKey);

        /**
         * Initializes the SDK.
         *
         * @param apiKey the API key
         * @param apiBaseUrl the API Base URL 
         */
        void initialize(
            std::string apiKey,
            ZBApiURL apiBaseUrl
        );

        /**
         * This API will tell you how many credits you have left on your account.
         *
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void getCredits(
            OnSuccessCallback<ZBCreditsResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Returns the API usage between the given dates.
         *
         * @param startDate       the start date of when you want to view API usage
         * @param endDate         the end date of when you want to view API usage
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void getApiUsage(
            std::tm startDate,
            std::tm endDate,
            OnSuccessCallback<ZBGetApiUsageResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Validates the given email.
         *
         * @param email           the email address you want to validate
         * @param ipAddress       the IP Address the email signed up from (Can be blank)
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void validate(
            std::string email,
            std::string ipAddress,
            OnSuccessCallback<ZBValidateResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void validate(
            std::string email,
            std::string ipAddress,
            const ZBValidateOptions& options,
            OnSuccessCallback<ZBValidateResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Validates a batch of emails.
         *
         * @param emailBatch      the ZBEmailToValidate items you want to validate
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void validateBatch(
            std::vector<ZBEmailToValidate> emailBatch,
            OnSuccessCallback<ZBValidateBatchResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void validateBatch(
            std::vector<ZBEmailToValidate> emailBatch,
            const ZBValidateOptions& options,
            OnSuccessCallback<ZBValidateBatchResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * The sendFile API allows user to send a file for bulk email validation.
         *
         * @param fifilePathle            the path of the file to send
         * @param emailAddressColumnIndex the column index of the email address in the file. Index starts from 1.
         * @param options                 the send file options
         * @param successCallback         the success callback
         * @param errorCallback           the error callback
         */
        void sendFile(
            std::string filePath,
            int emailAddressColumnIndex,
            SendFileOptions options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Returns the status of a file submitted for email validation.
         *
         * @param fileId          the returned file ID when calling sendFile API
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void fileStatus(
            std::string fileId,
            OnSuccessCallback<ZBFileStatusResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * The getFile API allows users to get the validation results file for the file been submitted using sendFile API.
         *
         * @param fileId               the returned file ID when calling sendFile API
         * @param localDownloadPath    the path to which to download the file
         * @param successCallback      the success callback
         * @param errorCallback        the error callback
         */
        void getFile(
            std::string fileId,
            std::string localDownloadPath,
            OnSuccessCallback<ZBGetFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Bulk get file with optional v2 query parameters (downloadType, activityData for validation only).
         */
        void getFileWithOptions(
            std::string fileId,
            std::string localDownloadPath,
            const GetFileOptions& options,
            OnSuccessCallback<ZBGetFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Whether a getfile response body looks like a JSON error payload (including HTTP 200).
         */
        static bool getFileJsonIndicatesError(const std::string& body);

        /**
         * Human-readable message from a getfile JSON error body.
         */
        static std::string formatGetFileErrorMessage(const std::string& body);

        /**
         * Delete a file.
         *
         * @param fileId          the returned file ID when calling sendFile API
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void deleteFile(
            std::string fileId,
            OnSuccessCallback<ZBDeleteFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * The scoringSendFile API allows user to send a file for bulk email validation.
         *
         * @param filePath                the path of the file to send
         * @param emailAddressColumnIndex the column index of the email address in the file. Index starts from 1.
         * @param options                 the send file options
         * @param successCallback         the success callback
         * @param errorCallback           the error callback
         */
        void scoringSendFile(
            std::string filePath,
            int emailAddressColumnIndex,
            SendFileOptions options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Returns the status of a file submitted for email validation using the AI Scoring request.
         *
         * @param fileId          the returned file ID when calling scoringSendFile API
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void scoringFileStatus(
            std::string fileId,
            OnSuccessCallback<ZBFileStatusResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * The scoringGetFile API allows users to get the validation results file for the file been submitted using
         * scoringSendFile API.
         *
         * @param fileId            the returned file ID when calling sendFile API
         * @param localDownloadPath the path to which to download the file
         * @param successCallback   the success callback
         * @param errorCallback     the error callback
         */
        void scoringGetFile(
            std::string fileId,
            std::string localDownloadPath,
            OnSuccessCallback<ZBGetFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Scoring bulk get file with optional downloadType (activityData is not sent).
         */
        void scoringGetFileWithOptions(
            std::string fileId,
            std::string localDownloadPath,
            const GetFileOptions& options,
            OnSuccessCallback<ZBGetFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Delete a file submitted using the scoring API.
         *
         * @param fileId          the returned file ID when calling sendFile API
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void scoringDeleteFile(
            std::string fileId,
            OnSuccessCallback<ZBDeleteFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * The request returns data regarding opens, clicks, forwards and unsubscribes that have taken place in the past
         * 30, 90, 180 or 365 days.
         *
         * @param email           the email address
         * @param successCallback the success callback
         * @param errorCallback   the error callback
         */
        void getActivityData(
            std::string email,
            OnSuccessCallback<ZBActivityDataResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Real-time AI scoring for a single email (GET /scoring).
         */
        void scoreEmail(
            std::string email,
            OnSuccessCallback<ZBScoreEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Real-time AI scoring for a single email (POST /scoring, form-encoded).
         */
        void scoreEmailPost(
            std::string email,
            OnSuccessCallback<ZBScoreEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        // Priority 3 — bulk email finder, domain search, list evaluator, filters, S3

        /**
         * Upload a file for the bulk email finder (POST /email-finder/sendfile).
         *
         * `domainColumn` is required, and so is one of `options->firstNameColumn`
         * and `options->fullNameColumn`: the finder needs a name to work from,
         * so `options` may not be null and may not leave both unset.
         */
        void sendEmailFinderFile(
            std::string filePath,
            int domainColumn,
            const EmailFinderSendFileOptions* options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void emailFinderFileStatus(
            std::string fileId,
            OnSuccessCallback<ZBFileStatusResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void emailFinderGetFile(
            std::string fileId,
            std::string localDownloadPath,
            OnSuccessCallback<ZBGetFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void emailFinderDeleteFile(
            std::string fileId,
            OnSuccessCallback<ZBDeleteFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void sendDomainSearchFile(
            std::string filePath,
            int domainColumn,
            const DomainSearchSendFileOptions* options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void domainSearchFileStatus(
            std::string fileId,
            OnSuccessCallback<ZBFileStatusResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void domainSearchGetFile(
            std::string fileId,
            std::string localDownloadPath,
            OnSuccessCallback<ZBGetFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void domainSearchDeleteFile(
            std::string fileId,
            OnSuccessCallback<ZBDeleteFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void sendListEvaluatorFile(
            std::string filePath,
            int emailAddressColumn,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void getListEvaluatorResult(
            std::string fileId,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Submit a finished evaluation for validation.
         *
         * LIVE: this takes the list evaluator's file_id as a form field, not a
         * file upload as the docs describe.
         */
        void sendEvaluatedFile(
            std::string fileId,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void addFilter(
            std::string rule,
            std::string target,
            std::string value,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void listFilters(
            bool usePost,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void deleteFilter(
            std::string rule,
            std::string target,
            std::string value,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Validate a file in your Amazon S3 bucket (POST /validateS3file).
         *
         * Shares the required fields with the other seven S3 / SFTP jobs:
         * `fileName` and `returnUrl` are both required.
         */
        void validateS3File(
            const ValidateS3FileOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Score a file in your Amazon S3 bucket (POST /scoreS3file).
         *
         * `fileName` and `returnUrl` are both required here too.
         */
        void scoreS3File(
            const ScoreS3FileOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Export a validated or scored file back to Amazon S3 (POST /exportS3file).
         *
         * `exportBucket` is optional: pass an unset one to use the export
         * bucket from your ZeroBounce settings, the way exportSFTPFile treats
         * its `export_path`.
         */
        void exportS3File(
            std::string fileId,
            std::optional<std::string> exportBucket,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        void listS3files(
            std::optional<std::string> bucket,
            std::optional<std::string> search,
            OnSuccessCallback<std::vector<ZBS3ListFileEntry>> successCallback,
            OnErrorCallback errorCallback
        );

        /** Run the email finder on a file in your Amazon S3 bucket (POST /emailFinderS3file). */
        void emailFinderS3File(
            const BulkFileJobOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /** Run domain search on a file in your Amazon S3 bucket (POST /domainSearchS3file). */
        void domainSearchS3File(
            const BulkFileJobOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        // SFTP/FTP bulk. The server, path and protocol are never sent by the SDK;
        // they come from your ZeroBounce settings.

        /**
         * Validate a file from your SFTP/FTP server (POST /validateSFTPfile).
         *
         * The docs list `file_name` as optional for this job, but the live API
         * requires it, so `options.fileName` and `options.returnUrl` are required
         * here as on the other S3 / SFTP jobs; leaving either unset is rejected
         * before a request is sent.
         */
        void validateSFTPFile(
            const BulkFileJobOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /** Score a file from your SFTP/FTP server (POST /scoreSFTPfile). */
        void scoreSFTPFile(
            const BulkFileJobOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /** Run the email finder on a file from your SFTP/FTP server (POST /emailFinderSFTPfile). */
        void emailFinderSFTPFile(
            const BulkFileJobOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /** Run domain search on a file from your SFTP/FTP server (POST /domainSearchSFTPfile). */
        void domainSearchSFTPFile(
            const BulkFileJobOptions& options,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * Export a validated or scored file back to your SFTP/FTP server (POST /exportSFTPfile).
         *
         * Note the field name: this endpoint takes `export_path`, not the
         * `export_bucket` that exportS3File uses. Pass an unset `exportPath` to
         * use the export path from your ZeroBounce settings.
         */
        void exportSFTPFile(
            std::string fileId,
            std::optional<std::string> exportPath,
            OnSuccessCallback<ZBSendFileResponse> successCallback,
            OnErrorCallback errorCallback
        );

        // The base URL setters below strip trailing slashes. Every request is
        // HTTPS only: a call whose URL is not https://, or has no host, reports
        // "url must be an https:// URL" to its error callback and sends nothing.
        // A URL with a username or password (https://user:pass@host) is refused
        // the same way, with "url must not contain a username or password".

        /** Override the list evaluator base URL. */
        void setListEvaluatorBaseUrl(const std::string& url);

        /** Override the Inbox Placement Tester base URL. */
        void setInboxPlacementBaseUrl(const std::string& url);

        /**
         * Override the bulk API root (`https://bulkapi.zerobounce.net`), which
         * the S3 and SFTP/FTP jobs, the bulk email finder and the bulk domain
         * search are built from. The list evaluator and the Inbox Placement
         * Tester are not: they have their own setters.
         */
        void setBulkApiRootUrl(const std::string& url);

        /** Override the bulk API base URL (`<root>/v2`) used by bulk validation. */
        void setBulkApiBaseUrl(const std::string& url);

        /** Override the bulk AI scoring base URL (`<root>/v2/scoring`). */
        void setBulkApiScoringBaseUrl(const std::string& url);

        // Inbox Placement Tester (bulkapi.zerobounce.net/api/ipt). LIVE: the API
        // key goes in an `Authorization: Bearer` header, never on the query
        // string, and bodies are JSON with camelCase fields.

        void getInboxPlacementProviders(
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void getInboxPlacementTestTypes(
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void createInboxPlacementTest(
            const std::string& name,
            const CreateInboxPlacementTestOptions& options,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void getInboxPlacementTest(
            const std::string& testId,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void listInboxPlacementTests(
            const ListInboxPlacementTestsOptions& options,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void deleteInboxPlacementTest(
            const std::string& testId,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void getInboxPlacementWebhook(
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        void setInboxPlacementWebhook(
            const std::string& webhookUrl,
            OnRawJsonSuccessCallback successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param middle_name       The middle name of the person whose email format is being searched
         * @param last_name         The last name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void findEmailByDomain(
            std::string domain,
            std::string first_name,
            std::string middle_name,
            std::string last_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param last_name         The last name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void findEmailByDomain(
            std::string domain,
            std::string first_name,
            std::string last_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void findEmailByDomain(
            std::string domain,
            std::string first_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param company_name      The company name for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param middle_name       The middle name of the person whose email format is being searched
         * @param last_name         The last name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void findEmailByCompanyName(
            std::string company_name,
            std::string first_name,
            std::string middle_name,
            std::string last_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param company_name      The company name for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param last_name         The last name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void findEmailByCompanyName(
            std::string company_name,
            std::string first_name,
            std::string last_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param company_name      The company name for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void findEmailByCompanyName(
            std::string company_name,
            std::string first_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Domain Search - Identifies an email domain
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to identify the domain
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void searchDomainByDomain(
            std::string domain,
            OnSuccessCallback<ZBDomainSearchResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Domain Search - Identifies an email domain
         *
         * @param zb                ZeroBounce pointer
         * @param company_name     The company name for which to identify the domain
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        void searchDomainByCompanyName(
            std::string company_name,
            OnSuccessCallback<ZBDomainSearchResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param middle_name       The middle name of the person whose email format is being searched
         * @param last_name         The last name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        [[deprecated("Use findEmail... methods for Email Finder API, or searchDomain... methods for Domain Search API")]]
        void findEmail(
            std::string domain,
            std::string first_name,
            std::string middle_name,
            std::string last_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );

        /**
         * @brief Email Address Search - Identifies and validates a person’s primary email address
         *
         * @param zb                ZeroBounce pointer
         * @param domain            The email domain for which to find the email format
         * @param first_name        The first name of the person whose email format is being searched
         * @param last_name         The last name of the person whose email format is being searched
         * @param success_callback  success callback
         * @param error_callback    error callback
         */
        [[deprecated("Use findEmail... methods for Email Finder API, or searchDomain... methods for Domain Search API")]]
        void findEmail(
            std::string domain,
            std::string first_name,
            std::string last_name,
            OnSuccessCallback<ZBFindEmailResponse> successCallback,
            OnErrorCallback errorCallback
        );
};

#endif