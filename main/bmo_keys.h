#ifndef BMO_KEYS_H
#define BMO_KEYS_H

// BMO: ключи, токены и имя владельца. Хранятся в памяти платы (NVS, раздел "bmo_keys"), а не в прошивке:
// их вводят на веб-странице (Система -> Ключи, bmo_setup_web.h), а «Сброс» стирает их вместе с остальным.
//
// Для старых сборок: если в памяти значения нет, берётся значение из secrets.h (если он его задаёт).
// Чистая прошивка для передачи другому человеку = secrets.h без ключей (пустые строки): тогда в самом
// файле прошивки секретов нет, и после «Сброса» устройство действительно пустое.

#include <cstring>
#include <mutex>
#include <string>

#include <esp_log.h>
#include <nvs.h>

#include "secrets.h"

// Если в secrets.h чего-то нет (или он пустой) — значение по умолчанию пустое
#ifndef WIT_TOKEN
#define WIT_TOKEN ""
#endif
#ifndef CLOUDFLARE_ACCOUNT_ID
#define CLOUDFLARE_ACCOUNT_ID ""
#endif
#ifndef CLOUDFLARE_API_TOKEN
#define CLOUDFLARE_API_TOKEN ""
#endif
#ifndef OPENROUTER_KEY
#define OPENROUTER_KEY ""
#endif
#ifndef TELEGRAM_BOT_TOKEN
#define TELEGRAM_BOT_TOKEN ""
#endif
#ifndef GOOGLE_SCRIPT_URL
#define GOOGLE_SCRIPT_URL ""
#endif
#ifndef GOOGLE_SCRIPT_SECRET
#define GOOGLE_SCRIPT_SECRET ""
#endif
#ifndef BMO_OWNER_NAME
#define BMO_OWNER_NAME ""
#endif

class BmoKeys {
public:
    enum Id { kWit = 0, kCfAccount, kCfToken, kOpenRouter, kTelegram, kGoogleUrl, kGoogleSecret, kOwner, kCount };

    struct Info {
        const char* nvs_key;  // имя в памяти платы
        const char* ru;       // подпись на странице настройки
        const char* en;
        bool secret;          // true — поле-пароль, на странице показываем только последние 4 символа
    };

    static const Info& InfoOf(int id) {
        static const Info kInfo[kCount] = {
            {"wit", "Wit.ai: токен (распознавание речи)", "Wit.ai token (speech recognition)", true},
            {"cfaccount", "Cloudflare: Account ID (ответы, основной «мозг»)", "Cloudflare Account ID (answers, the main \"brain\")", true},
            {"cftoken", "Cloudflare: токен Workers AI", "Cloudflare Workers AI token", true},
            {"openrouter", "OpenRouter: ключ (запасной «мозг»)", "OpenRouter key (the spare \"brain\")", true},
            {"telegram", "Telegram: токен бота (сообщения)", "Telegram bot token (messages)", true},
            {"gurl", "Google: адрес скрипта (календарь), начинается с https://script.google.com/", "Google script URL (calendar), starts with https://script.google.com/", false},
            {"gsecret", "Google: пароль скрипта", "Google script secret", true},
            {"owner", "Твоё имя (подпись в сообщениях)", "Your name (signature on messages)", false},
        };
        return kInfo[id];
    }

    // Текущее значение: из памяти платы, а если там пусто — из secrets.h
    static std::string Get(Id id) {
        std::lock_guard<std::mutex> lock(Mu());
        Slot& s = Slots()[id];
        if (!s.loaded) {
            s.stored = ReadNvs(id);
            s.loaded = true;
        }
        return s.stored.empty() ? std::string(Default(id)) : s.stored;
    }

    // Записать (пустая строка — стереть из памяти платы)
    static bool Set(Id id, const std::string& value) {
        std::lock_guard<std::mutex> lock(Mu());
        nvs_handle_t h;
        if (nvs_open("bmo_keys", NVS_READWRITE, &h) != ESP_OK) {
            return false;
        }
        esp_err_t err = value.empty() ? nvs_erase_key(h, InfoOf(id).nvs_key) : nvs_set_str(h, InfoOf(id).nvs_key, value.c_str());
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
        Slots()[id].loaded = false;
        return err == ESP_OK;
    }

    static bool IsSet(Id id) { return !Get(id).empty(); }

    // Для показа на странице: пусто / «…abcd» для секретов / само значение
    static std::string Shown(Id id) {
        std::string v = Get(id);
        if (v.empty() || !InfoOf(id).secret) {
            return v;
        }
        return v.size() <= 4 ? std::string("…") : "…" + v.substr(v.size() - 4);
    }

    // Стереть все ключи из памяти платы
    static void EraseAll() {
        std::lock_guard<std::mutex> lock(Mu());
        nvs_handle_t h;
        if (nvs_open("bmo_keys", NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
        }
        for (int i = 0; i < kCount; i++) {
            Slots()[i].loaded = false;
        }
    }

private:
    struct Slot {
        bool loaded = false;
        std::string stored;
    };
    static Slot* Slots() {
        static Slot slots[kCount];
        return slots;
    }
    static std::mutex& Mu() {
        static std::mutex m;
        return m;
    }

    static const char* Default(Id id) {
        switch (id) {
            case kWit: return WIT_TOKEN;
            case kCfAccount: return CLOUDFLARE_ACCOUNT_ID;
            case kCfToken: return CLOUDFLARE_API_TOKEN;
            case kOpenRouter: return OPENROUTER_KEY;
            case kTelegram: return TELEGRAM_BOT_TOKEN;
            case kGoogleUrl: return GOOGLE_SCRIPT_URL;
            case kGoogleSecret: return GOOGLE_SCRIPT_SECRET;
            default: return BMO_OWNER_NAME;
        }
    }

    static std::string ReadNvs(Id id) {
        nvs_handle_t h;
        if (nvs_open("bmo_keys", NVS_READONLY, &h) != ESP_OK) {
            return "";
        }
        std::string out;
        size_t len = 0;
        if (nvs_get_str(h, InfoOf(id).nvs_key, nullptr, &len) == ESP_OK && len > 1) {
            std::string buf(len, '\0');
            if (nvs_get_str(h, InfoOf(id).nvs_key, &buf[0], &len) == ESP_OK) {
                buf.resize(strlen(buf.c_str()));
                out = buf;
            }
        }
        nvs_close(h);
        return out;
    }
};

#endif  // BMO_KEYS_H
