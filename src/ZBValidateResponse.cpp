#include <sstream>

#include "ZeroBounce/utils.h"
#include "ZeroBounce/ZBValidateResponse.h"

namespace {

std::string servicesToString(const std::vector<ZBDetectedService>& list) {
    std::stringstream stringStream;
    stringStream << '[';
    for (size_t index = 0; index < list.size(); index++) {
        if (index > 0) {
            stringStream << ", ";
        }
        stringStream << list[index].toString();
    }
    stringStream << ']';
    return stringStream.str();
}

std::vector<ZBDetectedService> servicesFromJson(const json& j, const std::string& key) {
    std::vector<ZBDetectedService> list;
    if (j.count(key) == 0 || j.at(key).is_null()) {
        return list;
    }
    const json& value = j.at(key);
    const std::string path = "domain_detected_services." + key;
    if (!value.is_array()) {
        throw ZBJsonFieldTypeError(path);
    }
    for (const auto& item : value) {
        if (!item.is_object()) {
            throw ZBJsonFieldTypeError(path);
        }
        list.push_back(ZBDetectedService::from_json(item));
    }
    return list;
}

}  // namespace

std::string ZBDetectedService::toString() const {
    std::stringstream stringStream;
    stringStream << "ZBDetectedService{name='" << name << "', key='" << key <<
        "', category='" << category << "'}";
    return stringStream.str();
}

ZBDetectedService ZBDetectedService::from_json(const json& j) {
    ZBDetectedService s;
    s.name = getOrDefault<std::string>(j, "name", "");
    s.key = getOrDefault<std::string>(j, "key", "");
    s.category = getOrDefault<std::string>(j, "category", "");
    return s;
}

bool ZBDetectedService::operator==(const ZBDetectedService& other) const {
    return name == other.name && key == other.key && category == other.category;
}

std::string ZBDomainDetectedServices::toString() const {
    std::stringstream stringStream;
    stringStream << "ZBDomainDetectedServices{integrations=" << servicesToString(integrations) <<
        ", services=" << servicesToString(services) << '}';
    return stringStream.str();
}

ZBDomainDetectedServices ZBDomainDetectedServices::from_json(const json& j) {
    if (!j.is_object()) {
        throw ZBJsonFieldTypeError("domain_detected_services");
    }
    ZBDomainDetectedServices s;
    s.integrations = servicesFromJson(j, "integrations");
    s.services = servicesFromJson(j, "services");
    return s;
}

bool ZBDomainDetectedServices::operator==(const ZBDomainDetectedServices& other) const {
    return integrations == other.integrations && services == other.services;
}

std::string ZBValidateResponse::toString(bool isBatch)
{
    std::stringstream stringStream;

    if (!isBatch) {
        stringStream << "ZBValidateResponse";
    }

    stringStream << "{address='" << address << '\'' <<
                ", status=" << status <<
                ", subStatus=" << subStatus <<
                ", freeEmail=" << freeEmail <<
                ", didYouMean='" << didYouMean << '\'' <<
                ", account='" << account << '\'' <<
                ", domain='" << domain << '\'' <<
                ", domainAgeDays='" << domainAgeDays << '\'' <<
                ", activeInDays='" << activeInDays << '\'' <<
                ", activeFirstSeen='" << activeFirstSeen << '\'' <<
                ", smtpProvider='" << smtpProvider << '\'' <<
                ", catchallDomain=" << (catchallDomain.has_value() ? (catchallDomain.value() ? "true" : "false") : "null") <<
                ", mxFound=" << mxFound <<
                ", mxRecord='" << mxRecord << '\'' <<
                ", firstName='" << firstName << '\'' <<
                ", lastName='" << lastName << '\'' <<
                ", gender='" << gender << '\'' <<
                ", country='" << country << '\'' <<
                ", region='" << region << '\'' <<
                ", city='" << city << '\'' <<
                ", zipCode='" << zipCode << '\'' <<
                ", processedAt='" << processedAt << '\'' <<
                ", domainWebsiteExists='" << domainWebsiteExists << '\'' <<
                ", domainRegistrantCompanyName='" << domainRegistrantCompanyName << '\'' <<
                ", domainDetectedServices=" <<
                    (domainDetectedServices.has_value() ? domainDetectedServices->toString() : "null") <<
                ", message='" << message << '\'';

    if (!isBatch) {
        stringStream << ", error='" << error << '\'';
    }

    stringStream << '}';

    return stringStream.str();
}

ZBValidateResponse ZBValidateResponse::from_json(const json& j) {
    ZBValidateResponse r;

    // A result names its address and status, as JSON strings. The one answer
    // without them is a greylist_processing validate still in progress, which
    // carries its text in Message.
    const bool greylistAnswer = j.is_object() && j.contains("Message") && j["Message"].is_string() &&
        !j["Message"].get<std::string>().empty();
    if (!greylistAnswer) {
        zbRequireString(j, "address");
        zbRequireString(j, "status");
    }

    r.address = getOrDefault<std::string>(j, "address", "");
    r.status = getOrDefault<ZBValidateStatus>(j, "status", ZBValidateStatus::UnknownValue);
    r.subStatus = getOrDefault<ZBValidateSubStatus>(j, "sub_status", ZBValidateSubStatus::None);
    r.freeEmail = getOrDefault<bool>(j, "free_email", false);
    r.didYouMean = getOrDefault<std::string>(j, "did_you_mean", "");
    r.account = getOrDefault<std::string>(j, "account", "");
    r.domain = getOrDefault<std::string>(j, "domain", "");
    r.domainAgeDays = getOrDefault<std::string>(j, "domain_age_days", "");
    r.activeInDays = getOrDefault<std::string>(j, "active_in_days", "");
    r.activeFirstSeen = getOrDefault<std::string>(j, "active_first_seen", "");
    r.smtpProvider = getOrDefault<std::string>(j, "smtp_provider", "");

    if (j.contains("catchall_domain") && !j["catchall_domain"].is_null()) {
        r.catchallDomain = getOrDefault<bool>(j, "catchall_domain", false);
    }

    bool mxFound;
    std::istringstream ss(getOrDefault<std::string>(j, "mx_found", "false"));
    ss >> std::boolalpha >> mxFound;
    r.mxFound = mxFound;

    r.mxRecord = getOrDefault<std::string>(j, "mx_record", "");
    r.firstName = getOrDefault<std::string>(j, "firstname", "");
    r.lastName = getOrDefault<std::string>(j, "lastname", "");
    r.gender = getOrDefault<std::string>(j, "gender", "");
    r.country = getOrDefault<std::string>(j, "country", "");
    r.region = getOrDefault<std::string>(j, "region", "");
    r.city = getOrDefault<std::string>(j, "city", "");
    r.zipCode = getOrDefault<std::string>(j, "zipcode", "");
    r.processedAt = getOrDefault<std::string>(j, "processed_at", "");
    r.domainWebsiteExists = getOrDefault<std::string>(j, "domain_website_exists", "");
    r.domainRegistrantCompanyName = getOrDefault<std::string>(j, "domain_registrant_company_name", "");
    if (j.count("domain_detected_services") != 0 && !j["domain_detected_services"].is_null()) {
        r.domainDetectedServices = ZBDomainDetectedServices::from_json(j["domain_detected_services"]);
    }
    // A greylist pickup that is still running returns "Message" instead of a result.
    r.message = getOrDefault<std::string>(j, "Message", "");
    r.error = getOrDefault<std::string>(j, "error", "");

    return r;
}

bool ZBValidateResponse::operator==(const ZBValidateResponse& other) const {
    return address == other.address &&
        status == other.status &&
        subStatus == other.subStatus &&
        account == other.account &&
        domain == other.domain &&
        didYouMean == other.didYouMean &&
        domainAgeDays == other.domainAgeDays &&
        activeInDays == other.activeInDays &&
        activeFirstSeen == other.activeFirstSeen &&
        freeEmail == other.freeEmail &&
        mxFound == other.mxFound &&
        mxRecord == other.mxRecord &&
        smtpProvider == other.smtpProvider &&
        catchallDomain == other.catchallDomain &&
        firstName == other.firstName &&
        lastName == other.lastName &&
        gender == other.gender &&
        city == other.city &&
        region == other.region &&
        zipCode == other.zipCode &&
        country == other.country &&
        processedAt == other.processedAt &&
        domainDetectedServices == other.domainDetectedServices &&
        error == other.error;
}
