#ifndef BMO_SETUP_WEB_H
#define BMO_SETUP_WEB_H

// BMO: страница настройки ключей. Пока открыт пункт меню «Система -> Ключи», плата поднимает на порту 80
// маленький веб-сервер в домашней Wi-Fi сети. На телефоне или ПК (в той же сети) открывают адрес с экрана
// BMO, вводят PIN с экрана и вставляют ключи. Ключи уходят в память платы (bmo_keys.h).
//
// Защита: страница доступна только в местной сети и только пока открыт пункт меню; без PIN с экрана ничего
// не сохраняется; после 5 неверных PIN сервер блокируется до закрытия пункта. Ключи по сети передаются без
// шифрования (обычный http внутри домашней сети) — не открывать страницу в общественной Wi-Fi.
// Значения ключей нигде не пишутся в журнал и на страницу не выводятся (только последние 4 символа).

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_random.h>

#include "bmo_keys.h"

class BmoSetupWeb {
public:
    ~BmoSetupWeb() { Stop(); }

    bool Start() {
        if (srv_ != nullptr) {
            return true;
        }
        char buf[8];
        snprintf(buf, sizeof(buf), "%04u", (unsigned)(esp_random() % 10000u));
        pin_ = buf;
        fails_ = 0;
        saved_ = 0;
        httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
        cfg.server_port = 80;
        cfg.stack_size = 8192;
        cfg.max_uri_handlers = 4;
        cfg.lru_purge_enable = true;
        if (httpd_start(&srv_, &cfg) != ESP_OK) {
            srv_ = nullptr;
            return false;
        }
        httpd_uri_t get = {};
        get.uri = "/";
        get.method = HTTP_GET;
        get.handler = &BmoSetupWeb::HandleGet;
        get.user_ctx = this;
        httpd_register_uri_handler(srv_, &get);
        httpd_uri_t post = {};
        post.uri = "/save";
        post.method = HTTP_POST;
        post.handler = &BmoSetupWeb::HandlePost;
        post.user_ctx = this;
        httpd_register_uri_handler(srv_, &post);
        return true;
    }

    void Stop() {
        if (srv_ != nullptr) {
            httpd_stop(srv_);
            srv_ = nullptr;
        }
    }

    const std::string& Pin() const { return pin_; }
    int SavedCount() const { return saved_.load(); }      // сколько раз сохраняли (для обновления экрана)
    bool Locked() const { return fails_.load() >= kMaxFails; }

private:
    static constexpr int kMaxFails = 5;
    static constexpr size_t kMaxBody = 8192;
    httpd_handle_t srv_ = nullptr;
    std::string pin_;
    std::atomic<int> saved_{0};
    std::atomic<int> fails_{0};

    static std::string Esc(const std::string& s) {
        std::string o;
        for (char c : s) {
            switch (c) {
                case '&': o += "&amp;"; break;
                case '<': o += "&lt;"; break;
                case '>': o += "&gt;"; break;
                case '"': o += "&quot;"; break;
                default: o += c;
            }
        }
        return o;
    }

    static int Hex(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    static std::string UrlDecode(const std::string& s) {
        std::string o;
        for (size_t i = 0; i < s.size(); i++) {
            if (s[i] == '+') {
                o += ' ';
            } else if (s[i] == '%' && i + 2 < s.size() + 0 && Hex(s[i + 1]) >= 0 && Hex(s[i + 2]) >= 0) {
                o += (char)(Hex(s[i + 1]) * 16 + Hex(s[i + 2]));
                i += 2;
            } else {
                o += s[i];
            }
        }
        return o;
    }

    // Значение поля name из тела формы (x-www-form-urlencoded)
    static bool FormGet(const std::string& body, const std::string& name, std::string* out) {
        size_t pos = 0;
        while (pos <= body.size()) {
            size_t amp = body.find('&', pos);
            std::string pair = body.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
            size_t eq = pair.find('=');
            if (eq != std::string::npos && UrlDecode(pair.substr(0, eq)) == name) {
                *out = UrlDecode(pair.substr(eq + 1));
                return true;
            }
            if (amp == std::string::npos) {
                break;
            }
            pos = amp + 1;
        }
        return false;
    }

    static std::string Trim(const std::string& s) {
        size_t a = 0, b = s.size();
        while (a < b && (unsigned char)s[a] <= ' ') a++;
        while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
        return s.substr(a, b - a);
    }

    // Account ID — ровно 32 знака 0-9a-f. На сайте рядом с ним стоит подпись «ID», и её легко
    // скопировать вместе с номером: берём из вставленного только сам номер.
    static std::string AccountId(const std::string& s) {
        size_t run = 0;
        for (size_t i = 0; i < s.size(); i++) {
            run = Hex(s[i]) >= 0 ? run + 1 : 0;
            if (run == 32) {
                return s.substr(i - 31, 32);
            }
        }
        return s;
    }

    static std::string Page(const std::string& note, bool locked) {
        std::string h =
            "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<title>BMO</title><style>body{font-family:system-ui,sans-serif;background:#10161d;color:#dfe8f1;max-width:640px;margin:0 auto;padding:16px}"
            "h1{font-size:22px}label{display:block;margin-top:14px;font-size:14px;color:#9fb3c8}"
            "input{width:100%;box-sizing:border-box;padding:10px;margin-top:4px;border-radius:6px;border:1px solid #38485a;background:#17212b;color:#fff;font-size:16px}"
            "button{margin-top:20px;padding:12px 20px;border:0;border-radius:6px;background:#3f86c4;color:#fff;font-size:16px}"
            ".n{background:#1d3a2a;padding:10px;border-radius:6px;margin:12px 0}.w{background:#4a2020}small{color:#7f93a7}</style></head><body>"
            "<h1>BMO: ключи / keys</h1>";
        if (!note.empty()) {
            h += std::string("<div class=\"n") + (locked ? " w" : "") + "\">" + Esc(note) + "</div>";
        }
        if (locked) {
            return h + "</body></html>";
        }
        h += "<form method=\"post\" action=\"/save\" autocomplete=\"off\">"
             "<label>PIN (на экране BMO / shown on the BMO screen)<input name=\"pin\" inputmode=\"numeric\" autocomplete=\"off\" required></label>";
        for (int i = 0; i < BmoKeys::kCount; i++) {
            const auto& info = BmoKeys::InfoOf(i);
            std::string cur = BmoKeys::Shown((BmoKeys::Id)i);
            h += "<label>" + Esc(info.ru) + "<br><span style=\"color:#7f93a7\">" + Esc(info.en) + "</span>";
            h += std::string("<input name=\"k") + std::to_string(i) + "\" type=\"" + (info.secret ? "password" : "text") +
                 "\" autocomplete=\"off\" placeholder=\"" + (cur.empty() ? "не задано / not set" : "сохранено / saved: " + Esc(cur)) +
                 "\"></label>";
        }
        h += "<p><small>Пусто — оставить как есть. Один дефис «-» — удалить значение.<br>"
             "Empty = keep as is. A single hyphen \"-\" = delete the value.</small></p>"
             "<button type=\"submit\">Сохранить / Save</button></form></body></html>";
        return h;
    }

    static esp_err_t SendPage(httpd_req_t* req, const std::string& html) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_send(req, html.c_str(), (ssize_t)html.size());
    }

    static esp_err_t HandleGet(httpd_req_t* req) {
        auto* self = static_cast<BmoSetupWeb*>(req->user_ctx);
        if (self->Locked()) {
            return SendPage(req, Page("Слишком много неверных PIN. Закрой и снова открой пункт «Ключи» на BMO.\nToo many wrong PINs. Re-open the Keys item on BMO.", true));
        }
        return SendPage(req, Page("", false));
    }

    static esp_err_t HandlePost(httpd_req_t* req) {
        auto* self = static_cast<BmoSetupWeb*>(req->user_ctx);
        if (self->Locked()) {
            return SendPage(req, Page("Заблокировано / Locked.", true));
        }
        size_t len = req->content_len;
        if (len == 0 || len > kMaxBody) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad size");
            return ESP_OK;
        }
        std::string body(len, '\0');
        size_t got = 0;
        int idle = 0;
        while (got < len) {
            int r = httpd_req_recv(req, &body[got], len - got);
            if (r == HTTPD_SOCK_ERR_TIMEOUT && ++idle < 5) {
                continue;
            }
            if (r <= 0) {
                return ESP_FAIL;
            }
            got += (size_t)r;
        }
        std::string pin;
        if (!FormGet(body, "pin", &pin) || Trim(pin) != self->pin_) {
            self->fails_++;
            return SendPage(req, Page("Неверный PIN. / Wrong PIN.", self->Locked()));
        }
        int changed = 0;
        bool failed = false;
        for (int i = 0; i < BmoKeys::kCount; i++) {
            std::string v;
            if (!FormGet(body, "k" + std::to_string(i), &v)) {
                continue;
            }
            v = Trim(v);
            if (v.empty()) {
                continue;
            }
            if (v == "-") {
                v.clear();
            } else if (i == BmoKeys::kCfAccount) {
                v = AccountId(v);
            }
            if (BmoKeys::Set((BmoKeys::Id)i, v)) {
                changed++;
            } else {
                failed = true;
            }
        }
        if (changed > 0) {
            self->saved_++;
        }
        std::string note = failed ? "Не всё сохранилось. / Some values were not saved."
                                  : (changed > 0 ? "Сохранено: " + std::to_string(changed) + ". / Saved: " + std::to_string(changed) + "."
                                                 : "Ничего не изменено. / Nothing changed.");
        return SendPage(req, Page(note, false));
    }
};

#endif  // BMO_SETUP_WEB_H
