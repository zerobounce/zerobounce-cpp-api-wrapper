#ifndef ZBACTIVITYDATARESPONSE_H
#define ZBACTIVITYDATARESPONSE_H

#include <string>

#include <nlohmann/json.hpp>

using json = nlohmann::json;

/**
 * The model used for the GET /activity request.
 */
class ZBActivityDataResponse {
    public:
        bool found = false;
        /** The day count, -1 for none. The API caps it and answers "365+", which is 365 here. */
        int activeInDays = -1;
        std::string error;
        /** The day count as the API sent it, such as "180" or "365+"; empty for none. */
        std::string activeInDaysText;

        std::string toString();

        static ZBActivityDataResponse from_json(const json& j);

        bool operator==(const ZBActivityDataResponse& other) const;
};

#endif