#ifndef BMO_LANG_H
#define BMO_LANG_H

// BMO: языки меню / menu languages.
//
// Каждая строка таблицы — одна надпись: сначала русская (она же ключ), потом английская.
// В коде меню пишут T("Назад") — функция вернёт надпись на выбранном языке; если перевода нет,
// останется русская. Язык выбирают в «Система» -> «Язык», он хранится в памяти платы.
//
// How to add a language:
//   1. Add an id before kLangCount and its name to kNames (keep the same order).
//   2. Add one more text to the end of the rows of kText. A missing text is shown in Russian.
//   3. Keep %d, %s, %02d and \n as they are and in the same order. Keep the texts short: the screen
//      is 320 pixels wide.
//   4. The menu font has Latin (with accents), and Russian letters. For other alphabets make a new
//      bmo_font_20.c (the lv_font_conv command is at the top of that file).
// Only the menu is translated: BMO still listens and speaks in Russian.

#include <atomic>
#include <cstdint>
#include <cstring>

#include <nvs.h>

class BmoLang {
public:
    enum Id { kRussian = 0, kEnglish, kLangCount };

    // Название языка на нём самом (для пункта «Язык»)
    static const char* Name() {
        static constexpr const char* kNames[kLangCount] = {"Русский", "English"};
        return kNames[Current()];
    }

    static int Current() {
        int v = Cached().load();
        if (v < 0) {
            v = Load();
            Cached() = v;
        }
        return v;
    }

    // Следующий язык по кругу; выбор сразу сохраняется
    static void Next() {
        int v = (Current() + 1) % kLangCount;
        Cached() = v;
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READWRITE, &handle) == ESP_OK) {
            nvs_set_i8(handle, "lang", (int8_t)v);
            nvs_commit(handle);
            nvs_close(handle);
        }
    }

    // Надпись на выбранном языке (ключ — русский текст)
    __attribute__((format_arg(1))) static const char* Text(const char* ru) {
        const int lang = Current();
        if (lang == kRussian || ru == nullptr) {
            return ru;
        }
        for (const auto& row : kText) {
            if (strcmp(row[kRussian], ru) == 0) {
                return row[lang] != nullptr ? row[lang] : ru;
            }
        }
        return ru;
    }

private:
    static std::atomic<int>& Cached() {
        static std::atomic<int> value{-1};  // -1: ещё не читали из памяти
        return value;
    }

    static int Load() {
        int8_t value = kRussian;
        nvs_handle_t handle;
        if (nvs_open("bmo", NVS_READONLY, &handle) == ESP_OK) {
            if (nvs_get_i8(handle, "lang", &value) != ESP_OK) {
                value = kRussian;
            }
            nvs_close(handle);
        }
        return value >= 0 && value < kLangCount ? value : kRussian;
    }

    static constexpr const char* kText[][kLangCount] = {
        // ---- Подсказки внизу экрана / button hints ----
        {"выбор", "move"},
        {"менять", "change"},
        {"листать", "scroll"},
        {"ввод", "type"},
        {"отмена", "cancel"},
        {"назад", "back"},
        {"повторить", "retry"},
        {"выбрать", "select"},
        {"открыть", "open"},
        {"закрыть", "close"},
        {"войти", "open"},
        {"выход", "exit"},
        {"готово", "done"},
        {"дальше", "next"},
        {"удалить", "delete"},
        {"отправить", "send"},
        {"играть", "play"},
        {"стереть", "erase"},
        {"создать", "add"},
        {"отменить", "stop"},
        {"запустить", "start"},
        {"заново", "refresh"},
        {"пуск", "start"},
        {"стоп", "stop"},
        {"круг", "lap"},
        {"сброс", "reset"},
        {"минуты", "minutes"},
        // ---- Клавиатура / keyboard ----
        {"пробел", "space"},
        {"ОК", "OK"},
        // ---- Главный экран / home ----
        {"Меню", "Menu"},
        {"Общение", "Chat"},
        {"Время", "Time"},
        {"Игры", "Games"},
        {"Инфо", "Info"},
        {"Система", "System"},
        {"контакты, написать", "contacts, new message"},
        {"будильники, таймеры, секундомер", "alarms, timers, stopwatch"},
        {"динозавр, мухи, башни", "dinosaur, flies, towers"},
        {"погода, календарь, ответ", "weather, calendar, answer"},
        {"звук, экран, Wi-Fi, язык", "sound, screen, Wi-Fi, language"},
        // ---- Общение / chat ----
        {"Контакты", "Contacts"},
        {"Написать", "Write"},
        {"Прозвище", "Nickname"},
        {"Удалить", "Delete"},
        {"Сообщение", "Message"},
        {"Сообщение: кому?", "Message to..."},
        {"Телеграм", "Telegram"},
        {"Телеграм не подключён:\nнет токена бота.\nСистема > Ключи.",
         "Telegram is not set up:\nno bot token.\nSystem > Keys."},
        {"Контактов пока нет.\nПусть друзья откроют бота\nи нажмут Старт.",
         "No contacts yet.\nAsk friends to open your bot\nand press Start."},
        {"Контакт: ", "Contact: "},
        {"Прозвище: ", "Nickname: "},
        {"Запомнила.", "Saved."},
        {"Удалить ", "Delete "},
        {"Сообщение: ", "Message: "},
        {"\n\nОтправить?", "\n\nSend it?"},
        {"Отправить?", "Send it?"},
        {"Отправляю… подождите", "Sending… please wait"},
        {"Отправлено.", "Sent."},
        {"Не получилось отправить.", "Could not send it."},
        // ---- Время / time ----
        {"Будильники", "Alarms"},
        {"Будильник", "Alarm"},
        {"Новый будильник", "New alarm"},
        {"+ новый будильник", "+ new alarm"},
        {"Часы и будильники", "Clock and alarms"},
        {"Больше восьми будильников не помню.", "I can keep only eight alarms."},
        {"Ночные часы", "Night clock"},
        {"Ночные часы: %d%%", "Night clock: %d%%"},
        {"Яркость с 00 до 7:\n%d%%", "Brightness from 00 to 7:\n%d%%"},
        {"Статус: %s", "Status: %s"},
        {"Час: %02d", "Hour: %02d"},
        {"Минуты: %02d", "Minutes: %02d"},
        {"Дни:", "Days:"},
        {"Сохранить", "Save"},
        {"вкл", "on"},
        {"выкл", "off"},
        {"выкл ", "off "},
        {"разовый", "once"},
        {"пн", "Mo"},
        {"вт", "Tu"},
        {"ср", "We"},
        {"чт", "Th"},
        {"пт", "Fr"},
        {"сб", "Sa"},
        {"вс", "Su"},
        {"Таймеры", "Timers"},
        {"Таймер", "Timer"},
        {"Новый таймер", "New timer"},
        {"+ новый таймер", "+ new timer"},
        {"мин", "min"},
        {"вправо/влево +1, вверх/вниз +5", "right/left: 1, up/down: 5"},
        {"Отмена таймера", "Stop the timer"},
        {": осталось ", ": time left "},
        {".\n\nОтменить?", ".\n\nStop it?"},
        {"Слишком много таймеров, сначала отмени какие-нибудь.", "Too many timers. Stop one of them first."},
        {"Секундомер", "Stopwatch"},
        {"Круг %d", "Lap %d"},
        // ---- Игры / games ----
        {"Динозаврик", "Dinosaur"},
        {"Стрельба по мухам", "Fly shooter"},
        {"Защита базы", "Tower defense"},
        // ---- Инфо / info ----
        {"Погода", "Weather"},
        {"Календарь", "Calendar"},
        {"Последний ответ", "Last answer"},
        {"Статус", "Status"},
        {"Загружаю…", "Loading…"},
        {"Нет подключения к Wi-Fi.", "No Wi-Fi connection."},
        {"осадки %d%%", "precip. %d%%"},
        {"Сегодня", "Today"},
        {"Завтра", "Tomorrow"},
        {"Вс", "Sun"},
        {"Пн", "Mon"},
        {"Вт", "Tue"},
        {"Ср", "Wed"},
        {"Чт", "Thu"},
        {"Пт", "Fri"},
        {"Сб", "Sat"},
        {"ясно", "clear"},
        {"почти ясно", "mostly clear"},
        {"облачно", "cloudy"},
        {"пасмурно", "overcast"},
        {"туман", "fog"},
        {"морось", "drizzle"},
        {"лёд. морось", "icy drizzle"},
        {"дождь", "rain"},
        {"ливень", "heavy rain"},
        {"лёд. дождь", "icy rain"},
        {"снег", "snow"},
        {"снегопад", "heavy snow"},
        {"крупа", "snow grains"},
        {"гроза", "storm"},
        {"гроза, град", "storm, hail"},
        {"нет данных", "no data"},
        {"Не получилось узнать, где я нахожусь.", "I could not find out where I am."},
        {"Сервис погоды не отвечает.", "The weather service does not answer."},
        {"Непонятный ответ сервиса погоды.", "The weather service sent a strange answer."},
        {"Сервис погоды ответил что-то непонятное.", "The weather service sent a strange answer."},
        {"Google ещё не подключён.", "Google is not set up yet."},
        {"Не получилось связаться с Google.", "Could not reach Google."},
        {"На три дня вперёд событий нет.", "No events in the next three days."},
        {"весь день: ", "all day: "},
        {"Воскресенье", "Sunday"},
        {"Понедельник", "Monday"},
        {"Вторник", "Tuesday"},
        {"Среда", "Wednesday"},
        {"Четверг", "Thursday"},
        {"Пятница", "Friday"},
        {"Суббота", "Saturday"},
        {"янв", "Jan"},
        {"фев", "Feb"},
        {"мар", "Mar"},
        {"апр", "Apr"},
        {"мая", "May"},
        {"июн", "Jun"},
        {"июл", "Jul"},
        {"авг", "Aug"},
        {"сен", "Sep"},
        {"окт", "Oct"},
        {"ноя", "Nov"},
        {"дек", "Dec"},
        {"Пока нет ответов. Спроси что-нибудь у меня.", "No answers yet. Ask me something."},
        {"Время: %02d:%02d, %02d.%02d.%04d\n", "Time: %02d:%02d, %02d.%02d.%04d\n"},
        {"Сеть: ", "Network: "},
        {"Сеть: не подключена\n", "Network: not connected\n"},
        {"Сигнал: %d дБ\n", "Signal: %d dBm\n"},
        {"Память: %d КБ\n", "Free memory: %d KB\n"},
        {"Аптайм: %d ч %d мин\n", "Uptime: %d h %d min\n"},
        {"Батарея: %d%%%s\n", "Battery: %d%%%s\n"},
        {" (заряд)", " (charging)"},
        {" (разряд)", " (in use)"},
        {"Прошивка: %s %s", "Firmware: %s %s"},
        // ---- Система / system ----
        {"Громкость", "Volume"},
        {"Яркость", "Brightness"},
        {"Микрофон", "Microphone"},
        {"ВКЛ", "ON"},
        {"ВЫКЛ", "OFF"},
        {"нет", "none"},
        {"Отправка", "Sending"},
        {"сразу", "at once"},
        {"спросить", "ask first"},
        {"с чтением", "read aloud"},
        {"Язык / Lang", "Lang / Язык"},
        {"Ключи", "Keys"},
        {"Сброс", "Reset"},
        {"Настройки", "Settings"},
        {"Подтверждение отправки:", "Before sending a message:"},
        {"0 — отправлять сразу", "0 — send at once"},
        {"1 — спросить «Отправить?»", "1 — ask \"Send it?\""},
        {"2 — спросить и прочитать", "2 — ask and read it aloud"},
        {"Wi-Fi сейчас занят режимом настройки.\nСначала закончите настройку через портал.",
         "Wi-Fi is in setup mode now.\nFinish the setup on the hotspot page first."},
        {"Сканирование… подождите", "Scanning… please wait"},
        {"Сетей не нашла.\nПопробовать ещё раз?", "No networks found.\nTry again?"},
        {"Wi-Fi: выбери сеть", "Wi-Fi: pick a network"},
        {"Пароль: ", "Password: "},
        {"Подключение… подождите", "Connecting… please wait"},
        {"Подключено:\n", "Connected:\n"},
        {"Не удалось подключиться.\nПроверь пароль; плата продолжит\nпробовать сама.",
         "Could not connect.\nCheck the password; the board\nwill keep trying."},
        {"Нужен Wi-Fi.\nСначала подключи плату\nк сети (Система > Wi-Fi).",
         "Wi-Fi is needed.\nConnect the board first\n(System > Wi-Fi)."},
        {"Не удалось запустить страницу.\nПопробуй ещё раз.", "Could not start the page.\nTry again."},
        {"Открой в браузере\n(та же Wi-Fi сеть):\nhttp://", "Open in a browser\n(same Wi-Fi network):\nhttp://"},
        {"\n\nЗадано ключей: ", "\n\nKeys saved: "},
        {" из ", " of "},
        {"\nСОХРАНЕНО", "\nSAVED"},
        {"Удалит ВСЁ: ключи, токены,\nконтакты, историю, рекорды,\nбудильники и Wi-Fi.\nЭто нельзя отменить.",
         "Erases EVERYTHING: keys,\ncontacts, history, high scores,\nalarms and Wi-Fi.\nThis cannot be undone."},
        {"Точно стереть всё\nи перезагрузить BMO?", "Really erase everything\nand restart BMO?"},
        {"Стираю…", "Erasing…"},
        {"Не получилось стереть.\nПопробуй ещё раз.", "Could not erase it.\nTry again."},
        {"Готово. Перезагрузка…", "Done. Restarting…"},
    };
};

#endif  // BMO_LANG_H
