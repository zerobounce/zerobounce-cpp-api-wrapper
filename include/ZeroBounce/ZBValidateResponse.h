#ifndef ZBVALIDATERESPONSE_H
#define ZBVALIDATERESPONSE_H

#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "ZeroBounce/ZBValidateStatus.h"
#include "ZeroBounce/ZBValidateSubStatus.h"

using json = nlohmann::json;

/** One integration or service the domain was detected using. */
class ZBDetectedService {
    public:
        std::string name;
        std::string key;
        std::string category;

        std::string toString() const;

        static ZBDetectedService from_json(const json& j);

        bool operator==(const ZBDetectedService& other) const;
};

/** The "domain_detected_services" object: what the domain uses, with domainInfo. */
class ZBDomainDetectedServices {
    public:
        std::vector<ZBDetectedService> integrations;
        std::vector<ZBDetectedService> services;

        std::string toString() const;

        static ZBDomainDetectedServices from_json(const json& j);

        bool operator==(const ZBDomainDetectedServices& other) const;
};

/**
 * The model used for the GET /validate request.
 */
class ZBValidateResponse {
    public:
        std::string address;
        ZBValidateStatus status;
        ZBValidateSubStatus subStatus;
        std::string account;
        std::string domain;
        std::string didYouMean;
        std::string domainAgeDays;
        std::string activeInDays;
        std::string activeFirstSeen;
        bool freeEmail = false;
        bool mxFound = false;
        std::string mxRecord;
        std::string smtpProvider;
        std::optional<bool> catchallDomain;
        std::string firstName;
        std::string lastName;
        std::string gender;
        std::string city;
        std::string region;
        std::string zipCode;
        std::string country;
        std::string processedAt;
        /** With domainInfo: whether the domain has a website ("true", "false", "unchecked" or "not_found"). */
        std::string domainWebsiteExists;
        /** With domainInfo: the WHOIS registrant company, "not_found" or "unchecked". */
        std::string domainRegistrantCompanyName;
        /**
         * With domainInfo: the integrations and services the domain was detected using.
         * Unset when the API sends null or leaves the field out; with empty lists when it
         * found none.
         */
        std::optional<ZBDomainDetectedServices> domainDetectedServices;
        /** Set instead of a result while greylist processing runs. The API spells this key "Message". */
        std::string message;
        std::string error;

        std::string toString(bool isBatch = false);

        static ZBValidateResponse from_json(const json& j);

        bool operator==(const ZBValidateResponse& other) const;
};

#endif