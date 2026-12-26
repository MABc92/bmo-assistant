#ifndef BMO_TELEGRAM_H
#define BMO_TELEGRAM_H

// Messages to other people through your own Telegram bot (made with @BotFather).
// A bot may write only to people who have opened it and pressed Start. BMO finds them herself:
// getUpdates tells who wrote to the bot (name and chat number). The people are kept in the flash
// memory of the board together with the nicknames given by voice ("запомни, Анна — это мама").
// Telegram keeps what people wrote to the bot for 24 hours only, which is why the list is kept here.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <cJSON.h>
#include <esp_log.h>
#include <nvs.h>

#include "board.h"
#include "bmo_local.h"
#include "secrets.h"
#include "bmo_keys.h"

// Older secrets.h files do not have this: then Telegram is simply "not connected"
#ifndef TELEGRAM_BOT_TOKEN
#define TELEGRAM_BOT_TOKEN ""
#endif

// Who a message is from, as the receiver sees it ("Алина: я скоро буду"); empty: no name
#ifndef BMO_OWNER_NAME
#define BMO_OWNER_NAME ""
#endif
// 0: send at once; 1: show the message and ask "Отправить?"; 2: also read it aloud (slow)
#ifndef BMO_MESSAGE_CONFIRM
#define BMO_MESSAGE_CONFIRM 1
#endif

class BmoTelegram {
public:
    struct Contact {
        std::string chat_id;                // e.g. "123456789"
        std::string name;                   // the name in the person's Telegram profile
        std::vector<std::string> aliases;   // nicknames given by voice, lower case
    };

    // A real token looks like 123456789:AAH...; the placeholder does not
    static bool Configured() {
        std::string token = BmoKeys::Get(BmoKeys::kTelegram);
        size_t colon = token.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= token.size()) {
            return false;
        }
        for (char c : token) {
            bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == ':' ||
                      c == '_' || c == '-';
            if (!ok) {
                return false;
            }
        }
        return true;
    }

    static const std::vector<Contact>& Contacts() { return State().contacts; }

    // What BMO listens for: every name and every nickname, in lower case ("саша", "крутой чувак").
    // bmo_local::Classify returns an index into this list; Owner() says whose it is.
    static const std::vector<std::string>& Keys() { return State().keys; }

    static int Owner(int key) {
        auto& s = State();
        return key >= 0 && key < (int)s.owners.size() ? s.owners[key] : -1;
    }

    // How BMO calls a person: the first nickname, or the name from the profile
    static std::string SpokenName(int contact) {
        auto& list = State().contacts;
        if (contact < 0 || contact >= (int)list.size()) {
            return "";
        }
        return list[contact].aliases.empty() ? list[contact].name : list[contact].aliases[0];
    }

    // "мама, Саша, Geo"
    static std::string ListText() {
        std::string out;
        for (int i = 0; i < (int)State().contacts.size(); i++) {
            out += (out.empty() ? "" : ", ") + SpokenName(i);
        }
        return out;
    }

    // The list for the screen, one person per line: "1. мама - Анна", "2. Alex". At most `max_lines`
    // lines (the face is under it), the rest is counted.
    static std::string ScreenList(size_t max_lines) {
        auto& list = State().contacts;
        std::string out;
        for (size_t i = 0; i < list.size() && i < max_lines; i++) {
            out += (i > 0 ? "\n" : "") + std::to_string(i + 1) + ". " +
                   (list[i].aliases.empty() ? list[i].name : list[i].aliases[0] + " - " + list[i].name);
        }
        if (list.size() > max_lines) {
            out += "\n… и ещё " + std::to_string(list.size() - max_lines);
        }
        return out;
    }

    // Gives a person one more nickname (at most 4 of them); true if it was saved
    static bool AddAlias(int contact, const std::string& alias) {
        auto& s = State();
        if (contact < 0 || contact >= (int)s.contacts.size() || alias.empty()) {
            return false;
        }
        auto& aliases = s.contacts[contact].aliases;
        // the newest nickname goes first: it is the one BMO uses when she speaks
        for (size_t i = 0; i < aliases.size(); i++) {
            if (aliases[i] == alias) {
                aliases.erase(aliases.begin() + i);
                break;
            }
        }
        aliases.insert(aliases.begin(), alias);
        if (aliases.size() > 4) {
            aliases.pop_back();
        }
        Rebuild();
        return Save();
    }

    // Удаляет контакта из списка (меню). true, если список изменился и сохранился
    static bool DeleteContact(int contact) {
        auto& s = State();
        if (contact < 0 || contact >= (int)s.contacts.size()) {
            return false;
        }
        ESP_LOGI(kTag, "Contact removed: %s", s.contacts[contact].name.c_str());
        s.contacts.erase(s.contacts.begin() + contact);
        Rebuild();
        return Save();
    }

    // Режим подтверждения отправки: 0 — сразу, 1 — спросить «Отправить?», 2 — ещё и прочитать вслух.
    // По умолчанию — BMO_MESSAGE_CONFIRM из secrets.h; меню может переключать и запоминает выбор
    // во флеш-памяти (NVS "bmo"/"confirm"), чтобы пережить перезагрузку.
    static int ConfirmMode() {
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READONLY, &handle) == ESP_OK) {
            int8_t value = -1;
            esp_err_t err = nvs_get_i8(handle, "confirm", &value);
            nvs_close(handle);
            if (err == ESP_OK && value >= 0 && value <= 2) {
                return value;
            }
        }
        return BMO_MESSAGE_CONFIRM;
    }

    static void SetConfirmMode(int mode) {
        if (mode < 0 || mode > 2) {
            return;
        }
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READWRITE, &handle) == ESP_OK) {
            nvs_set_i8(handle, "confirm", (int8_t)mode);
            nvs_commit(handle);
            nvs_close(handle);
        }
    }

    // Asks Telegram who has written to the bot since the last time and adds the new people.
    // Returns how many people are new, or -1 if Telegram could not be reached.
    static int Sync() {
        auto& s = State();
        std::string body;
        // only private chats with messages are of interest; at most 50 at once
        if (!Get("getUpdates?timeout=0&limit=50&allowed_updates=%5B%22message%22%5D", body)) {
            return -1;
        }
        cJSON* root = cJSON_Parse(body.c_str());
        if (root == nullptr) {
            ESP_LOGE(kTag, "Telegram did not answer with JSON: %.200s", body.c_str());
            return -1;
        }
        int added = 0;
        double last_update = -1;
        cJSON* result = cJSON_GetObjectItem(root, "result");
        int n = result != nullptr ? cJSON_GetArraySize(result) : 0;
        for (int i = 0; i < n; i++) {
            cJSON* update = cJSON_GetArrayItem(result, i);
            cJSON* id = cJSON_GetObjectItem(update, "update_id");
            if (cJSON_IsNumber(id) && id->valuedouble > last_update) {
                last_update = id->valuedouble;
            }
            cJSON* chat = cJSON_GetObjectItem(cJSON_GetObjectItem(update, "message"), "chat");
            cJSON* type = cJSON_GetObjectItem(chat, "type");
            cJSON* chat_id = cJSON_GetObjectItem(chat, "id");
            if (chat == nullptr || !cJSON_IsString(type) || strcmp(type->valuestring, "private") != 0 ||
                !cJSON_IsNumber(chat_id)) {
                continue;
            }
            char number[32];
            snprintf(number, sizeof(number), "%lld", (long long)chat_id->valuedouble);
            cJSON* first = cJSON_GetObjectItem(chat, "first_name");
            cJSON* user = cJSON_GetObjectItem(chat, "username");
            std::string name = cJSON_IsString(first) ? first->valuestring : "";
            if (name.empty() && cJSON_IsString(user)) {
                name = user->valuestring;
            }
            name = Clean(name);
            if (name.empty()) {
                name = "Друг";
            }
            Contact* known = nullptr;
            for (auto& c : s.contacts) {
                if (c.chat_id == number) {
                    known = &c;
                }
            }
            if (known != nullptr) {
                known->name = name;  // the profile name may have changed
            } else if (s.contacts.size() < kMaxContacts) {
                s.contacts.push_back({number, name, {}});
                added++;
                ESP_LOGI(kTag, "New contact: %s (chat %s)", name.c_str(), number);
            }
        }
        cJSON_Delete(root);
        if (n > 0) {
            Rebuild();
            Save();
            // The people are saved: tell Telegram it can forget these messages
            char path[96];
            snprintf(path, sizeof(path), "getUpdates?timeout=0&limit=1&offset=%lld", (long long)last_update + 1);
            std::string ignored;
            Get(path, ignored);
        }
        return added;
    }

    static bool Send(const std::string& chat_id, const std::string& text) {
        cJSON* req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "chat_id", chat_id.c_str());
        cJSON_AddStringToObject(req, "text", text.c_str());
        char* printed = cJSON_PrintUnformatted(req);
        std::string body = printed != nullptr ? printed : "";
        cJSON_free(printed);
        cJSON_Delete(req);

        auto http = Board::GetInstance().GetNetwork()->CreateHttp(0);
        http->SetHeader("Content-Type", "application/json");
        http->SetTimeout(15000);
        http->SetContent(std::move(body));
        // the token is part of the address: never log the address
        if (auto opened = http->Open("POST", Url("sendMessage")); !opened) {
            ESP_LOGE(kTag, "No connection to Telegram: %s", opened.error().ToString().c_str());
            return false;
        }
        auto status = http->GetStatusCode();
        if (!status) {
            ESP_LOGE(kTag, "No answer from Telegram");
            return false;
        }
        std::string reply = http->ReadAll();
        http->Close();
        if (*status != 200) {
            // e.g. 403 "bot was blocked by the user", 400 "chat not found" (that person never pressed Start)
            ESP_LOGE(kTag, "Telegram status %d: %.300s", (int)*status, reply.c_str());
            return false;
        }
        ESP_LOGI(kTag, "Sent to chat %s", chat_id.c_str());
        return true;
    }

private:
    static constexpr const char* kTag = "BmoTelegram";
    static constexpr size_t kMaxContacts = 40;
    static constexpr size_t kMaxSaved = 3800;  // a text in the flash memory (NVS) may be 4000 bytes long

    struct StateData {
        bool loaded = false;
        std::vector<Contact> contacts;
        std::vector<std::string> keys;
        std::vector<int> owners;
    };

    static StateData& State() {
        static StateData state;
        if (!state.loaded) {
            state.loaded = true;
            Load(state);
            Rebuild();
        }
        return state;
    }

    static std::string Url(const std::string& method) {
        return std::string("https://api.telegram.org/bot") + BmoKeys::Get(BmoKeys::kTelegram) + "/" + method;
    }

    static bool Get(const std::string& method, std::string& body) {
        auto http = Board::GetInstance().GetNetwork()->CreateHttp(0);
        http->SetTimeout(15000);
        if (auto opened = http->Open("GET", Url(method)); !opened) {
            ESP_LOGE(kTag, "No connection to Telegram: %s", opened.error().ToString().c_str());
            return false;
        }
        auto status = http->GetStatusCode();
        if (!status) {
            ESP_LOGE(kTag, "No answer from Telegram");
            return false;
        }
        body = http->ReadAll();
        http->Close();
        if (*status != 200) {
            ESP_LOGE(kTag, "Telegram status %d: %.300s", (int)*status, body.c_str());
            return false;
        }
        return true;
    }

    // A name or nickname goes into one line of the stored text: no separators in it
    static std::string Clean(const std::string& in) {
        std::string out;
        for (char c : in) {
            out.push_back(c == '\t' || c == '\n' || c == '\r' || c == '|' ? ' ' : c);
        }
        size_t b = out.find_first_not_of(' ');
        size_t e = out.find_last_not_of(' ');
        return b == std::string::npos ? "" : out.substr(b, e - b + 1);
    }

    // Latin letters to Cyrillic, by sound: "Sasha" -> "саша". For a name written in Latin in the
    // profile, so that "напиши Саше" finds it.
    static std::string Translit(const std::string& in) {
        struct Pair { const char* latin; const char* cyr; };
        static const Pair pairs[] = {
            {"sch", "щ"}, {"sh", "ш"}, {"ch", "ч"}, {"zh", "ж"}, {"kh", "х"}, {"ts", "ц"}, {"yu", "ю"},
            {"ya", "я"}, {"yo", "е"}, {"ph", "ф"}, {"th", "т"}, {"ee", "и"}, {"oo", "у"}, {"a", "а"},
            {"b", "б"}, {"c", "к"}, {"d", "д"}, {"e", "е"}, {"f", "ф"}, {"g", "г"}, {"h", "х"}, {"i", "и"},
            {"j", "ж"}, {"k", "к"}, {"l", "л"}, {"m", "м"}, {"n", "н"}, {"o", "о"}, {"p", "п"}, {"q", "к"},
            {"r", "р"}, {"s", "с"}, {"t", "т"}, {"u", "у"}, {"v", "в"}, {"w", "в"}, {"x", "кс"}, {"y", "й"},
            {"z", "з"}};
        std::string out;
        for (size_t i = 0; i < in.size();) {
            bool matched = false;
            for (auto& p : pairs) {
                size_t len = strlen(p.latin);
                if (in.compare(i, len, p.latin) == 0) {
                    out += p.cyr;
                    i += len;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                out.push_back(in[i++]);
            }
        }
        return out;
    }

    // Names and nicknames to match against what was heard
    static void Rebuild() {
        auto& s = State();
        s.keys.clear();
        s.owners.clear();
        auto add = [&s](const std::string& key, int owner) {
            if (key.empty()) {
                return;
            }
            for (auto& k : s.keys) {
                if (k == key) {
                    return;
                }
            }
            s.keys.push_back(key);
            s.owners.push_back(owner);
        };
        for (int i = 0; i < (int)s.contacts.size(); i++) {
            // nicknames first: if two people share a name, the nickname decides
            for (auto& alias : s.contacts[i].aliases) {
                auto words = bmo_local::Split(bmo_local::Normalize(alias));
                std::string key;
                for (auto& w : words) {
                    key += (key.empty() ? "" : " ") + w;
                }
                add(key, i);
            }
        }
        for (int i = 0; i < (int)s.contacts.size(); i++) {
            auto words = bmo_local::Split(bmo_local::Normalize(s.contacts[i].name));
            if (words.empty()) {
                continue;
            }
            add(words[0], i);
            if ((unsigned char)words[0][0] < 0x80) {
                add(Translit(words[0]), i);  // written in Latin: also as it sounds in Russian
            }
        }
    }

    // One person per line: chat_id TAB name TAB nickname|nickname
    static bool Save() {
        std::string text;
        for (auto& c : State().contacts) {
            text += c.chat_id + "\t" + c.name + "\t";
            for (size_t i = 0; i < c.aliases.size(); i++) {
                text += (i > 0 ? "|" : "") + c.aliases[i];
            }
            text += "\n";
        }
        if (text.size() > kMaxSaved) {
            ESP_LOGE(kTag, "Too many contacts for the flash memory, not saved");
            return false;
        }
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READWRITE, &handle) != ESP_OK) {
            ESP_LOGE(kTag, "Cannot open the flash memory");
            return false;
        }
        bool ok = nvs_set_str(handle, "contacts", text.c_str()) == ESP_OK && nvs_commit(handle) == ESP_OK;
        nvs_close(handle);
        if (!ok) {
            ESP_LOGE(kTag, "Cannot save the contacts");
        }
        return ok;
    }

    static void Load(StateData& s) {
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READONLY, &handle) != ESP_OK) {
            return;
        }
        size_t length = 0;
        std::string text;
        if (nvs_get_str(handle, "contacts", nullptr, &length) == ESP_OK && length > 1) {
            text.assign(length, '\0');
            if (nvs_get_str(handle, "contacts", &text[0], &length) != ESP_OK) {
                text.clear();
            }
        }
        nvs_close(handle);
        text.resize(strlen(text.c_str()));
        size_t pos = 0;
        while (pos < text.size()) {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) {
                end = text.size();
            }
            std::string line = text.substr(pos, end - pos);
            pos = end + 1;
            size_t t1 = line.find('\t');
            size_t t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
            if (t2 == std::string::npos) {
                continue;
            }
            Contact c;
            c.chat_id = line.substr(0, t1);
            c.name = line.substr(t1 + 1, t2 - t1 - 1);
            std::string aliases = line.substr(t2 + 1);
            size_t a = 0;
            while (a < aliases.size()) {
                size_t bar = aliases.find('|', a);
                if (bar == std::string::npos) {
                    bar = aliases.size();
                }
                if (bar > a) {
                    c.aliases.push_back(aliases.substr(a, bar - a));
                }
                a = bar + 1;
            }
            s.contacts.push_back(c);
        }
        ESP_LOGI(kTag, "%d contacts in memory", (int)s.contacts.size());
    }
};

#endif  // BMO_TELEGRAM_H
