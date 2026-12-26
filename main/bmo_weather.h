#ifndef BMO_WEATHER_H
#define BMO_WEATHER_H

// Weather for BMO: no key, no account. The place comes from the internet address (ipwho.is),
// the forecast from Open-Meteo. Both are free services; the place may be a little off.

#include <cmath>
#include <cstdio>
#include <string>

#include <cJSON.h>
#include <esp_log.h>

#include "board.h"

class BmoWeather {
public:
    // Finds out where we are, so that the first weather question is not slow. Call it when idle.
    static void Warm() { Locate(); }

    // day: 0 today, 1 tomorrow, 2 the day after tomorrow. Always fills `answer` (also on failure).
    static void Answer(int day, std::string& answer) {
        if (!Locate()) {
            answer = "Не получилось узнать, где я нахожусь, поэтому погоду сказать не могу.";
            return;
        }
        std::string url =
            "https://api.open-meteo.com/v1/forecast?latitude=" + Number(Place().lat) +
            "&longitude=" + Number(Place().lon) +
            "&current=temperature_2m,weather_code"
            "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
            "&timezone=auto&forecast_days=3";
        std::string body;
        if (!Get(url, body)) {
            answer = "Не получилось узнать погоду, сервис не отвечает.";
            return;
        }
        cJSON* root = cJSON_Parse(body.c_str());
        if (root == nullptr) {
            answer = "Не получилось разобрать ответ сервиса погоды.";
            return;
        }
        cJSON* current = cJSON_GetObjectItem(root, "current");
        cJSON* daily = cJSON_GetObjectItem(root, "daily");
        double now_temp = NumberAt(current, "temperature_2m", -1000);
        int now_code = (int)NumberAt(current, "weather_code", -1);
        double t_max = ArrayNumber(daily, "temperature_2m_max", day, -1000);
        double t_min = ArrayNumber(daily, "temperature_2m_min", day, -1000);
        int code = (int)ArrayNumber(daily, "weather_code", day, -1);
        int rain = (int)ArrayNumber(daily, "precipitation_probability_max", day, -1);
        cJSON_Delete(root);
        if (t_max < -900 || t_min < -900) {
            answer = "Сервис погоды ответил что-то непонятное.";
            return;
        }

        std::string place = Place().city.empty() ? "" : "В городе " + Place().city + " ";
        if (day == 0 && now_temp > -900) {
            answer = (place.empty() ? "Сейчас " : place + "сейчас ") + Describe(now_code) + ", " +
                     Degrees(now_temp) + ". Днём до " + Degrees(t_max, false) + ", ночью " + Degrees(t_min, false) + ".";
        } else {
            std::string when = day == 2 ? "Послезавтра " : (day == 1 ? "Завтра " : "Сегодня ");
            answer = place + (place.empty() ? when : LowerFirst(when)) + Describe(code) + ", днём до " +
                     Degrees(t_max, false) + ", ночью " + Degrees(t_min, false) + ".";
        }
        if (rain >= 30) {
            answer += " Вероятность осадков " + std::to_string(rain) + " " +
                      Plural(rain, "процент", "процента", "процентов") + ".";
        }
    }

    // ---- Прогноз для экрана меню: числа вместо речи ----
    struct Forecast {
        bool ok = false;
        std::string error;  // если !ok: что показать человеку
        std::string city;
        bool has_now = false;
        double now_temp = 0;
        int now_code = -1;
        double t_max[3] = {0, 0, 0};
        double t_min[3] = {0, 0, 0};
        int code[3] = {-1, -1, -1};
        int rain[3] = {-1, -1, -1};  // вероятность осадков, %; -1 нет данных
    };

    // Как Answer, но складывает числа в структуру. Долгая (сеть): звать из отдельной задачи.
    static void Fetch(Forecast& f) {
        f = Forecast();
        if (!Locate()) {
            f.error = "Не получилось узнать, где я нахожусь.";
            return;
        }
        std::string url =
            "https://api.open-meteo.com/v1/forecast?latitude=" + Number(Place().lat) +
            "&longitude=" + Number(Place().lon) +
            "&current=temperature_2m,weather_code"
            "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
            "&timezone=auto&forecast_days=3";
        std::string body;
        if (!Get(url, body)) {
            f.error = "Сервис погоды не отвечает.";
            return;
        }
        cJSON* root = cJSON_Parse(body.c_str());
        if (root == nullptr) {
            f.error = "Непонятный ответ сервиса погоды.";
            return;
        }
        cJSON* current = cJSON_GetObjectItem(root, "current");
        cJSON* daily = cJSON_GetObjectItem(root, "daily");
        double now_temp = NumberAt(current, "temperature_2m", -1000);
        f.has_now = now_temp > -900;
        f.now_temp = f.has_now ? now_temp : 0;
        f.now_code = (int)NumberAt(current, "weather_code", -1);
        bool good = true;
        for (int d = 0; d < 3; d++) {
            double hi = ArrayNumber(daily, "temperature_2m_max", d, -1000);
            double lo = ArrayNumber(daily, "temperature_2m_min", d, -1000);
            if (hi < -900 || lo < -900) {
                good = false;
                break;
            }
            f.t_max[d] = hi;
            f.t_min[d] = lo;
            f.code[d] = (int)ArrayNumber(daily, "weather_code", d, -1);
            f.rain[d] = (int)ArrayNumber(daily, "precipitation_probability_max", d, -1);
        }
        cJSON_Delete(root);
        if (!good) {
            f.error = "Сервис погоды ответил что-то непонятное.";
            return;
        }
        f.city = Place().city;
        f.ok = true;
    }

    // Короткое слово для экрана (до ~13 букв)
    static const char* Short(int code) {
        switch (code) {
            case 0: return "ясно";
            case 1: return "почти ясно";
            case 2: return "облачно";
            case 3: return "пасмурно";
            case 45: case 48: return "туман";
            case 51: case 53: case 55: return "морось";
            case 56: case 57: return "лёд. морось";
            case 61: case 63: return "дождь";
            case 65: return "ливень";
            case 66: case 67: return "лёд. дождь";
            case 71: case 73: return "снег";
            case 75: return "снегопад";
            case 77: return "крупа";
            case 80: case 81: case 82: return "ливень";
            case 85: case 86: return "снегопад";
            case 95: return "гроза";
            case 96: case 99: return "гроза, град";
            default: return "нет данных";
        }
    }

private:
    static constexpr const char* kTag = "BmoWeather";

    struct PlaceInfo {
        bool known = false;
        double lat = 0;
        double lon = 0;
        std::string city;
    };

    static PlaceInfo& Place() {
        static PlaceInfo place;
        return place;
    }

    static std::string LowerFirst(std::string s) {
        // only the first Cyrillic capital letter of our own fixed words (Завтра, Сегодня, Послезавтра)
        if (s.size() >= 2 && (unsigned char)s[0] == 0xD0 && (unsigned char)s[1] >= 0x90 &&
            (unsigned char)s[1] <= 0x9F) {
            s[1] = (char)((unsigned char)s[1] + 0x20);
        } else if (s.size() >= 2 && (unsigned char)s[0] == 0xD0 && (unsigned char)s[1] >= 0xA0 &&
                   (unsigned char)s[1] <= 0xAF) {
            s[0] = (char)0xD1;
            s[1] = (char)((unsigned char)s[1] - 0x20);
        }
        return s;
    }

    static std::string Number(double v) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%.3f", v);
        return buf;
    }

    static const char* Plural(long n, const char* one, const char* few, const char* many) {
        long a = n < 0 ? -n : n;
        if (a % 100 >= 11 && a % 100 <= 14) {
            return many;
        }
        if (a % 10 == 1) {
            return one;
        }
        if (a % 10 >= 2 && a % 10 <= 4) {
            return few;
        }
        return many;
    }

    // "плюс 5 градусов", "минус 1 градус", "ноль градусов"; with_unit=false: "плюс 5"
    static std::string Degrees(double t, bool with_unit = true) {
        long n = std::lround(t);
        std::string sign = n > 0 ? "плюс " : (n < 0 ? "минус " : "");
        long a = n < 0 ? -n : n;
        if (n == 0) {
            return with_unit ? "ноль градусов" : "ноль";
        }
        std::string text = sign + std::to_string(a);
        return with_unit ? text + " " + Plural(a, "градус", "градуса", "градусов") : text;
    }

    // WMO weather codes
    static std::string Describe(int code) {
        switch (code) {
            case 0: return "ясно";
            case 1: return "преимущественно ясно";
            case 2: return "переменная облачность";
            case 3: return "пасмурно";
            case 45: case 48: return "туман";
            case 51: case 53: case 55: return "морось";
            case 56: case 57: return "ледяная морось";
            case 61: return "небольшой дождь";
            case 63: return "дождь";
            case 65: return "сильный дождь";
            case 66: case 67: return "ледяной дождь";
            case 71: return "небольшой снег";
            case 73: return "снег";
            case 75: return "сильный снег";
            case 77: return "снежные зёрна";
            case 80: case 81: return "ливень";
            case 82: return "сильный ливень";
            case 85: case 86: return "снегопад";
            case 95: return "гроза";
            case 96: case 99: return "гроза с градом";
            default: return "погода неясна";
        }
    }

    static double NumberAt(cJSON* object, const char* key, double fallback) {
        if (object == nullptr) {
            return fallback;
        }
        cJSON* item = cJSON_GetObjectItem(object, key);
        return cJSON_IsNumber(item) ? item->valuedouble : fallback;
    }

    static double ArrayNumber(cJSON* object, const char* key, int index, double fallback) {
        if (object == nullptr) {
            return fallback;
        }
        cJSON* item = cJSON_GetArrayItem(cJSON_GetObjectItem(object, key), index);
        return cJSON_IsNumber(item) ? item->valuedouble : fallback;
    }

    static bool Get(const std::string& url, std::string& body) {
        auto network = Board::GetInstance().GetNetwork();
        auto http = network->CreateHttp(0);
        if (auto opened = http->Open("GET", url); !opened) {
            ESP_LOGE(kTag, "Open failed: %s", opened.error().ToString().c_str());
            return false;
        }
        auto status = http->GetStatusCode();
        if (!status || *status != 200) {
            ESP_LOGE(kTag, "Status %d", status ? (int)*status : -1);
            return false;
        }
        body = http->ReadAll();
        http->Close();
        return !body.empty();
    }

    // Where am I? Asked once after power-up and remembered.
    static bool Locate() {
        PlaceInfo& place = Place();
        if (place.known) {
            return true;
        }
        std::string body;
        if (!Get("https://ipwho.is/?lang=ru&fields=success,city,latitude,longitude", body)) {
            return false;
        }
        cJSON* root = cJSON_Parse(body.c_str());
        if (root == nullptr) {
            return false;
        }
        bool ok = cJSON_IsTrue(cJSON_GetObjectItem(root, "success")) &&
                  cJSON_IsNumber(cJSON_GetObjectItem(root, "latitude")) &&
                  cJSON_IsNumber(cJSON_GetObjectItem(root, "longitude"));
        if (ok) {
            place.lat = cJSON_GetObjectItem(root, "latitude")->valuedouble;
            place.lon = cJSON_GetObjectItem(root, "longitude")->valuedouble;
            cJSON* city = cJSON_GetObjectItem(root, "city");
            if (cJSON_IsString(city) && city->valuestring != nullptr) {
                place.city = city->valuestring;
            }
            place.known = true;
            ESP_LOGI(kTag, "Place: %s (%.2f, %.2f)", place.city.c_str(), place.lat, place.lon);
        }
        cJSON_Delete(root);
        return ok;
    }
};

#endif  // BMO_WEATHER_H
