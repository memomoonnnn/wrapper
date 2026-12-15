#pragma once
#include "cJSON.h"
#include <cctype>
#include <string>

// A 403 alone can also indicate insufficient permissions. Only accept an
// explicit rejection of the user token from the personal storefront endpoint.
inline bool rejected_user_token(const cJSON* field) {
    if (!cJSON_IsString(field)) return false;
    std::string text;
    for (unsigned char ch : std::string(field->valuestring)) {
        if (std::isalnum(ch)) text += static_cast<char>(std::tolower(ch));
    }
    for (const char* subject : {"musickitusertoken", "musicusertoken", "mediausertoken", "usertoken"}) {
        for (const char* reason : {"invalid", "expired", "revoked"}) {
            if (text == std::string(reason) + subject || text == std::string(subject) + reason ||
                text == std::string(subject) + "is" + reason || text == std::string(subject) + "has" + reason) {
                return true;
            }
        }
    }
    return false;
}

inline const char* storefront_auth_state(long status, const std::string& response) {
    if (status != 200 && status != 403) return "unknown";
    cJSON* root = cJSON_Parse(response.c_str());
    if (!root) return "unknown";
    const char* state = "unknown";
    const cJSON* errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (status == 200 && !errors && cJSON_IsArray(data)) {
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(data, 0), "id");
        if (cJSON_IsString(id) && id->valuestring[0]) state = "authenticated";
    } else if (status == 403 && !data && cJSON_IsArray(errors)) {
        const cJSON* error = nullptr;
        cJSON_ArrayForEach(error, errors) {
            if (rejected_user_token(cJSON_GetObjectItemCaseSensitive(error, "title")) ||
                rejected_user_token(cJSON_GetObjectItemCaseSensitive(error, "detail"))) {
                state = "login_required";
                break;
            }
        }
    }
    cJSON_Delete(root);
    return state;
}
