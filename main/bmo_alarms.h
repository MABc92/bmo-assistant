#ifndef BMO_ALARMS_H
#define BMO_ALARMS_H

// Будильники BMO: до 8 штук, хранятся во флеш-памяти (NVS "bmo"/"alarms", текстом).
// Разовый будильник: конкретная местная дата (дни от эпохи на полдень — так не ломается
// о часовые пояса). Повторяющийся: маска дней недели (бит 0 = понедельник ... бит 6 = воскресенье).
// Здесь же — настройка ночных часов (яркость ночью, NVS "bmo"/"nightpct").
//
// Проверка срабатывания — BmoAlarms::Due(alarm, now); звонит и играет музыку bmo_assistant.h.

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <esp_log.h>
#include <nvs.h>

#include "bmo_anim_config.h"

struct BmoAlarm {
    bool on = true;
    int hour = 7;
    int min = 0;
    int weekdays = 0;   // бит 0..6 = пн..вс; != 0 — повторяющийся
    long once_days = 0; // разовый: сутки от 1.1.1970 (по местному полдню); повторяющемуся не нужно
};

class BmoAlarms {
public:
    static constexpr size_t kMaxAlarms = 8;

    static std::vector<BmoAlarm>& List() {
        static std::vector<BmoAlarm> alarms;
        static bool loaded = false;
        if (!loaded) {
            loaded = true;
            Load(alarms);
        }
        return alarms;
    }

    static bool Add(const BmoAlarm& alarm) {
        auto& alarms = List();
        if (alarms.size() >= kMaxAlarms) {
            return false;
        }
        alarms.push_back(alarm);
        return Save();
    }

    static bool Remove(int index) {
        auto& alarms = List();
        if (index < 0 || index >= (int)alarms.size()) {
            return false;
        }
        alarms.erase(alarms.begin() + index);
        return Save();
    }

    static bool SetOn(int index, bool on) {
        auto& alarms = List();
        if (index < 0 || index >= (int)alarms.size()) {
            return false;
        }
        alarms[index].on = on;
        return Save();
    }

    static bool Update(int index, const BmoAlarm& alarm) {
        auto& alarms = List();
        if (index < 0 || index >= (int)alarms.size()) {
            return false;
        }
        alarms[index] = alarm;
        return Save();
    }

    // Местный полдень этих суток, в днях от эпохи — устойчиво к смещению часового пояса
    static long LocalDays(const struct tm& lt) {
        struct tm noon = lt;
        noon.tm_hour = 12;
        noon.tm_min = 0;
        noon.tm_sec = 0;
        noon.tm_isdst = -1;
        return (long)(mktime(&noon) / 86400);
    }

    // Будильник должен звонить в эту минуту? (вызывается дважды в секунду; повтор
    // в той же минуте отсекает вызывающий)
    static bool Due(const BmoAlarm& a, time_t now) {
        if (!a.on) {
            return false;
        }
        struct tm lt;
        localtime_r(&now, &lt);
        if (lt.tm_hour != a.hour || lt.tm_min != a.min) {
            return false;
        }
        if (a.weekdays != 0) {
            int wd = (lt.tm_wday + 6) % 7;  // пн = 0
            return (a.weekdays >> wd) & 1;
        }
        return LocalDays(lt) == a.once_days;
    }

    // "07:00 · пн ср пт" / "07:00 · разовый"; выключенный — с "выкл "
    static std::string Describe(const BmoAlarm& a) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%02d:%02d · ", a.hour % 100, a.min % 100);
        std::string out = a.on ? "" : "выкл ";
        out += buf;
        if (a.weekdays == 0) {
            out += "разовый";
        } else {
            static const char* const names[7] = {"пн", "вт", "ср", "чт", "пт", "сб", "вс"};
            bool first = true;
            for (int d = 0; d < 7; d++) {
                if ((a.weekdays >> d) & 1) {
                    out += first ? "" : " ";
                    out += names[d];
                    first = false;
                }
            }
        }
        return out;
    }

    // "по понедельникам, пятницам" — для голосового ответа
    static std::string DescribeVoice(int weekdays) {
        static const char* const names[7] = {"понедельникам", "вторникам", "средам", "четвергам",
                                             "пятницам",     "субботам",  "воскресеньям"};
        std::string out = "по ";
        bool first = true;
        for (int d = 0; d < 7; d++) {
            if ((weekdays >> d) & 1) {
                out += first ? "" : ", ";
                out += names[d];
                first = false;
            }
        }
        return out;
    }

    // Ночные часы: яркость с 00 до 7 (%, NVS "bmo"/"nightpct"; по умолчанию BMO_NIGHT_CLOCK_PCT)
    static int NightClockPct() {
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READONLY, &handle) == ESP_OK) {
            int8_t value = -1;
            esp_err_t err = nvs_get_i8(handle, "nightpct", &value);
            nvs_close(handle);
            if (err == ESP_OK && value >= 5 && value <= 100) {
                return value;
            }
        }
        return BMO_NIGHT_CLOCK_PCT;
    }

    static void SetNightClockPct(int pct) {
        if (pct < 5) {
            pct = 5;
        }
        if (pct > 100) {
            pct = 100;
        }
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READWRITE, &handle) == ESP_OK) {
            nvs_set_i8(handle, "nightpct", (int8_t)pct);
            nvs_commit(handle);
            nvs_close(handle);
        }
    }

private:
    static constexpr const char* kTag = "BmoAlarms";

    static bool Save() {
        std::string text;
        for (auto& a : List()) {
            char line[64];
            snprintf(line, sizeof(line), "%d %02d:%02d %02x %ld\n", a.on ? 1 : 0, a.hour % 100,
                     a.min % 100, a.weekdays & 0x7F, a.once_days);
            text += line;
        }
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READWRITE, &handle) != ESP_OK) {
            return false;
        }
        bool ok = nvs_set_str(handle, "alarms", text.c_str()) == ESP_OK && nvs_commit(handle) == ESP_OK;
        nvs_close(handle);
        return ok;
    }

    static void Load(std::vector<BmoAlarm>& alarms) {
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READONLY, &handle) != ESP_OK) {
            return;
        }
        size_t length = 0;
        std::string text;
        if (nvs_get_str(handle, "alarms", nullptr, &length) == ESP_OK && length > 1) {
            text.assign(length, '\0');
            if (nvs_get_str(handle, "alarms", &text[0], &length) != ESP_OK) {
                text.clear();
            }
        }
        nvs_close(handle);
        text.resize(strlen(text.c_str()));
        size_t pos = 0;
        while (pos < text.size() && alarms.size() < kMaxAlarms) {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) {
                end = text.size();
            }
            std::string line = text.substr(pos, end - pos);
            pos = end + 1;
            int on = 0, hour = 0, min = 0, wd = 0;
            long once = 0;
            if (sscanf(line.c_str(), "%d %d:%d %x %ld", &on, &hour, &min, &wd, &once) == 5) {
                BmoAlarm a;
                a.on = on != 0;
                a.hour = hour % 24;
                a.min = min % 60;
                a.weekdays = wd & 0x7F;
                a.once_days = once;
                alarms.push_back(a);
            }
        }
        ESP_LOGI(kTag, "%d alarms in memory", (int)alarms.size());
    }
};

#endif  // BMO_ALARMS_H
