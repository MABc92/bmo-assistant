#ifndef BMO_LOCAL_H
#define BMO_LOCAL_H

// Questions BMO answers without the brain (instantly, and they do not use up the free LLM requests):
// time, date, timers and reminders, a calculator, and the weather (the weather itself is fetched
// by bmo_weather.h). Nothing here touches the hardware: it only reads the recognized Russian text,
// so it can be tested on a computer.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace bmo_local {

enum class Kind {
    None,             // not a local question: ask the brain
    Reply,            // `reply` is the whole answer (time, date, calculator, explanations)
    SetTimer,         // `seconds`
    SetReminder,      // `seconds` and `label`
    CancelTimers,
    TimerStatus,
    Weather,          // `seconds` = day: 0 today, 1 tomorrow, 2 the day after tomorrow
    AddEvent,         // `when`, `label` = title, `remind_min` (-1: the calendar's default)
    ListEvents,       // `when` (the date only)
    AddNote,          // `label` = the text; empty: the text is dictated next
    SendMessage,      // `contact` (-1: not found), `label` = the text; empty: the text is dictated next
    SaveAlias,        // `contact` (-1: not found), `label` = the new nickname
    ListContacts,
    SetVolume,        // `volume` 0..10, or `volume_step` +1/-1, or both unset: show the current level
    SetAlarm,         // `when` (время; дата — для разового), `weekdays` (бит 0..6 = пн..вс; 0 = разовый)
    CancelAlarms,     // "отмени будильник": выключить все
    ListAlarms,       // "какие у меня будильники"
};

// A date and maybe a time, in local time
struct When {
    bool has_date = false;
    bool has_time = false;
    int year = 0;  // e.g. 2026
    int mon = 0;   // 0..11
    int mday = 0;  // 1..31
    int hour = 0;
    int min = 0;
};

struct Intent {
    Kind kind = Kind::None;
    int seconds = 0;
    std::string label;
    std::string reply;
    When when;
    int remind_min = -1;
    int contact = -1;  // index in the list of names given to Classify
    int volume = -1;       // SetVolume: the level 0..10
    int volume_step = 0;   // SetVolume: louder +1, quieter -1
    int weekdays = 0;      // SetAlarm: бит 0..6 = пн..вс; 0 — разовый будильник
    bool clock = false;  // the answer says the time: the screen shows a big clock
};

// ---- Text helpers ----

// Lower case, "ё" -> "е", punctuation -> spaces, "," between digits kept as a decimal comma,
// symbols + - * / turned into words
inline std::string Normalize(const std::string& in, bool lower = true) {
    std::string out;
    auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
    for (size_t i = 0; i < in.size(); i++) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x80) {
            if (lower && c >= 'A' && c <= 'Z') {
                c = (unsigned char)(c - 'A' + 'a');
            }
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                out.push_back((char)c);
            } else if ((c == ',' || c == '.') && !out.empty() && is_digit(out.back()) &&
                       i + 1 < in.size() && is_digit(in[i + 1])) {
                out.push_back(',');
            } else if (c == '+') {
                out += " плюс ";
            } else if (c == '*') {
                out += " умножить ";
            } else if (c == '/') {
                out += " разделить ";
            } else if (c == '-') {
                bool left = out.empty() || out.back() == ' ' || is_digit(out.back());
                bool right = i + 1 >= in.size() || in[i + 1] == ' ' || is_digit(in[i + 1]);
                out += (left && right) ? " минус " : " ";
            } else {
                out.push_back(' ');
            }
        } else if ((c == 0xD0 || c == 0xD1) && i + 1 < in.size()) {
            unsigned char d = (unsigned char)in[++i];
            unsigned cp = ((c & 0x1Fu) << 6) | (d & 0x3Fu);
            if (cp == 0x0401) {
                cp = lower ? 0x0435 : 0x0415;  // Ё -> е (Е)
            } else if (cp == 0x0451) {
                cp = 0x0435;  // ё -> е
            } else if (lower && cp >= 0x0410 && cp <= 0x042F) {
                cp += 0x20;
            }
            if (cp >= 0x0410 && cp <= 0x044F) {
                out.push_back((char)(0xC0 | (cp >> 6)));
                out.push_back((char)(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(' ');
            }
        } else if (c == 0xC3 && i + 1 < in.size() && (unsigned char)in[i + 1] == 0x97) {
            i++;
            out += " умножить ";  // ×
        } else if (c == 0xC3 && i + 1 < in.size() && (unsigned char)in[i + 1] == 0xB7) {
            i++;
            out += " разделить ";  // ÷
        } else if (c >= 0xC0) {
            out.push_back(' ');  // another multi-byte character (its tail bytes are skipped)
        }
    }
    return out;
}

inline std::vector<std::string> Split(const std::string& text) {
    std::vector<std::string> words;
    std::string cur;
    for (char c : text) {
        if (c == ' ') {
            if (!cur.empty()) {
                words.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) {
        words.push_back(cur);
    }
    return words;
}

// The recognizer hears "Бима" in many ways (measured: "мимо"); these words are not part of a question
inline std::vector<std::string> StripNames(const std::vector<std::string>& words) {
    static const char* const names[] = {"бима", "бимо", "бимы", "бим", "мимо", "мима", "вима", "вимо", "бемо",
                                        "бине", "бино", "эй"};
    std::vector<std::string> out;
    for (auto& x : words) {
        bool is_name = false;
        for (auto n : names) {
            if (x == n) {
                is_name = true;
            }
        }
        if (!is_name) {
            out.push_back(x);
        }
    }
    return out;
}

inline bool Has(const std::vector<std::string>& w, const char* word) {
    for (auto& x : w) {
        if (x == word) {
            return true;
        }
    }
    return false;
}

inline bool HasPrefix(const std::vector<std::string>& w, const char* prefix) {
    for (auto& x : w) {
        if (x.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

inline bool InList(const std::string& word, const char* const* list, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (word == list[i]) {
            return true;
        }
    }
    return false;
}

// 1 час, 2 часа, 5 часов
inline const char* Plural(long n, const char* one, const char* few, const char* many) {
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

// ---- Numbers written with words ----

struct NumWord {
    const char* word;
    int value;
    int cls;  // 1 units, 2 teens, 3 tens, 4 hundreds
};

inline const NumWord* FindNumWord(const std::string& w) {
    static const NumWord table[] = {
        {"ноль", 0, 1}, {"нуль", 0, 1},
        {"один", 1, 1}, {"одна", 1, 1}, {"одну", 1, 1}, {"одно", 1, 1}, {"одного", 1, 1},
        {"два", 2, 1}, {"две", 2, 1}, {"двух", 2, 1},
        {"три", 3, 1}, {"трех", 3, 1},
        {"четыре", 4, 1}, {"четырех", 4, 1},
        {"пять", 5, 1}, {"пяти", 5, 1},
        {"шесть", 6, 1}, {"шести", 6, 1},
        {"семь", 7, 1}, {"семи", 7, 1},
        {"восемь", 8, 1}, {"восьми", 8, 1},
        {"девять", 9, 1}, {"девяти", 9, 1},
        {"десять", 10, 2}, {"десяти", 10, 2},
        {"одиннадцать", 11, 2}, {"двенадцать", 12, 2}, {"тринадцать", 13, 2},
        {"четырнадцать", 14, 2}, {"пятнадцать", 15, 2}, {"шестнадцать", 16, 2},
        {"семнадцать", 17, 2}, {"восемнадцать", 18, 2}, {"девятнадцать", 19, 2},
        {"двадцать", 20, 3}, {"тридцать", 30, 3}, {"сорок", 40, 3}, {"пятьдесят", 50, 3},
        {"шестьдесят", 60, 3}, {"семьдесят", 70, 3}, {"восемьдесят", 80, 3}, {"девяносто", 90, 3},
        {"сто", 100, 4}, {"двести", 200, 4}, {"триста", 300, 4}, {"четыреста", 400, 4},
        {"пятьсот", 500, 4}, {"шестьсот", 600, 4}, {"семьсот", 700, 4}, {"восемьсот", 800, 4},
        {"девятьсот", 900, 4},
        // genitive forms ("пятнадцать процентов от двухсот")
        {"одиннадцати", 11, 2}, {"двенадцати", 12, 2}, {"тринадцати", 13, 2}, {"четырнадцати", 14, 2},
        {"пятнадцати", 15, 2}, {"шестнадцати", 16, 2}, {"семнадцати", 17, 2}, {"восемнадцати", 18, 2},
        {"девятнадцати", 19, 2}, {"двадцати", 20, 3}, {"тридцати", 30, 3}, {"сорока", 40, 3},
        {"пятидесяти", 50, 3}, {"шестидесяти", 60, 3}, {"семидесяти", 70, 3}, {"восьмидесяти", 80, 3},
        {"девяноста", 90, 3}, {"ста", 100, 4}, {"двухсот", 200, 4}, {"трехсот", 300, 4},
        {"четырехсот", 400, 4}, {"пятисот", 500, 4}, {"шестисот", 600, 4}, {"семисот", 700, 4},
        {"восьмисот", 800, 4}, {"девятисот", 900, 4},
    };
    for (auto& e : table) {
        if (w == e.word) {
            return &e;
        }
    }
    return nullptr;
}

inline bool IsThousand(const std::string& w) {
    return w == "тысяча" || w == "тысячу" || w == "тысячи" || w == "тысяч";
}

inline bool IsNumeric(const std::string& w) {
    if (w.empty() || w[0] < '0' || w[0] > '9') {
        return false;
    }
    for (char c : w) {
        if (!((c >= '0' && c <= '9') || c == ',')) {
            return false;
        }
    }
    return true;
}

// Reads a number starting at words[i] (digits, or words like "двадцать пять", "две тысячи сто").
// `used` = how many words it took.
inline bool ParseNumber(const std::vector<std::string>& words, size_t i, double& value, size_t& used) {
    if (i >= words.size()) {
        return false;
    }
    if (IsNumeric(words[i])) {
        std::string s = words[i];
        for (auto& c : s) {
            if (c == ',') {
                c = '.';
            }
        }
        value = strtod(s.c_str(), nullptr);
        used = 1;
        return true;
    }
    double total = 0;
    long current = 0;
    bool any = false;
    bool thousand_done = false;
    int prev = 0;  // class of the previous word in the current group
    size_t j = i;
    for (; j < words.size(); j++) {
        const NumWord* nw = FindNumWord(words[j]);
        if (nw != nullptr) {
            bool ok = prev == 0 || (prev == 4 && nw->cls <= 3) || (prev == 3 && nw->cls == 1);
            if (!ok) {
                break;
            }
            current += nw->value;
            prev = nw->cls;
            any = true;
        } else if (IsThousand(words[j]) && !thousand_done && (any || j == i)) {
            total += (double)(current == 0 ? 1 : current) * 1000.0;
            current = 0;
            prev = 0;
            thousand_done = true;
            any = true;
        } else {
            break;
        }
    }
    if (!any) {
        return false;
    }
    value = total + (double)current;
    used = j - i;
    return true;
}

inline std::string FormatNumber(double v) {
    char buf[48];
    if (std::fabs(v - std::round(v)) < 1e-9 && std::fabs(v) < 1e15) {
        snprintf(buf, sizeof(buf), "%.0f", std::round(v) == 0 ? 0.0 : std::round(v));
    } else {
        snprintf(buf, sizeof(buf), "%.4f", v);
        std::string s = buf;
        while (!s.empty() && s.back() == '0') {
            s.pop_back();
        }
        if (!s.empty() && s.back() == '.') {
            s.pop_back();
        }
        for (auto& c : s) {
            if (c == '.') {
                c = ',';
            }
        }
        return s;
    }
    return buf;
}

// ---- Time and date ----

inline std::string TimeText(const tm& t) {
    std::string s = "Сейчас " + std::to_string(t.tm_hour) + " " +
                    Plural(t.tm_hour, "час", "часа", "часов");
    if (t.tm_min == 0) {
        return "Сейчас ровно " + std::to_string(t.tm_hour) + " " +
               Plural(t.tm_hour, "час", "часа", "часов") + ".";
    }
    return s + " " + std::to_string(t.tm_min) + " " + Plural(t.tm_min, "минута", "минуты", "минут") + ".";
}

inline std::string DateText(const tm& t) {
    static const char* const weekdays[7] = {"воскресенье", "понедельник", "вторник", "среда",
                                            "четверг", "пятница", "суббота"};
    static const char* const months[12] = {"января", "февраля", "марта", "апреля", "мая", "июня",
                                           "июля", "августа", "сентября", "октября", "ноября", "декабря"};
    return std::string("Сегодня ") + weekdays[t.tm_wday % 7] + ", " + std::to_string(t.tm_mday) + " " +
           months[t.tm_mon % 12] + " " + std::to_string(t.tm_year + 1900) + " года.";
}

// "1 час 30 минут 5 секунд"
inline std::string DurationText(long seconds) {
    long h = seconds / 3600, m = (seconds % 3600) / 60, s = seconds % 60;
    std::string out;
    auto add = [&out](long n, const char* one, const char* few, const char* many) {
        if (n > 0) {
            if (!out.empty()) {
                out += " ";
            }
            out += std::to_string(n) + " " + Plural(n, one, few, many);
        }
    };
    add(h, "час", "часа", "часов");
    add(m, "минуту", "минуты", "минут");
    add(s, "секунду", "секунды", "секунд");
    return out.empty() ? "0 секунд" : out;
}

inline bool IsTimeDateQuestion(const std::vector<std::string>& w, bool& want_time, bool& want_date) {
    static const char* const vocab[] = {
        "бима", "бимо", "эй", "привет", "скажи", "подскажи", "подскажите", "назови", "мне",
        "пожалуйста", "сейчас", "сегодня", "сколько", "времени", "время", "который", "час", "часов",
        "какое", "какая", "какой", "число", "дата", "дату", "даты", "день", "недели", "точное", "и",
        "а", "ну", "сегодняшнее", "сегодняшняя", "сегодняшний", "текущее", "текущая", "текущий",
        "уже", "там", "у", "нас", "теперь"};
    if (w.empty()) {
        return false;
    }
    // the recognizer turns the name into anything ("Ольга время", "бим, а сколько время"): one
    // unknown word at the very beginning is allowed
    for (size_t i = 0; i < w.size(); i++) {
        if (!InList(w[i], vocab, sizeof(vocab) / sizeof(vocab[0])) && !(i == 0 && w.size() >= 2)) {
            return false;
        }
    }
    want_time = Has(w, "час") || Has(w, "времени") || Has(w, "время");
    want_date = Has(w, "число") || Has(w, "дата") || Has(w, "дату") || Has(w, "даты") ||
                Has(w, "день") || Has(w, "недели");
    return want_time || want_date;
}

// ---- Timers and reminders ----

inline int UnitSeconds(const std::string& w) {
    if (w.rfind("секунд", 0) == 0) {
        return 1;
    }
    if (w.rfind("минут", 0) == 0) {
        return 60;
    }
    if (w == "час" || w == "часа" || w == "часов" || w == "часу") {
        return 3600;
    }
    return 0;
}

// Finds "5 минут", "час тридцать минут", "полтора часа", "полчаса" ... mask marks the words used
inline bool ParseDuration(const std::vector<std::string>& words, double& seconds, std::vector<bool>& mask) {
    seconds = 0;
    bool found = false;
    mask.assign(words.size(), false);
    for (size_t i = 0; i < words.size();) {
        const std::string& w = words[i];
        if (w == "полчаса" || w == "полминуты") {
            seconds += (w == "полчаса") ? 1800 : 30;
            mask[i] = true;
            found = true;
            i++;
            continue;
        }
        double n = 0;
        size_t used = 0;
        bool ok = false;
        if (w == "полтора" || w == "полторы") {
            n = 1.5;
            used = 1;
            ok = true;
        } else {
            ok = ParseNumber(words, i, n, used);
        }
        if (ok && i + used < words.size()) {
            int u = UnitSeconds(words[i + used]);
            if (u > 0) {
                seconds += n * u;
                for (size_t k = i; k <= i + used; k++) {
                    mask[k] = true;
                }
                found = true;
                i += used + 1;
                continue;
            }
        }
        if (w == "час" || w == "минуту" || w == "секунду") {
            seconds += UnitSeconds(w);  // "через час"
            mask[i] = true;
            found = true;
        }
        i++;
    }
    return found;
}

inline std::string ReminderLabel(const std::vector<std::string>& words, const std::vector<bool>& mask) {
    static const char* const fillers[] = {"напомни", "напомнить", "напомните", "напомню", "мне", "меня",
                                          "пожалуйста", "бима", "бимо", "эй", "что", "чтобы", "и",
                                          "таймер", "поставь"};
    size_t first_masked = words.size();
    for (size_t i = 0; i < words.size(); i++) {
        if (mask[i]) {
            first_masked = i;
            break;
        }
    }
    std::vector<std::string> kept;
    for (size_t i = 0; i < words.size(); i++) {
        if (mask[i]) {
            continue;
        }
        // "через" / "на" right in front of the time belong to the time, not to the text
        if (i + 1 == first_masked && (words[i] == "через" || words[i] == "на")) {
            continue;
        }
        kept.push_back(words[i]);
    }
    size_t b = 0, e = kept.size();
    while (b < e && InList(kept[b], fillers, sizeof(fillers) / sizeof(fillers[0]))) {
        b++;
    }
    while (e > b && InList(kept[e - 1], fillers, sizeof(fillers) / sizeof(fillers[0]))) {
        e--;
    }
    std::string label;
    for (size_t i = b; i < e; i++) {
        label += (label.empty() ? "" : " ") + kept[i];
    }
    return label;
}

// ---- Calculator ----

inline bool Calculate(const std::vector<std::string>& w, std::string& reply) {
    static const char* const fillers[] = {
        "сколько", "будет", "посчитай", "посчитайте", "вычисли", "вычислите", "равно", "чему",
        "равна", "равен", "скажи", "подскажи", "а", "ну", "это", "получится", "бима", "бимо", "эй",
        "пожалуйста", "мне", "на", "и", "давай", "реши", "тогда"};
    std::vector<double> nums;
    std::vector<char> ops;
    bool expect_num = true;
    bool negative = false;
    bool had_sqrt = false;
    for (size_t i = 0; i < w.size(); i++) {
        const std::string& word = w[i];
        if (InList(word, fillers, sizeof(fillers) / sizeof(fillers[0]))) {
            continue;
        }
        if (expect_num) {
            double v = 0;
            size_t used = 0;
            if (word == "минус" && nums.empty() && !negative) {
                negative = true;
                continue;
            }
            if (word == "корень" && i + 1 < w.size() && w[i + 1] == "из") {
                if (!ParseNumber(w, i + 2, v, used) || v < 0) {
                    return false;
                }
                v = std::sqrt(v);
                had_sqrt = true;
                i += 1 + used;
            } else if (ParseNumber(w, i, v, used)) {
                i += used - 1;
            } else {
                return false;
            }
            nums.push_back(negative ? -v : v);
            negative = false;
            expect_num = false;
        } else {
            char op = 0;
            if (word == "плюс") {
                op = '+';
            } else if (word == "минус") {
                op = '-';
            } else if (word == "умножить" || word == "помножить" || word == "умножь" || word == "помножь") {
                op = '*';
            } else if (word == "разделить" || word == "поделить" || word == "раздели" ||
                       word == "подели" || word == "делить") {
                op = '/';
            } else if (word.rfind("процент", 0) == 0 && i + 1 < w.size() && w[i + 1] == "от") {
                op = 'p';
                i++;
            } else {
                return false;
            }
            ops.push_back(op);
            expect_num = true;
        }
    }
    if (expect_num || nums.empty() || (nums.size() < 2 && !had_sqrt)) {
        return false;
    }
    // * / and "percent of" first, then + and -
    std::vector<double> terms;
    std::vector<char> sums;
    terms.push_back(nums[0]);
    for (size_t k = 0; k < ops.size(); k++) {
        double v = nums[k + 1];
        char op = ops[k];
        if (op == '*' || op == '/' || op == 'p') {
            if (op == '/' && v == 0) {
                reply = "На ноль делить нельзя.";
                return true;
            }
            double a = terms.back();
            terms.back() = op == '*' ? a * v : (op == '/' ? a / v : a * v / 100.0);
        } else {
            sums.push_back(op);
            terms.push_back(v);
        }
    }
    double result = terms[0];
    for (size_t k = 0; k < sums.size(); k++) {
        result = sums[k] == '+' ? result + terms[k + 1] : result - terms[k + 1];
    }
    reply = result < 0 && FormatNumber(result)[0] == '-' ? "Получается минус " + FormatNumber(-result) + "."
                                                          : "Получается " + FormatNumber(result) + ".";
    return true;
}

// ---- Weather: which day is asked about, and whether it is a question we can answer ----

inline bool IsWeatherQuestion(const std::vector<std::string>& w) {
    bool weather_word = HasPrefix(w, "погод");
    bool other_word = HasPrefix(w, "дожд") || HasPrefix(w, "снег") || HasPrefix(w, "зонт") ||
                      HasPrefix(w, "температур") || HasPrefix(w, "градус") || Has(w, "холодно") ||
                      Has(w, "жарко") || Has(w, "тепло") || HasPrefix(w, "гроз");
    bool when_word = Has(w, "улице") || Has(w, "завтра") || Has(w, "сегодня") || Has(w, "сейчас") ||
                     Has(w, "послезавтра") || Has(w, "снаружи");
    bool outside = Has(w, "улице") && (Has(w, "что") || Has(w, "как") || Has(w, "какая") || Has(w, "какой"));
    return weather_word || (other_word && when_word) || outside;
}

// ---- Calendar and notes ----

inline int MonthIndex(const std::string& w) {
    static const char* const months[12] = {"января", "февраля", "марта", "апреля", "мая", "июня",
                                           "июля", "августа", "сентября", "октября", "ноября", "декабря"};
    for (int i = 0; i < 12; i++) {
        if (w == months[i]) {
            return i;
        }
    }
    return -1;
}

// 0 = Sunday, as tm_wday
inline int WeekdayIndex(const std::string& w) {
    static const struct { const char* word; int day; } days[] = {
        {"понедельник", 1}, {"вторник", 2}, {"среду", 3}, {"среда", 3}, {"четверг", 4},
        {"пятницу", 5}, {"пятница", 5}, {"субботу", 6}, {"суббота", 6}, {"воскресенье", 0}};
    for (auto& d : days) {
        if (w == d.word) {
            return d.day;
        }
    }
    return -1;
}

// "пятого"/"пятое" -> 5, "двадцать первого" -> 21 (used words in `used`)
inline int OrdinalDay(const std::vector<std::string>& w, size_t i, size_t& used) {
    static const char* const ord[] = {"", "первого", "второго", "третьего", "четвертого", "пятого",
                                       "шестого", "седьмого", "восьмого", "девятого", "десятого",
                                       "одиннадцатого", "двенадцатого", "тринадцатого", "четырнадцатого",
                                       "пятнадцатого", "шестнадцатого", "семнадцатого", "восемнадцатого",
                                       "девятнадцатого", "двадцатого"};
    static const char* const nom[] = {"", "первое", "второе", "третье", "четвертое", "пятое", "шестое",
                                       "седьмое", "восьмое", "девятое", "десятое", "одиннадцатое",
                                       "двенадцатое", "тринадцатое", "четырнадцатое", "пятнадцатое",
                                       "шестнадцатое", "семнадцатое", "восемнадцатое", "девятнадцатое",
                                       "двадцатое"};
    auto find = [&](const std::string& word) {
        for (int k = 1; k <= 20; k++) {
            if (word == ord[k] || word == nom[k]) {
                return k;
            }
        }
        return (word == "тридцатого" || word == "тридцатое") ? 30 : 0;
    };
    if (i >= w.size()) {
        return 0;
    }
    if ((w[i] == "двадцать" || w[i] == "тридцать") && i + 1 < w.size()) {
        int unit = find(w[i + 1]);
        if (unit >= 1 && unit <= 9) {
            used = 2;
            return (w[i] == "двадцать" ? 20 : 30) + unit;
        }
    }
    int v = find(w[i]);
    if (v > 0) {
        used = 1;
    }
    return v;
}

inline void SetDay(const tm& now, int days_ahead, When& when) {
    tm t = now;
    t.tm_mday += days_ahead;
    t.tm_hour = 12;
    t.tm_isdst = -1;
    mktime(&t);
    when.has_date = true;
    when.year = t.tm_year + 1900;
    when.mon = t.tm_mon;
    when.mday = t.tm_mday;
}

// Finds a date ("сегодня", "завтра", "в пятницу", "через 3 дня", "5 ноября", "пятого ноября") and a time
// ("в 15:00", "в 3 часа дня", "в 15 30", "в полдень"). The words used are marked in `mask`.
inline void ParseWhen(const std::vector<std::string>& w, const tm& now, std::vector<bool>& mask, When& when) {
    for (size_t i = 0; i < w.size(); i++) {
        if (mask[i]) {
            continue;
        }
        const std::string& x = w[i];
        // relative days
        int rel = x == "сегодня" ? 0 : (x == "завтра" ? 1 : (x == "послезавтра" ? 2 : -1));
        if (rel >= 0 && !when.has_date) {
            SetDay(now, rel, when);
            mask[i] = true;
            if (i > 0 && (w[i - 1] == "на")) {
                mask[i - 1] = true;
            }
            continue;
        }
        // "через 3 дня", "через неделю"
        if (x == "через" && i + 1 < w.size() && !when.has_date) {
            double n = 1;
            size_t used = 0;
            size_t j = i + 1;
            if (ParseNumber(w, j, n, used)) {
                j += used;
            }
            if (j < w.size()) {
                const std::string& u = w[j];
                int days = (u == "день" || u == "дня" || u == "дней") ? 1
                           : (u == "неделю" || u == "недели" || u == "недель") ? 7 : 0;
                if (days > 0) {
                    SetDay(now, (int)n * days, when);
                    for (size_t k = i; k <= j; k++) {
                        mask[k] = true;
                    }
                    continue;
                }
            }
        }
        // a day of the week: the next one (a week ahead if it is today)
        int wd = WeekdayIndex(x);
        if (wd >= 0 && !when.has_date) {
            int ahead = (wd - now.tm_wday + 7) % 7;
            if (ahead == 0) {
                ahead = 7;
            }
            SetDay(now, ahead, when);
            mask[i] = true;
            size_t k = i;
            if (k > 0 && (w[k - 1] == "следующий" || w[k - 1] == "следующую" || w[k - 1] == "следующее")) {
                mask[--k] = true;
            }
            if (k > 0 && (w[k - 1] == "в" || w[k - 1] == "во" || w[k - 1] == "на")) {
                mask[k - 1] = true;
            }
            continue;
        }
        // "5 ноября", "пятого ноября", "двадцать первого ноября"
        if (!when.has_date) {
            size_t used = 0;
            double n = 0;
            int day = OrdinalDay(w, i, used);
            if (day == 0 && ParseNumber(w, i, n, used)) {
                day = (int)n;
            }
            if (day >= 1 && day <= 31 && i + used < w.size()) {
                int mon = MonthIndex(w[i + used]);
                if (mon >= 0) {
                    when.has_date = true;
                    when.mon = mon;
                    when.mday = day;
                    bool passed = mon < now.tm_mon || (mon == now.tm_mon && day < now.tm_mday);
                    when.year = now.tm_year + 1900 + (passed ? 1 : 0);
                    for (size_t k = i; k <= i + used; k++) {
                        mask[k] = true;
                    }
                    if (i > 0 && w[i - 1] == "на") {
                        mask[i - 1] = true;
                    }
                    continue;
                }
            }
        }
        // a time straight after the date word, without a preposition: "завтра пятнадцать ноль ноль"
        if (i > 0 && mask[i - 1] && !when.has_time && when.has_date && x != "в" && x != "к" && x != "на") {
            double h = 0, m = 0;
            size_t used = 0, mused = 0;
            if (ParseNumber(w, i, h, used) && h >= 0 && h <= 24) {
                size_t j = i + used;
                bool zero_zero = j < w.size() && w[j] == "ноль";
                bool hours_word = j < w.size() && (w[j] == "час" || w[j] == "часа" || w[j] == "часов");
                bool minutes = j < w.size() && ParseNumber(w, j, m, mused) && m >= 0 && m <= 59 && w[j] != "ноль";
                if (zero_zero || hours_word || minutes) {
                    if (zero_zero) {
                        j++;
                        if (j < w.size() && w[j] == "ноль") {
                            j++;
                        }
                        m = 0;
                    } else if (hours_word) {
                        j++;
                        m = 0;
                        if (j < w.size() && ParseNumber(w, j, m, mused) && m >= 0 && m <= 59) {
                            j += mused;
                            if (j < w.size() && w[j].rfind("минут", 0) == 0) {
                                j++;
                            }
                        } else {
                            m = 0;
                        }
                    } else {
                        j += mused;
                    }
                    int hour = (int)h;
                    if (j < w.size()) {
                        const std::string& part = w[j];
                        if (part == "дня" || part == "вечера") {
                            if (hour < 12) {
                                hour += 12;
                            }
                            j++;
                        } else if (part == "ночи") {
                            if (hour == 12) {
                                hour = 0;
                            }
                            j++;
                        } else if (part == "утра") {
                            j++;
                        }
                    }
                    when.has_time = true;
                    when.hour = hour % 24;
                    when.min = (int)m;
                    for (size_t k = i; k < j; k++) {
                        mask[k] = true;
                    }
                    i = j - 1;
                    continue;
                }
            }
        }
        // a time after "в" / "к" / "на" (the recognizer says "на пятнадцать ноль ноль")
        if ((x == "в" || x == "к" || x == "на") && i + 1 < w.size() && !when.has_time) {
            if (w[i + 1] == "полдень" || w[i + 1] == "полночь") {
                when.has_time = true;
                when.hour = w[i + 1] == "полдень" ? 12 : 0;
                when.min = 0;
                mask[i] = mask[i + 1] = true;
                continue;
            }
            double h = 0;
            size_t used = 0;
            if (!ParseNumber(w, i + 1, h, used) || h < 0 || h > 24) {
                continue;
            }
            size_t j = i + 1 + used;
            if (j < w.size() && MonthIndex(w[j]) >= 0) {
                continue;  // "в 5 ноября" is a date, handled above
            }
            if (x == "на") {
                // "на 5 минут", "на 3 дня" are durations; a time looks like "на 15 ноль ноль", "на 3 часа"
                double probe = 0;
                size_t probe_used = 0;
                bool looks_like_time =
                    j < w.size() && (w[j] == "ноль" || w[j] == "час" || w[j] == "часа" || w[j] == "часов" ||
                                     IsNumeric(w[j]) || ParseNumber(w, j, probe, probe_used));
                if (!looks_like_time) {
                    continue;
                }
            }
            if (j < w.size() && (w[j] == "час" || w[j] == "часа" || w[j] == "часов")) {
                j++;
            }
            double m = 0;
            size_t mused = 0;
            if (j < w.size() && ParseNumber(w, j, m, mused) && m >= 0 && m <= 59) {
                j += mused;
                if (j < w.size() && w[j] == "ноль") {
                    j++;  // "пятнадцать ноль ноль"
                }
                if (j < w.size() && w[j].rfind("минут", 0) == 0) {
                    j++;
                }
            } else {
                m = 0;
            }
            int hour = (int)h;
            if (j < w.size()) {
                const std::string& p = w[j];
                if (p == "дня" || p == "вечера") {
                    if (hour < 12) {
                        hour += 12;
                    }
                    j++;
                } else if (p == "ночи") {
                    if (hour == 12) {
                        hour = 0;
                    }
                    j++;
                } else if (p == "утра") {
                    j++;
                }
            }
            when.has_time = true;
            when.hour = hour % 24;
            when.min = (int)m;
            for (size_t k = i; k < j; k++) {
                mask[k] = true;
            }
            i = j - 1;
        }
    }
}

// "напомни за 3 часа", "с напоминанием за полчаса" -> minutes, or -1
inline int ParseRemind(const std::vector<std::string>& w, std::vector<bool>& mask) {
    size_t r = w.size();
    for (size_t i = 0; i < w.size(); i++) {
        if (w[i].rfind("напомн", 0) == 0 || w[i].rfind("напоминани", 0) == 0) {
            r = i;
            break;
        }
    }
    if (r == w.size()) {
        // the recognizer sometimes drops "напомни": "... поход в кино за три часа" at the very end
        for (size_t i = 0; i + 1 < w.size(); i++) {
            if (w[i] != "за" || mask[i]) {
                continue;
            }
            double n = 1;
            size_t used = 0, j = i + 1;
            if (w[j] == "полчаса") {
                if (j + 1 == w.size()) {
                    mask[i] = mask[j] = true;
                    return 30;
                }
                continue;
            }
            if (ParseNumber(w, j, n, used)) {
                j += used;
            }
            if (j + 1 != w.size()) {
                continue;  // the time must be the last words
            }
            const std::string& u = w[j];
            double unit = u.rfind("минут", 0) == 0 ? 1
                          : (u == "час" || u == "часа" || u == "часов") ? 60
                          : (u == "день" || u == "дня" || u == "дней") ? 1440 : 0;
            if (unit == 0) {
                continue;
            }
            for (size_t k = i; k <= j; k++) {
                mask[k] = true;
            }
            return (int)(n * unit + 0.5);
        }
        return -1;
    }
    for (size_t i = r + 1; i + 1 < w.size(); i++) {
        if (w[i] != "за") {
            continue;
        }
        size_t j = i + 1;
        double n = 1;
        size_t used = 0;
        if (w[j] == "полчаса") {
            n = 30;
            j++;
        } else {
            if (ParseNumber(w, j, n, used)) {
                j += used;
            } else if (w[j] == "полтора" || w[j] == "полторы") {
                n = 1.5;
                j++;
            }
            if (j >= w.size()) {
                return -1;
            }
            const std::string& u = w[j];
            double unit = u.rfind("минут", 0) == 0 ? 1
                          : (u == "час" || u == "часа" || u == "часов") ? 60
                          : (u == "день" || u == "дня" || u == "дней" || u == "сутки") ? 1440
                          : (u == "неделю" || u == "недели") ? 10080 : 0;
            if (unit == 0) {
                return -1;
            }
            n *= unit;
            j++;
        }
        mask[r] = true;
        if (r + 1 < w.size() && (w[r + 1] == "мне" || w[r + 1] == "меня")) {
            mask[r + 1] = true;
        }
        if (r > 0 && w[r - 1] == "с") {
            mask[r - 1] = true;
        }
        if (r > 0 && w[r - 1] == "и") {
            mask[r - 1] = true;
        }
        for (size_t k = i; k < j; k++) {
            mask[k] = true;
        }
        return (int)(n + 0.5);
    }
    return -1;
}

// First letter to upper case (Cyrillic or Latin)
inline std::string Capitalize(std::string s) {
    if (s.size() >= 2 && (unsigned char)s[0] == 0xD0 && (unsigned char)s[1] >= 0xB0 && (unsigned char)s[1] <= 0xBF) {
        s[1] = (char)((unsigned char)s[1] - 0x20);
    } else if (s.size() >= 2 && (unsigned char)s[0] == 0xD1 && (unsigned char)s[1] >= 0x80 &&
               (unsigned char)s[1] <= 0x8F) {
        s[0] = (char)0xD0;
        s[1] = (char)((unsigned char)s[1] + 0x20);
    } else if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') {
        s[0] = (char)(s[0] - 'a' + 'A');
    }
    return s;
}

// The words that are left, without the command words ("добавь событие ..."); `raw` keeps the
// original letter case. The recognizer bends these words ("добавив события"), so they are
// recognized by their beginning, and only at the two ends of the phrase.
inline std::string Leftover(const std::vector<std::string>& w, const std::vector<std::string>& raw,
                            const std::vector<bool>& mask) {
    static const char* const command_prefix[] = {
        "добав", "созда", "запиш", "постав", "заплан", "внес", "событи", "мероприят", "календар",
        "гугл", "google", "пожалуйста", "нов", "заметк", "напомн", "записа"};
    static const char* const edge[] = {"в", "во", "на", "с", "и", "у", "меня", "мне", "а", "ну", "к", "что",
                                       "про", "о", "об", "это", "за"};
    std::vector<std::string> kept_low, kept;
    for (size_t i = 0; i < w.size(); i++) {
        if (mask[i]) {
            continue;
        }
        kept_low.push_back(w[i]);
        kept.push_back(i < raw.size() ? raw[i] : w[i]);
    }
    auto is_command = [&](const std::string& word) {
        for (auto prefix : command_prefix) {
            if (word.rfind(prefix, 0) == 0) {
                return true;
            }
        }
        return InList(word, edge, sizeof(edge) / sizeof(edge[0]));
    };
    size_t b = 0, e = kept.size();
    while (b < e && is_command(kept_low[b])) {
        b++;
    }
    while (e > b && is_command(kept_low[e - 1])) {
        e--;
    }
    std::string out;
    for (size_t i = b; i < e; i++) {
        std::string word = kept[i];
        if (i == b && kept_low[i] == "встречу") {
            word = "встреча";
        }
        out += (out.empty() ? "" : " ") + word;
    }
    return Capitalize(out);
}

// "завтра", "в пятницу, 6 ноября", "5 декабря"
inline std::string DayPhrase(const When& when, const tm& now) {
    static const char* const months[12] = {"января", "февраля", "марта", "апреля", "мая", "июня",
                                           "июля", "августа", "сентября", "октября", "ноября", "декабря"};
    static const char* const weekdays[7] = {"в воскресенье", "в понедельник", "во вторник", "в среду",
                                            "в четверг", "в пятницу", "в субботу"};
    tm a = now;
    a.tm_hour = 12;
    a.tm_min = a.tm_sec = 0;
    a.tm_isdst = -1;
    tm b = a;
    b.tm_year = when.year - 1900;
    b.tm_mon = when.mon;
    b.tm_mday = when.mday;
    time_t ta = mktime(&a), tb = mktime(&b);
    long days = std::lround(difftime(tb, ta) / 86400.0);
    if (days == 0) {
        return "сегодня";
    }
    if (days == 1) {
        return "завтра";
    }
    if (days == 2) {
        return "послезавтра";
    }
    std::string date = std::to_string(when.mday) + " " + months[when.mon % 12];
    if (days > 2 && days < 7) {
        return std::string(weekdays[b.tm_wday % 7]) + ", " + date;
    }
    return date;
}

inline std::string TimePhrase(const When& when) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%d:%02d", when.hour % 100, when.min % 100);
    return std::string("в ") + buf;
}

inline bool IsCalendarRequest(const std::vector<std::string>& w, const std::vector<std::string>& raw,
                              const tm& now, Intent& in) {
    bool add_verb = HasPrefix(w, "добав") || HasPrefix(w, "созда") || HasPrefix(w, "запиш") ||
                    HasPrefix(w, "постав") || HasPrefix(w, "заплан") || Has(w, "внеси");
    bool calendar_word = HasPrefix(w, "событи") || HasPrefix(w, "встреч") || HasPrefix(w, "мероприяти") ||
                         HasPrefix(w, "календар");
    bool note_word = HasPrefix(w, "заметк");

    // a note: "создай заметку", "запиши заметку купить краску", "запиши: ..." (without calendar words)
    if (note_word || (Has(w, "запиши") && !calendar_word)) {
        size_t start = 0;
        for (size_t i = 0; i < w.size(); i++) {
            if (w[i].rfind("заметк", 0) == 0 || (!note_word && w[i] == "запиши")) {
                start = i + 1;
                break;
            }
        }
        std::vector<bool> mask(w.size(), false);
        for (size_t i = 0; i < start; i++) {
            mask[i] = true;
        }
        in.kind = Kind::AddNote;
        in.label = Leftover(w, raw, mask);
        return true;
    }

    // what is planned: "что у меня завтра", "какие планы на пятницу", "что в календаре"
    bool ask = ((Has(w, "что") && Has(w, "у") && Has(w, "меня")) || Has(w, "планы") ||
                (calendar_word && (Has(w, "что") || Has(w, "какие") || Has(w, "есть")))) &&
               !IsWeatherQuestion(w);
    if (!add_verb && ask) {
        std::vector<bool> mask(w.size(), false);
        ParseWhen(w, now, mask, in.when);
        if (!in.when.has_date) {
            SetDay(now, 0, in.when);
        }
        in.kind = Kind::ListEvents;
        return true;
    }

    // a new event: "добавь событие завтра в 15:00 поход в кино, напомни за 3 часа"
    if (add_verb && calendar_word) {
        std::vector<bool> mask(w.size(), false);
        in.remind_min = ParseRemind(w, mask);
        ParseWhen(w, now, mask, in.when);
        if (!in.when.has_date) {
            if (!in.when.has_time) {
                in.kind = Kind::Reply;
                in.reply = "Скажи, на какой день, например: добавь событие завтра в 15:00 поход в кино.";
                return true;
            }
            // only a time: today, or tomorrow if that time has already passed
            bool passed = in.when.hour * 60 + in.when.min <= now.tm_hour * 60 + now.tm_min;
            SetDay(now, passed ? 1 : 0, in.when);
        }
        in.label = Leftover(w, raw, mask);  // empty: BMO asks for the title
        in.kind = Kind::AddEvent;
        return true;
    }
    return false;
}

// A dictated title: "Поход в кино." -> "Поход в кино"
inline std::string CleanTitle(std::string s) {
    while (!s.empty() && (s.back() == '.' || s.back() == '!' || s.back() == '?' || s.back() == ' ')) {
        s.pop_back();
    }
    size_t first = s.find_first_not_of(' ');
    return first == std::string::npos ? "" : Capitalize(s.substr(first));
}

// ---- Messages to other people (Telegram) ----

// A name (one word, lower case) is found by its stem, so that "маме", "Саше", "Ольге", "Игорю",
// "Олегу" match "мама", "саша", "ольга", "игорь", "олег"
inline bool NameMatches(const std::string& word, const std::string& name) {
    static const char* const name_ends[] = {"а", "я", "о", "е", "ь", "й", "и", "ы", "у", "ю"};
    std::string stem = name;
    for (auto e : name_ends) {
        std::string end = e;
        if (stem.size() >= end.size() + 4 && stem.compare(stem.size() - end.size(), end.size(), end) == 0) {
            stem.erase(stem.size() - end.size());  // at least two letters are left
            break;
        }
    }
    if (word.rfind(stem, 0) != 0) {
        return false;
    }
    static const char* const word_ends[] = {"", "а", "я", "о", "е", "и", "ы", "у", "ю", "ь", "й", "ой", "ей",
                                            "ою", "ею", "ом", "ем", "ому", "ему", "ого", "его", "ым", "им",
                                            "ую", "ая", "ые", "ие", "ых", "их", "му", "ом"};
    return InList(word.substr(stem.size()), word_ends, sizeof(word_ends) / sizeof(word_ends[0]));
}

// The key ("саша", "крутой чувак") is heard at w[at...]: every word of it, each in any case
inline bool KeyAt(const std::vector<std::string>& w, size_t at, const std::vector<std::string>& key) {
    if (key.empty() || at + key.size() > w.size()) {
        return false;
    }
    for (size_t j = 0; j < key.size(); j++) {
        if (!NameMatches(w[at + j], key[j])) {
            return false;
        }
    }
    return true;
}

// The first key heard at w[at...] (the longest of those that fit); returns its index, or -1.
// `words` is how many words it took.
inline int FindKey(const std::vector<std::string>& w, size_t at, const std::vector<std::string>& keys,
                   size_t& words) {
    int found = -1;
    words = 0;
    for (size_t c = 0; c < keys.size(); c++) {
        std::vector<std::string> key = Split(keys[c]);
        if (key.size() > words && KeyAt(w, at, key)) {
            found = (int)c;
            words = key.size();
        }
    }
    return found;
}

inline bool IsTelegramWord(const std::string& word) {
    return word.rfind("телеграм", 0) == 0 || word.rfind("телег", 0) == 0;
}

// "отправь маме сообщение: я скоро буду", "напиши Саше в телеграм, что я опаздываю", "передай папе ..."
inline bool IsMessageRequest(const std::vector<std::string>& w, const std::vector<std::string>& raw,
                             const std::vector<std::string>& contacts, Intent& in) {
    static const char* const verbs[] = {"отправь", "отправьте", "отправить", "напиши", "напишите", "написать",
                                        "передай", "передайте", "передать", "сообщи", "пошли", "скинь"};
    size_t verb = w.size();
    for (size_t i = 0; i < w.size(); i++) {
        if (InList(w[i], verbs, sizeof(verbs) / sizeof(verbs[0]))) {
            verb = i;
            break;
        }
    }
    if (verb == w.size()) {
        return false;
    }
    // the name comes soon after the verb: "напиши, пожалуйста, маме", "отправь сообщение маме"
    size_t end_of_name = 0;
    for (size_t i = verb + 1; i < w.size() && i <= verb + 4 && in.contact < 0; i++) {
        size_t words = 0;
        int found = FindKey(w, i, contacts, words);
        if (found >= 0) {
            in.contact = found;
            end_of_name = i + words;
        }
    }
    bool message_word = HasPrefix(w, "сообщени") || HasPrefix(w, "телеграм") || HasPrefix(w, "телег");
    if (in.contact < 0 && !message_word) {
        return false;  // "напиши стих про кота" is for the brain
    }
    in.kind = Kind::SendMessage;
    if (in.contact < 0) {
        return true;
    }
    // the text: the words after the name, without "сообщение", "в телеграм", "что" at its start
    // and "в телеграм" at its end
    static const char* const lead[] = {"сообщение", "сообщением", "смс", "текст", "что", "следующее"};
    size_t b = end_of_name, e = w.size();
    while (b < e) {
        if (InList(w[b], lead, sizeof(lead) / sizeof(lead[0])) || IsTelegramWord(w[b])) {
            b++;
        } else if ((w[b] == "в" || w[b] == "через" || w[b] == "по") && b + 1 < e && IsTelegramWord(w[b + 1])) {
            b += 2;
        } else {
            break;
        }
    }
    while (e > b && IsTelegramWord(w[e - 1])) {
        e--;
        if (e > b && (w[e - 1] == "в" || w[e - 1] == "через" || w[e - 1] == "по")) {
            e--;
        }
    }
    std::string text;
    for (size_t i = b; i < e; i++) {
        text += (text.empty() ? "" : " ") + (i < raw.size() ? raw[i] : w[i]);
    }
    in.label = Capitalize(text);
    return true;
}

// "запомни, Анна — это мама", "запомни Гио как крутой чувак"; "какие у тебя контакты", "кому ты можешь писать"
inline bool IsContactRequest(const std::vector<std::string>& w, const std::vector<std::string>& contacts,
                             Intent& in) {
    if ((HasPrefix(w, "контакт") && (Has(w, "покажи") || Has(w, "какие") || Has(w, "список") || Has(w, "назови") ||
                                     Has(w, "перечисли") || Has(w, "скажи") || Has(w, "есть") ||
                                     Has(w, "кто") || Has(w, "прочитай"))) ||
        (Has(w, "кому") && (HasPrefix(w, "пис") || HasPrefix(w, "отправ")))) {
        in.kind = Kind::ListContacts;
        return true;
    }
    size_t verb = w.size();
    for (size_t i = 0; i < w.size(); i++) {
        if (w[i] == "запомни" || w[i] == "запомните") {
            verb = i;
            break;
        }
    }
    if (verb == w.size() || contacts.empty()) {
        return false;
    }
    static const char* const separators[] = {"это", "как", "значит", "будет", "теперь"};
    size_t sep = w.size();
    for (size_t i = verb + 1; i < w.size(); i++) {
        if (InList(w[i], separators, sizeof(separators) / sizeof(separators[0]))) {
            sep = i;
            break;
        }
    }
    if (sep >= w.size() || sep == verb + 1) {
        return false;  // "запомни, что я люблю чай" is not for us
    }
    size_t left = verb + 1;
    while (left < sep && (w[left] == "что" || HasPrefix({w[left]}, "контакт"))) {
        left++;
    }
    size_t words = 0;
    int found = left < sep ? FindKey(w, left, contacts, words) : -1;
    if (found < 0 && sep - left > 3) {
        return false;
    }
    std::string alias;
    for (size_t i = sep + 1; i < w.size(); i++) {
        alias += (alias.empty() ? "" : " ") + w[i];
    }
    if (alias.empty() || (found < 0 && Split(alias).size() > 2)) {
        return false;  // a nickname is short; this is some other "запомни"
    }
    in.kind = Kind::SaveAlias;
    in.contact = found;
    in.label = alias;
    return true;
}

// "громкость 2", "поставь громкость на пять", "сделай громкость максимальной", "громче", "потише",
// "какая сейчас громкость". Level 0 = silence, 10 = the loudest.
inline bool IsVolumeRequest(const std::vector<std::string>& w, Intent& in) {
    bool word = HasPrefix(w, "громко");  // "громкость", and "громко" as Wit sometimes hears it
    bool louder = HasPrefix(w, "громче") || HasPrefix(w, "погромче") || HasPrefix(w, "увелич") ||
                  HasPrefix(w, "прибав") || HasPrefix(w, "повыс");
    bool quieter = HasPrefix(w, "тише") || HasPrefix(w, "потише") || HasPrefix(w, "уменьш") ||
                   HasPrefix(w, "убав") || HasPrefix(w, "пониз");
    if (!word && !((louder || quieter) && w.size() <= 4)) {
        return false;
    }
    if (word) {
        // a number after the word ("громкость на пять"), or before it ("пять громкость" is not said)
        for (size_t i = 0; i < w.size(); i++) {
            if (w[i].rfind("громко", 0) != 0) {
                continue;
            }
            for (size_t j = i + 1; j < w.size() && j <= i + 4; j++) {
                double v = 0;
                size_t used = 0;
                if (ParseNumber(w, j, v, used)) {
                    in.kind = Kind::SetVolume;
                    in.volume = v < 0 ? 0 : (v > 10 ? 10 : (int)(v + 0.5));
                    return true;
                }
            }
        }
        if (HasPrefix(w, "максимал") || Has(w, "максимум") || HasPrefix(w, "полн") || HasPrefix(w, "наибольш")) {
            in.kind = Kind::SetVolume;
            in.volume = 10;
            return true;
        }
        if (HasPrefix(w, "минимал") || Has(w, "минимум") || Has(w, "ноль") || Has(w, "нуль") || HasPrefix(w, "выключ")) {
            in.kind = Kind::SetVolume;
            in.volume = 0;
            return true;
        }
    }
    if (word && Has(w, "громко") && w.size() <= 3) {
        in.kind = Kind::SetVolume;  // a bare "громко" is "louder", misheard
        in.volume_step = 1;
        return true;
    }
    if (louder || quieter) {
        in.kind = Kind::SetVolume;
        in.volume_step = louder ? 1 : -1;
        return true;
    }
    // "какая сейчас громкость": show it; any other talk about volume is for the brain
    if (Has(w, "какая") || Has(w, "текущая") || Has(w, "сейчас") || Has(w, "покажи")) {
        in.kind = Kind::SetVolume;
        return true;
    }
    return false;
}

// The answer to "Отправить?"
inline bool IsYes(const std::string& text) {
    static const char* const yes[] = {"да", "давай", "отправь", "отправляй", "отправить", "отправляем", "ага",
                                      "угу", "конечно", "верно", "точно", "ок", "окей", "ok", "okay", "yes",
                                      "валяй", "можно", "посылай", "шли", "правильно", "именно"};
    static const char* const no[] = {"нет", "не", "неа", "отмена", "отмени", "стоп", "подожди", "погоди"};
    bool agreed = false;
    for (auto& x : Split(Normalize(text))) {
        if (InList(x, no, sizeof(no) / sizeof(no[0]))) {
            return false;
        }
        if (InList(x, yes, sizeof(yes) / sizeof(yes[0]))) {
            agreed = true;
        }
    }
    return agreed;
}

// "стоп", "хватит", "всё", "всё, спасибо", "не слушай", "больше вопросов нет": the conversation is over.
// Only when nothing else was said: "останови таймер" or "что значит слово стоп" are other requests.
inline bool IsStop(const std::string& text) {
    static const char* const stop[] = {"стоп", "stop", "стой", "хватит", "достаточно", "отбой", "замолчи", "молчи",
                                       "помолчи", "отключись", "выключись", "заканчивай", "закончили"};
    static const char* const filler[] = {"ну", "ладно", "спасибо", "пока", "пожалуйста", "да", "ок", "окей",
                                         "так", "теперь", "уже", "слушать", "говорить", "меня"};
    std::vector<std::string> w = StripNames(Split(Normalize(text)));
    if (w.empty() || w.size() > 6) {
        return false;
    }
    if (Has(w, "нет") && Has(w, "больше") && (Has(w, "вопросов") || Has(w, "вопроса"))) {
        return true;
    }
    if (Has(w, "не") && (Has(w, "слушай") || (Has(w, "надо") && Has(w, "слушать")))) {
        static const char* const rest[] = {"не", "слушай", "надо", "слушать", "меня", "больше", "пожалуйста", "все"};
        bool only = true;  // "не слушай музыку" is about something else
        for (auto& x : w) {
            only = only && InList(x, rest, sizeof(rest) / sizeof(rest[0]));
        }
        return only;
    }
    bool found = false;
    for (auto& x : w) {
        if (x == "все" || InList(x, stop, sizeof(stop) / sizeof(stop[0]))) {
            found = true;
        } else if (!InList(x, filler, sizeof(filler) / sizeof(filler[0]))) {
            return false;
        }
    }
    return found;
}

// ---- The entry point ----

// `contacts`: the names and nicknames of the people BMO may write to, in lower case (may be several words)
inline Intent Classify(const std::string& text, const tm& now, const std::vector<std::string>& contacts = {}) {
    Intent in;
    // lower-case words for matching, and the same words with their original case (for titles, notes)
    std::vector<std::string> all = Split(Normalize(text));
    std::vector<std::string> all_raw = Split(Normalize(text, false));
    std::vector<std::string> kept = StripNames(all);
    std::vector<std::string> w, raw;
    for (size_t i = 0, k = 0; i < all.size() && k < kept.size(); i++) {
        if (all[i] == kept[k]) {
            w.push_back(all[i]);
            raw.push_back(i < all_raw.size() ? all_raw[i] : all[i]);
            k++;
        }
    }
    if (w.empty()) {
        return in;
    }

    // messages first: their text may contain anything ("напиши маме: добавь событие ...")
    if (IsMessageRequest(w, raw, contacts, in) || IsContactRequest(w, contacts, in)) {
        return in;
    }

    // volume
    if (IsVolumeRequest(w, in)) {
        return in;
    }

    // calendar and notes (before the timers: "напомни за 3 часа" belongs to the event)
    if (IsCalendarRequest(w, raw, now, in)) {
        return in;
    }

    // будильники: "поставь будильник на 7 утра на завтра", "будильник по понедельникам в 8"
    if (HasPrefix(w, "будильник") || Has(w, "разбуди")) {
        static const char* const alarm_cancel[] = {"отмени", "отмена", "отменить", "убери", "удали",
                                                   "выключи", "отключи", "останови", "остановить"};
        bool cancel = false;
        for (auto& x : w) {
            if (InList(x, alarm_cancel, sizeof(alarm_cancel) / sizeof(alarm_cancel[0]))) {
                cancel = true;
            }
        }
        if (cancel) {
            in.kind = Kind::CancelAlarms;
            return in;
        }
        if (Has(w, "какие") || Has(w, "список") || Has(w, "покажи") || Has(w, "сколько")) {
            in.kind = Kind::ListAlarms;
            return in;
        }
        std::vector<bool> mask(w.size(), false);
        int wdmask = 0;
        static const char* const wd_stems[] = {"понедельник", "вторник", "сред", "четверг",
                                               "пятниц", "суббот", "воскресен"};
        for (size_t i = 0; i < w.size(); i++) {
            if (w[i] == "будням" || w[i] == "будней") {
                wdmask |= 0x1F;  // пн-пт
                mask[i] = true;
                if (i > 0 && w[i - 1] == "по") {
                    mask[i - 1] = true;
                }
                continue;
            }
            if (w[i] == "выходным" || w[i] == "выходных") {
                wdmask |= 0x60;  // сб-вс
                mask[i] = true;
                if (i > 0 && w[i - 1] == "по") {
                    mask[i - 1] = true;
                }
                continue;
            }
            if (w[i] == "ежедневно" || (w[i] == "каждый" && i + 1 < w.size() && w[i + 1] == "день")) {
                wdmask |= 0x7F;
                mask[i] = true;
                if (w[i] == "каждый") {
                    mask[i + 1] = true;
                }
                continue;
            }
            for (int d = 0; d < 7; d++) {
                if (w[i].rfind(wd_stems[d], 0) == 0) {
                    // повторяющийся: "по пятницам" / множественное "пятницам"; "в пятницу" — разовый (дата)
                    size_t slen = strlen(wd_stems[d]);
                    bool plural = w[i].size() > slen + 1 &&
                                  (w[i].compare(w[i].size() - 2, 2, "ам") == 0 ||
                                   w[i].compare(w[i].size() - 2, 2, "ям") == 0);
                    bool po = i > 0 && w[i - 1] == "по";
                    if (po || plural) {
                        wdmask |= 1 << d;
                        mask[i] = true;
                        if (po) {
                            mask[i - 1] = true;
                        }
                    }
                    break;
                }
            }
        }
        When when;
        ParseWhen(w, now, mask, when);
        if (!when.has_time) {
            in.kind = Kind::Reply;
            in.reply = "Скажи целиком, например: поставь будильник на семь утра.";
            return in;
        }
        in.kind = Kind::SetAlarm;
        in.when = when;
        in.weekdays = wdmask;
        return in;
    }

    // timers, reminders
    bool timer_word = HasPrefix(w, "таймер") || Has(w, "засеки");
    bool remind_word = HasPrefix(w, "напомн");  // напомни, напомню, напомнить ...
    if (timer_word || remind_word) {
        static const char* const cancel_words[] = {"отмени", "отмена", "отменить", "останови",
                                                   "остановить", "выключи", "сбрось", "убери",
                                                   "удали", "отключи"};
        bool cancel = false;
        for (auto& x : w) {
            if (InList(x, cancel_words, sizeof(cancel_words) / sizeof(cancel_words[0]))) {
                cancel = true;
            }
        }
        if (cancel) {
            in.kind = Kind::CancelTimers;
            return in;
        }
        double seconds = 0;
        std::vector<bool> mask;
        bool has_duration = ParseDuration(w, seconds, mask);
        if (has_duration && seconds >= 1 && seconds <= 86400) {
            in.seconds = (int)(seconds + 0.5);
            std::string label = remind_word ? ReminderLabel(w, mask) : "";
            if (!label.empty()) {
                in.kind = Kind::SetReminder;
                in.label = label;
            } else {
                in.kind = Kind::SetTimer;
            }
            return in;
        }
        if (has_duration) {
            in.kind = Kind::Reply;
            in.reply = "Я умею ставить таймер от одной секунды до суток.";
            return in;
        }
        if (timer_word && (Has(w, "осталось") || Has(w, "какие") || Has(w, "есть") || Has(w, "сколько"))) {
            in.kind = Kind::TimerStatus;
            return in;
        }
        in.kind = Kind::Reply;
        in.reply = remind_word ? "Скажи целиком, например: напомни через десять минут позвонить маме."
                               : "Скажи целиком, например: поставь таймер на пять минут.";
        return in;
    }

    // time and date
    bool want_time = false, want_date = false;
    if (IsTimeDateQuestion(w, want_time, want_date)) {
        in.kind = Kind::Reply;
        in.clock = want_time;
        if (want_date && want_time) {
            std::string d = DateText(now);
            d.pop_back();  // the final dot
            in.reply = d + ". " + TimeText(now);
        } else if (want_date) {
            in.reply = DateText(now);
        } else {
            in.reply = TimeText(now);
        }
        return in;
    }

    // calculator
    std::string reply;
    if (Calculate(w, reply)) {
        in.kind = Kind::Reply;
        in.reply = reply;
        return in;
    }

    // weather
    if (IsWeatherQuestion(w)) {
        static const char* const days[] = {"понедельник", "понедельника", "вторник", "вторника", "среду",
                                           "среда", "четверг", "четверга", "пятницу", "пятница",
                                           "субботу", "суббота", "воскресенье", "выходные", "неделю",
                                           "неделе"};
        static const char* const same_day[] = {"ближайшее", "ближайшие", "целом", "течение", "сегодня",
                                               "завтра", "послезавтра", "это", "этот", "данный", "данное"};
        for (size_t i = 0; i + 1 < w.size(); i++) {
            if (w[i] == "в" || w[i] == "во" || w[i] == "на") {
                const std::string& next = w[i + 1];
                if (InList(next, days, sizeof(days) / sizeof(days[0]))) {
                    in.kind = Kind::Reply;
                    in.reply = "Прогноз на другие дни недели я пока не умею, могу на сегодня, завтра и послезавтра.";
                    return in;
                }
                if (w[i] != "на" && !InList(next, same_day, sizeof(same_day) / sizeof(same_day[0])) &&
                    next != "улице" && next != "улицу") {
                    in.kind = Kind::Reply;
                    in.reply = "Погоду в других городах я пока не знаю, только там, где нахожусь.";
                    return in;
                }
            }
        }
        in.kind = Kind::Weather;
        in.seconds = Has(w, "послезавтра") ? 2 : (Has(w, "завтра") ? 1 : 0);
        return in;
    }
    return in;
}

}  // namespace bmo_local

#endif  // BMO_LOCAL_H
