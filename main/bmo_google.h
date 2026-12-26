#ifndef BMO_GOOGLE_H
#define BMO_GOOGLE_H

// Google Calendar and notes for BMO. The board does not talk to Google's APIs itself (that needs a
// sign-in flow); a small Google Apps Script in the user's own Google account does it
// (bmo_google_script.gs, deployed as a web app). The board posts JSON with a secret word to it.

#include <string>

#include <cJSON.h>
#include <esp_log.h>

#include "board.h"
#include "secrets.h"
#include "bmo_keys.h"

// Older secrets.h files do not have these: then Google is simply "not connected"
#ifndef GOOGLE_SCRIPT_URL
#define GOOGLE_SCRIPT_URL ""
#endif
#ifndef GOOGLE_SCRIPT_SECRET
#define GOOGLE_SCRIPT_SECRET ""
#endif

class BmoGoogle {
public:
    static bool Configured() {
        return BmoKeys::Get(BmoKeys::kGoogleUrl).rfind("https://script.google.com/", 0) == 0;
    }

    // Adds the secret to `request`, sends it and returns the script's JSON reply (the caller
    // deletes it), or nullptr. The request object stays owned by the caller.
    static cJSON* Call(cJSON* request) {
        cJSON_AddStringToObject(request, "secret", BmoKeys::Get(BmoKeys::kGoogleSecret).c_str());
        char* printed = cJSON_PrintUnformatted(request);
        std::string body = printed != nullptr ? printed : "";
        cJSON_free(printed);
        std::string reply;
        if (!Post(body, reply)) {
            return nullptr;
        }
        cJSON* root = cJSON_Parse(reply.c_str());
        if (root == nullptr) {
            ESP_LOGE(kTag, "The script did not answer with JSON: %.200s", reply.c_str());
        }
        return root;
    }

private:
    static constexpr const char* kTag = "BmoGoogle";

    // Google runs the script on the POST and then redirects to the result (302): fetch it with GET
    static bool Post(const std::string& body, std::string& reply) {
        auto network = Board::GetInstance().GetNetwork();
        std::string location;
        {
            auto http = network->CreateHttp(0);
            http->SetHeader("Content-Type", "application/json");
            http->SetTimeout(20000);
            http->SetContent(std::string(body));
            if (auto opened = http->Open("POST", BmoKeys::Get(BmoKeys::kGoogleUrl)); !opened) {
                ESP_LOGE(kTag, "Open failed: %s", opened.error().ToString().c_str());
                return false;
            }
            auto status = http->GetStatusCode();
            if (!status) {
                ESP_LOGE(kTag, "No answer from the script");
                return false;
            }
            if (*status == 200) {
                reply = http->ReadAll();
                http->Close();
                return true;
            }
            if (*status != 301 && *status != 302 && *status != 303 && *status != 307) {
                std::string text = http->ReadAll();
                ESP_LOGE(kTag, "Status %d: %.300s", (int)*status, text.c_str());
                return false;
            }
            location = http->GetResponseHeader("Location");
            http->Close();
        }
        if (location.empty()) {
            ESP_LOGE(kTag, "Redirect without a location");
            return false;
        }
        auto http = network->CreateHttp(0);
        http->SetTimeout(20000);
        if (auto opened = http->Open("GET", location); !opened) {
            ESP_LOGE(kTag, "Open (result) failed: %s", opened.error().ToString().c_str());
            return false;
        }
        auto status = http->GetStatusCode();
        if (!status || *status != 200) {
            ESP_LOGE(kTag, "Result status %d", status ? (int)*status : -1);
            return false;
        }
        reply = http->ReadAll();
        http->Close();
        return true;
    }
};

#endif  // BMO_GOOGLE_H
