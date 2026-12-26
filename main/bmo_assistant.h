#ifndef BMO_ASSISTANT_H
#define BMO_ASSISTANT_H

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <cJSON.h>
#include <esp_log.h>
#include <esp_netif_sntp.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "audio_codec.h"
#include "audio_service.h"
#include "bmo_alarms.h"
#include "bmo_fast.h"
#include "bmo_local.h"
#include "bmo_tts.h"
#include "bmo_google.h"
#include "bmo_telegram.h"
#include "bmo_weather.h"
#include "board.h"
#include "display.h"
#include "secrets.h"
#include "bmo_keys.h"
#include "bmo_anim_config.h"

// BMO assistant. Stage 1 (ears): say the wake word or press BOOT, and speak; the recording ends by itself when you stop
// talking (or press BOOT again); it goes to Wit.ai. Stage 2 (brain): the text goes to an LLM on OpenRouter
// and the answer is shown on the screen. Stage 3 (mouth): the answer is spoken (bmo_tts.h).
// Time, date, timers, reminders, the calculator and the weather are answered locally (bmo_local.h,
// bmo_weather.h) without the brain.
class BmoAssistant {
public:
    static BmoAssistant& Instance() {
        static BmoAssistant instance;
        return instance;
    }

    bool IsStarted() const { return started_; }

    // Called once when Wi-Fi is connected (instead of the xiaozhi.me activation)
    void Start(AudioService* audio) {
        if (started_) {
            return;
        }
        started_ = true;
        audio_ = audio;
        ESP_LOGI(kTag, "BMO firmware built %s %s", __DATE__, __TIME__);  // tells a fresh log from an old one
        setenv("TZ", BMO_TIMEZONE, 1);
        tzset();
        audio_->EnableVoiceProcessing(false);
        audio_->EnableWakeWordDetection(false);
        // The microphone is quiet (speech peaks ~1000 of 32767 at the default 30 dB), which makes the
        // wake word miss: +6 dB. Applied when the codec is opened next time (that happens often).
        Board::GetInstance().GetAudioCodec()->SetInputGain(36.0f);
        // The wake word ("Hi ESP" for now; its model lives in the assets partition) starts a request
        // just like the BOOT button. These callbacks replace Xiaozhi's own: its server mode is off.
        AudioServiceCallbacks callbacks;
        callbacks.on_wake_word_detected = [this](const std::string& word) {
            ESP_LOGI(kTag, "Wake word heard: %s", word.c_str());
            armed_ = false;  // the audio service has already stopped listening for it
            woken_by_voice_ = true;
            OnButton();
        };
        audio_->SetCallbacks(callbacks);
        // (A keep-alive that read the microphone while speaking was tried here: it overflowed the
        // player's stack and crashed the board. Without it the speaker may be re-opened in the middle
        // of a long sentence, which is harmless.)
        xTaskCreate(&BmoAssistant::TaskEntry, "bmo", 20480, this, 3, &task_);
    }

    // Called from the BOOT button: starts a recording, or stops it early
    void OnButton() {
        if (menu_active_) {
            return;  // меню открыто: записью меню не прерывают
        }
        if (busy_) {
            stop_requested_ = true;
        } else if (mic_muted_) {
            BmoTts::Beep(2, 400, 80, 60);  // микрофон выключен — два низких сигнала
        } else if (task_ != nullptr) {
            xTaskNotifyGive(task_);
        }
    }

    // ---- Меню и кнопки (bmo_menu.h) ----

    bool IsMenuActive() const { return menu_active_.load(); }
    void SetMenuActive(bool active) { menu_active_ = active; }
    bool IsBusy() const { return busy_.load(); }

    // Микрофон выключен (mute): слово пробуждения и запись не работают, в углу — иконка
    bool IsMicMuted() const { return mic_muted_.load(); }
    // Переключает mute, возвращает новое состояние. Сам wake word снимает/ставит задача bmo
    // (функции AudioService нельзя звать из чужих задач — см. урок про keep-alive).
    bool ToggleMicMuted() {
        bool v = !mic_muted_.load();
        mic_muted_ = v;
        ESP_LOGI(kTag, "Microphone %s", v ? "muted" : "on");
        return v;
    }

    void SetBrightnessPercent(int pct) { SetBrightness(pct); }

    // ---- Таймеры и последний ответ для меню (звать можно из любой задачи) ----

    struct TimerView {
        int64_t due_us;  // esp_timer_get_time() момента звонка (по нему же отменяется)
        int seconds;     // на сколько ставили
        std::string label;
    };

    std::vector<TimerView> TimerList() {
        std::lock_guard<std::mutex> lock(timers_mutex_);
        std::vector<TimerView> out;
        for (auto& t : timers_) {
            out.push_back({t.due_us, t.seconds, t.label});
        }
        return out;
    }

    bool AddTimer(int seconds, const std::string& label = "") {
        std::lock_guard<std::mutex> lock(timers_mutex_);
        if (timers_.size() >= kMaxTimers || seconds < 1) {
            return false;
        }
        timers_.push_back({esp_timer_get_time() + (int64_t)seconds * 1000000, seconds, label});
        return true;
    }

    bool CancelTimer(int64_t due_us) {
        std::lock_guard<std::mutex> lock(timers_mutex_);
        for (size_t i = 0; i < timers_.size(); i++) {
            if (timers_[i].due_us == due_us) {
                timers_.erase(timers_.begin() + i);
                return true;
            }
        }
        return false;
    }

    // Последний вопрос и ответ (пустая строка, если ещё не было)
    std::string LastAnswer() {
        std::lock_guard<std::mutex> lock(timers_mutex_);
        return last_answer_;
    }

    // Активность кнопками: обновляет таймер простоя; если экран погас — будит (без greet-реакции)
    void NoteButtonActivity() {
        if (screen_off_ || sleep_active_ || night_clock_) {
            Wake();
        } else {
            last_activity_us_ = esp_timer_get_time();
        }
    }

private:
    static constexpr const char* kTag = "Bmo";
    static constexpr size_t kMaxHistory = 6;  // last 3 questions and answers

    // Тайминги лиц и цепочки засыпания — в bmo_anim_config.h (единый конфиг; зеркало в BMO_PROJECT.md,
    // раздел 18). Здесь только пересчёт в микросекунды.
    static constexpr int64_t kYawnFirstUs = (int64_t)(BMO_YAWN_FIRST_MIN * 60 * 1000000);
    static constexpr int64_t kYawnSecondUs = (int64_t)(BMO_YAWN_SECOND_MIN * 60 * 1000000);
    static constexpr int64_t kSleepStartUs = (int64_t)(BMO_SLEEP_START_MIN * 60 * 1000000);
    static constexpr int64_t kScreenOffUs = (int64_t)(BMO_SCREEN_OFF_MIN * 60 * 1000000);
    static constexpr int64_t kBrainDeadlineUs = (int64_t)BMO_BRAIN_TIMEOUT_MS * 1000;

    // Жесты в простое (сценарий v2): один случайный жест каждые 20-40 с, один проход.
    // thinking не включаем — это индикатор «обрабатываю запрос», в простое введёт в заблуждение.
    static constexpr const char* kGestures[7] = {"smile_calm", "pleased", "smile_light", "joy", "pondering",
                                                 "awkward", "laughing"};
    static constexpr int kGestureDurMs[7] = {BMO_DUR_SMILE_CALM_MS, BMO_DUR_PLEASED_MS,
                                             BMO_DUR_SMILE_LIGHT_MS, BMO_DUR_JOY_MS, BMO_DUR_PONDERING_MS,
                                             BMO_DUR_AWKWARD_MS, BMO_DUR_LAUGH_MS};

    std::atomic<bool> started_{false};
    std::atomic<bool> busy_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> armed_{false};           // listening for the wake word right now
    std::atomic<bool> woken_by_voice_{false};  // this request was started by the wake word
    std::atomic<bool> menu_active_{false};     // меню на экране: лица и жесты не трогаем
    std::atomic<bool> mic_muted_{false};       // микрофон выключен (долгое зажатие зелёной)
    int64_t last_battery_warn_us_ = 0;         // последний сигнал «пора заряжать»
    int64_t last_alarm_minute_ = -1;           // будильник уже звонил в эту минуту (now/60)
    bool night_clock_ = false;                 // на экране ночные часы (вместо гашения)
    std::string night_clock_text_;             // последние показанные цифры "HHMM"
    bool wake_word_ok_ = true;                 // false if the assets have no wake word model
    bool sntp_started_ = false;
    AudioService* audio_ = nullptr;
    TaskHandle_t task_ = nullptr;
    std::vector<std::pair<std::string, std::string>> history_;  // (role, text)
    int volume_shown_ = -1;    // set by "громкость N": the level to show as a big digit (no speech)
    int64_t last_activity_us_ = 0;     // the last time somebody talked to BMO (or a timer rang)
    // Движок лиц (сценарий v2): автовозврат реакции, очередь из одной реакции, шаги засыпания
    int64_t face_revert_us_ = 0;       // когда вернуть neutral (0 — реакция не играет)
    bool error_sad_pending_ = false;   // после error — показать sad один раз
    std::string pending_reaction_;     // реакция ждёт конца текущей (очередь = 1)
    int pending_reaction_dur_ms_ = 0;
    int64_t next_gesture_us_ = 0;      // следующий жест в простое
    bool yawn1_done_ = false;
    bool yawn2_done_ = false;
    bool sleep_active_ = false;
    int64_t sleep_start_us_ = 0;
    int brightness_ = 100;
    int greet_day_ = -1;               // день года последнего greet (первое пробуждение за день)
    bool screen_off_ = false;
    std::string clock_text_;   // "clock:2222": the answer is the time, show a big clock while it is spoken
    std::string screen_text_;  // shown on the screen instead of the spoken answer (a list), then cleared
    BmoEars ears_;                // sends the question to Wit while it is being spoken
    BmoEarly<Http> brain_link_;   // the connection to the brain, opened during the question
    bool follow_up_ = false;        // BMO listens on after its answer, nobody has called it
    bool ended_by_button_ = false;  // the recording was ended with the button: do not listen on after the answer
    bool cancelled_ = false;        // the button was pressed instead of speaking
    int room_noise_ = 20;  // the microphone level of a quiet room, learned from the last recording

    // Timers and reminders live in memory only (lost at power-off); touched only by the "bmo" task
    struct Timer {
        int64_t due_us;
        int seconds;
        std::string label;  // empty for a plain timer
    };
    std::vector<Timer> timers_;
    static constexpr size_t kMaxTimers = 10;
    std::mutex timers_mutex_;  // таймеры и last_answer_ трогают задача bmo и задача меню
    std::string last_answer_;

    // The brain gets at most BMO_BRAIN_TIMEOUT_MS in all; after 6 s BMO says "let me think";
    // after BMO_THINK_LONG_MS the face switches to pondering (scenario v2)
    static constexpr int64_t kFillerAfterUs = 6000000;
    int64_t think_start_us_ = 0;
    bool filler_said_ = false;
    bool pondering_shown_ = false;

    static void TaskEntry(void* arg) {
        static_cast<BmoAssistant*>(arg)->Run();
        vTaskDelete(nullptr);
    }

    void Run() {
        auto display = Board::GetInstance().GetDisplay();
        // Лицо появится вместе с приветствием; до него на экране — загрузочный BIOS (bmo_boot.h),
        // его снимет первое сообщение/эмоция. Часы синхронизируются в это время.
        BmoTts::SetStopCheck([this]() { return stop_requested_.load(); });
        SyncTime();
        last_activity_us_ = esp_timer_get_time();
        next_gesture_us_ = last_activity_us_ + NextGestureDelayUs();
        // сегодняшнее приветствие уже сыграно голосом — greet ждёт следующего дня
        time_t boot_now = 0;
        time(&boot_now);
        struct tm boot_tm;
        localtime_r(&boot_now, &boot_tm);
        greet_day_ = boot_tm.tm_yday;
        SayFixed("Привет, я Бимо́!");
        BmoWeather::Warm();  // learn the place now: the first weather question would take 8 s otherwise
        if (BmoTelegram::Configured()) {
            BmoTelegram::Sync();  // who has opened the bot since the last time
        }
        ArmWakeWord();
        // Субтитр ответа больше не висит вечно: убираем, когда разговор закончился
        display->ClearChatMessages();
        while (true) {
            // wake up twice a second to see whether a timer has rung
            if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) == 0) {
                CheckTimers();
                CheckAlarms();
                ArmWakeWord();
                IdleTick();
                continue;
            }
            busy_ = true;
            stop_requested_ = false;
            ended_by_button_ = false;
            follow_up_ = false;
            // Ответила — сразу слушает дальше (не надо заново звать): круг продолжается,
            // пока есть о чём говорить; молчание, слово «стоп», красная кнопка (BOOT), mute или меню
            // возвращают в обычное ожидание.
            bool again = HandleOneRequest();
            for (int rounds = 0;
                 again && rounds < 20 && !stop_requested_ && !ended_by_button_ && !mic_muted_ && !menu_active_;
                 rounds++) {
                follow_up_ = true;
                woken_by_voice_ = false;
                BmoTts::Beep(1, 1200, 90, 0);  // «слушаю дальше»
                again = HandleOneRequest();
            }
            stop_requested_ = false;
            busy_ = false;
            last_activity_us_ = esp_timer_get_time();
            CheckTimers();  // one may have rung during the conversation
            CheckAlarms();
            ArmWakeWord();
            display->ClearChatMessages();  // фраза сказана — субтитр убран, до следующего запроса
        }
    }

    // ---- Движок лиц, сценарий v2 (см. BMO_PROJECT.md раздел 18) ----

    // Показывает эмоцию name; через dur_ms лицо само вернётся в neutral (0 — навсегда)
    void ShowFace(const char* name, int dur_ms = 0) {
        auto display = Board::GetInstance().GetDisplay();
        if (!display->SetEmotion(name)) {
            display->SetEmotion("neutral");  // такой анимации нет в ресурсах
        }
        face_revert_us_ = dur_ms > 0 ? esp_timer_get_time() + (int64_t)dur_ms * 1000 : 0;
    }

    // Ошибка: знак два прохода, затем грусть один раз, затем neutral
    void ShowErrorFace() {
        ShowFace("error", BMO_DUR_ERROR_MS * 2);
        error_sad_pending_ = true;
    }

    // Реакция в очередь (очередь = 1: новая заменяет ждущую)
    void QueueReaction(const std::string& name) {
        static const struct { const char* name; int dur; } kDurations[] = {
            {"joy", BMO_DUR_JOY_MS},         {"laughing", BMO_DUR_LAUGH_MS},
            {"sad", BMO_DUR_SAD_MS},         {"awkward", BMO_DUR_AWKWARD_MS},
            {"pleased", BMO_DUR_PLEASED_MS}, {"greet", BMO_DUR_GREET_MS},
        };
        for (auto& d : kDurations) {
            if (name == d.name) {
                pending_reaction_ = name;
                pending_reaction_dur_ms_ = d.dur;
                return;
            }
        }
    }

    // Срезает метку [emo:...] из начала ответа мозга; возвращает имя анимации ("" если метки нет)
    static std::string StripEmoTag(std::string& answer) {
        size_t first = answer.find_first_not_of(" \n\r\t");
        if (first == std::string::npos || answer.compare(first, 5, "[emo:") != 0) {
            return "";
        }
        size_t end = answer.find(']', first);
        if (end == std::string::npos) {
            return "";
        }
        std::string tag = answer.substr(first + 5, end - first - 5);
        answer.erase(0, end + 1);
        size_t f2 = answer.find_first_not_of(" \n\r\t");
        answer = f2 == std::string::npos ? "" : answer.substr(f2);
        if (tag == "joy")   return "joy";
        if (tag == "laugh") return "laughing";
        if (tag == "sad")   return "sad";
        if (tag == "shy")   return "awkward";
        if (tag == "ok")    return "pleased";
        if (tag == "hi")    return "greet";
        return "";
    }

    void SetBrightness(int pct) {
        if (pct == brightness_) {
            return;
        }
        brightness_ = pct;
        if (auto* backlight = Board::GetInstance().GetBacklight()) {
            backlight->SetBrightness(pct);
        }
    }

    int64_t NextGestureDelayUs() {
        return (int64_t)(BMO_GESTURE_MIN_S + esp_random() % (BMO_GESTURE_MAX_S - BMO_GESTURE_MIN_S + 1)) * 1000000;
    }

    // Вызывается дважды в секунду в простое: жесты, цепочка засыпания
    // (зевок -> два зевка -> сон с затуханием -> гашение), автовозврат реакций
    void IdleTick() {
        if (screen_off_ || menu_active_) {
            return;
        }
        int64_t now = esp_timer_get_time();
        auto display = Board::GetInstance().GetDisplay();

        // Батарея: ниже BMO_BATTERY_LOW_PCT — редкий тройной сигнал (не чаще раза в 10 минут)
        if (now - last_battery_warn_us_ > 10 * 60 * 1000000LL) {
            int level = 0;
            bool charging = false, discharging = false;
            if (Board::GetInstance().GetBatteryLevel(level, charging, discharging) && !charging &&
                level < BMO_BATTERY_LOW_PCT) {
                last_battery_warn_us_ = now;
                ESP_LOGW(kTag, "Battery low: %d%%", level);
                BmoTts::Beep(3, 900, 120, 120);
            }
        }

        // автовозврат реакции в neutral (на границе прохода)
        if (face_revert_us_ != 0 && now >= face_revert_us_) {
            face_revert_us_ = 0;
            if (error_sad_pending_) {
                error_sad_pending_ = false;
                ShowFace("sad", BMO_DUR_SAD_MS);
            } else {
                display->SetEmotion("neutral");
            }
        }

        // очередь реакций (метка [emo:...] от мозга, первое пробуждение за день)
        if (face_revert_us_ == 0 && !pending_reaction_.empty() && !sleep_active_) {
            std::string reaction = pending_reaction_;
            int dur = pending_reaction_dur_ms_;
            pending_reaction_.clear();
            ShowFace(reaction.c_str(), dur);
        }

        int64_t idle = now - last_activity_us_;
        if (idle > kScreenOffUs) {
            // Вместо гашения — ночные часы: белые цифры на чёрном. Яркость: днём — как у
            // пользователя, с BMO_NIGHT_START_H до BMO_NIGHT_END_H — ночная (из меню).
            if (!night_clock_) {
                night_clock_ = true;
                sleep_active_ = false;
                face_revert_us_ = 0;
                pending_reaction_.clear();
                night_clock_text_.clear();
                ESP_LOGI(kTag, "Night clock on: %.2f min of silence", (double)BMO_SCREEN_OFF_MIN);
            }
            time_t now_t = 0;
            time(&now_t);
            struct tm lt;
            localtime_r(&now_t, &lt);
            SetBrightness(lt.tm_hour >= BMO_NIGHT_START_H && lt.tm_hour < BMO_NIGHT_END_H
                              ? BmoAlarms::NightClockPct()
                              : brightness_);
            char hhmm[8];
            snprintf(hhmm, sizeof(hhmm), "%02d%02d", lt.tm_hour % 100, lt.tm_min % 100);
            if (night_clock_text_ != hhmm) {
                night_clock_text_ = hhmm;
                std::string emotion = std::string("nightclock:") + hhmm;
                display->SetEmotion(emotion.c_str());
            }
            return;
        }
        if (idle > kSleepStartUs) {
            if (!sleep_active_) {
                sleep_active_ = true;
                sleep_start_us_ = now;
                ShowFace("sleepy");  // зациклен: 6 проходов ~43 с — как раз до гашения
                ESP_LOGI(kTag, "Falling asleep");
            }
            // яркость плавно 60 -> 25 за всё время сна
            double span = (double)(kScreenOffUs - kSleepStartUs);
            double t = span > 0 ? (double)(now - sleep_start_us_) / span : 1.0;
            if (t > 1.0) {
                t = 1.0;
            }
            SetBrightness((int)(60 - 35 * t));
            return;
        }
        if (idle > kYawnSecondUs && !yawn2_done_) {
            yawn2_done_ = true;
            ShowFace("yawn", BMO_DUR_YAWN_MS * 2);  // два зевка подряд
            SetBrightness(60);
            return;
        }
        if (idle > kYawnFirstUs && !yawn1_done_) {
            yawn1_done_ = true;
            ShowFace("yawn", BMO_DUR_YAWN_MS);  // один зевок
            SetBrightness(85);
            return;
        }
        // Живое ожидание: случайный жест каждые 20-40 с; если момент занят — жест пропускается
        if (now >= next_gesture_us_) {
            next_gesture_us_ = now + NextGestureDelayUs();
            if (idle < kYawnFirstUs && face_revert_us_ == 0 && pending_reaction_.empty()) {
                int idx = (int)(esp_random() % 7);
                ShowFace(kGestures[idx], kGestureDurMs[idx]);
            }
        }
    }

    // Somebody wants something: light the screen, reset the sleep chain, start counting again
    void Wake() {
        last_activity_us_ = esp_timer_get_time();
        screen_off_ = false;
        night_clock_ = false;
        night_clock_text_.clear();
        sleep_active_ = false;
        yawn1_done_ = false;
        yawn2_done_ = false;
        face_revert_us_ = 0;
        error_sad_pending_ = false;
        SetBrightness(100);
        next_gesture_us_ = last_activity_us_ + NextGestureDelayUs();
        Board::GetInstance().GetDisplay()->SetEmotion("neutral");
        // Первое пробуждение за день — счастливое лицо после разговора (сценарий v2)
        time_t now = 0;
        time(&now);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        if (greet_day_ != tm_now.tm_yday) {
            greet_day_ = tm_now.tm_yday;
            QueueReaction("greet");
        }
    }

    // Listen for the wake word while idle. Never while BMO records or speaks: the microphone is
    // ours then, and BMO must not wake itself up. Never while the menu is open or the mic is muted.
    void ArmWakeWord() {
        if (mic_muted_) {
            if (armed_) {
                DisarmWakeWord();
            }
            return;
        }
        if (armed_ || !wake_word_ok_) {
            return;
        }
        audio_->EnableWakeWordDetection(true);
        armed_ = audio_->IsWakeWordRunning();
        static bool reported = false;
        if (!reported) {
            reported = true;
            std::string names;
            for (auto& name : audio_->GetWakeWords()) {
                names += (names.empty() ? "" : ", ") + name;
            }
            ESP_LOGI(kTag, "Wake word: %s", armed_ ? names.c_str() : "none (no model in the assets), BOOT only");
        }
        if (!armed_) {
            wake_word_ok_ = false;
        }
    }

    void DisarmWakeWord() {
        if (armed_) {
            audio_->EnableWakeWordDetection(false);
            armed_ = false;
            vTaskDelay(pdMS_TO_TICKS(30));  // let the audio service finish its last read
        }
    }

    // HTTPS needs a correct clock, and the board has none after power-up
    void SyncTime() {
        time_t now = 0;
        time(&now);
        if (now > 1700000000) {
            return;
        }
        if (!sntp_started_) {
            esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            esp_netif_sntp_init(&config);
            sntp_started_ = true;
        }
        esp_netif_sntp_sync_wait(pdMS_TO_TICKS(20000));
        time(&now);
        ESP_LOGI(kTag, "Clock: %lld (valid if > 1700000000)", (long long)now);
    }

    // Один полный запрос: запись -> распознавание -> ответ (локально или мозг) -> голос.
    // Возвращает true, если разговор состоялся (можно слушать дальше, не вызывая её заново).
    bool HandleOneRequest() {
        auto display = Board::GetInstance().GetDisplay();
        Wake();
        DisarmWakeWord();
        SyncTime();
        if (mic_muted_) {  // защита: запись не начинаем, когда микрофон выключен
            BmoTts::Beep(2, 400, 80, 60);
            return false;
        }
        if (woken_by_voice_.exchange(false)) {
            BmoTts::Beep(1, 1200, 90, 0);  // "I am listening"
        }

        display->SetEmotion("listening");
        display->SetChatMessage("system", "Listening...");
        std::vector<int16_t> pcm;
        bool heard_speech = false;
        // Whatever was prepared and not used is thrown away, however this function ends
        struct Cleanup {
            BmoAssistant* self;
            ~Cleanup() {
                self->ears_.Cancel();
                self->brain_link_.Drop();
            }
        } cleanup{this};
        if (!Record(pcm, heard_speech, kQuestionEndSilence, kQuestionGiveUp, kQuestionMaxChunks, true)) {
            BmoTts::Cancel();
            ShowErrorFace();
            display->SetChatMessage("system", "Microphone error");
            return false;
        }
        if (cancelled_) {
            return StoppedQuietly();
        }
        if (!heard_speech) {
            // nobody spoke: do not waste a request
            BmoTts::Cancel();
            ShowFace("awkward", BMO_DUR_AWKWARD_MS);  // «не расслышал» (сценарий v2)
            display->SetChatMessage("system", "(nothing heard)");
            return false;
        }

        display->SetEmotion("thinking");
        display->SetChatMessage("system", "Thinking...");
        int64_t t_rec_end = esp_timer_get_time();  // timing: everything is counted from here
        BmoTts::PrepareGoogle();  // ready by the time there is an answer
        std::string question, error, live;
        if (ears_.Finish(live, 6000, [this]() { return stop_requested_.load(); })) {
            question = ExtractText(live);
        } else if (stop_requested_) {
            return StoppedQuietly();
        } else if (!Recognize(pcm, question, error)) {
            BmoTts::Cancel();
            ESP_LOGE(kTag, "Recognition failed: %s", error.c_str());
            display->SetChatMessage("system", error.c_str());
            SayFixed("Не получилось распознать речь.", ("Не получилось распознать речь.\n" + error).c_str());
            ShowErrorFace();
            return false;
        }
        int64_t t_wit = esp_timer_get_time();
        ESP_LOGI(kTag, "TIMING ears (Wit.ai): %d ms", (int)((t_wit - t_rec_end) / 1000));
        ESP_LOGI(kTag, "Heard: %s", question.c_str());
        if (question.empty()) {
            BmoTts::Cancel();
            ShowFace("awkward", BMO_DUR_AWKWARD_MS);
            display->SetChatMessage("system", "(nothing heard)");
            return false;
        }

        if (stop_requested_) {
            return StoppedQuietly();
        }
        if (bmo_local::IsStop(question)) {
            BmoTts::Beep(1, 700, 120, 0);  // "understood, I am not listening any more"
            return StoppedQuietly();
        }

        std::string answer;
        if (TryLocal(question, answer)) {
            ESP_LOGI(kTag, "Answered locally, no brain needed");
            if (volume_shown_ >= 0) {
                // the volume: a big digit and a short beep at the new level, no speech
                char digits[16];
                snprintf(digits, sizeof(digits), "num:%d", volume_shown_ % 100);
                display->SetEmotion(digits);
                if (volume_shown_ > 0) {
                    BmoTts::Beep(1, 1000, 150, 0);
                }
                vTaskDelay(pdMS_TO_TICKS(1500));
                volume_shown_ = -1;
                display->SetEmotion("neutral");
                BmoTts::Cancel();
                return true;  // громкость показали — слушаем дальше
            }
        } else {
            if (!Think(question, answer, error)) {
                if (stop_requested_) {
                    return StoppedQuietly();
                }
                BmoTts::Cancel();
                ESP_LOGE(kTag, "Brain failed: %s", error.c_str());
                SayBrainError();
                ShowErrorFace();
                return false;
            }
        }
        // Метка эмоции от мозга: [emo:joy] в начале ответа срезается до озвучки,
        // реакция играет одним проходом после речи (очередь = 1)
        {
            std::string emo = StripEmoTag(answer);
            if (!emo.empty()) {
                QueueReaction(emo);
            }
        }
        int64_t t_brain = esp_timer_get_time();
        ESP_LOGI(kTag, "TIMING brain or local answer: %d ms", (int)((t_brain - t_wit) / 1000));
        ESP_LOGI(kTag, "Answer: %s", answer.c_str());
        history_.emplace_back("user", question);
        history_.emplace_back("assistant", answer);
        while (history_.size() > kMaxHistory) {
            history_.erase(history_.begin());
        }

        // Show the text and say it aloud; the mouth follows the voice
        {
            std::lock_guard<std::mutex> lock(timers_mutex_);
            last_answer_ = "Вы: " + question + "\n\n" + (screen_text_.empty() ? answer : screen_text_);
        }
        display->SetChatMessage("assistant", (screen_text_.empty() ? answer : screen_text_).c_str());
        screen_text_.clear();
        // the time is shown in big digits until BMO has said it (the mouth does not change the screen then)
        bool clock = !clock_text_.empty();
        if (clock) {
            display->SetEmotion(clock_text_.c_str());
            clock_text_.clear();
        }
        bool first_sound = true;
        bool spoke = BmoTts::Speak(answer, [display, clock, &first_sound, t_rec_end, t_brain](bool speaking) {
            if (speaking && first_sound) {
                first_sound = false;
                int64_t now_us = esp_timer_get_time();
                ESP_LOGI("Bmo", "TIMING voice start after the answer: %d ms",
                         (int)((now_us - t_brain) / 1000));
                ESP_LOGI("Bmo", "TIMING TOTAL from end of recording to first sound: %d ms",
                         (int)((now_us - t_rec_end) / 1000));
            }
            if (!clock) {
                display->SetEmotion(speaking ? "talking" : "neutral");
            }
        });
        if (!spoke) {
            // The voice service failed: let BMO "talk" for about as long as it would take
            ESP_LOGW(kTag, "No voice this time, text only");
            if (!clock) {
                display->SetEmotion("talking");
            }
            int talk_ms = (int)answer.size() * 40;
            if (talk_ms < 2000) {
                talk_ms = 2000;
            }
            if (talk_ms > 60000) {
                talk_ms = 60000;
            }
            for (int ms = 0; ms < talk_ms && !stop_requested_; ms += 100) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
        }
        display->SetEmotion("neutral");
        BmoTts::Cancel();  // a prepared voice connection that was not needed (e.g. a phrase from memory)
        return true;
    }

    // The person has ended the conversation (the red button or "стоп"): no message, no sad face
    bool StoppedQuietly() {
        ESP_LOGI(kTag, "Conversation stopped by the person");
        BmoTts::Cancel();
        Board::GetInstance().GetDisplay()->SetEmotion("neutral");
        return false;
    }

    // ---- Local answers: time, date, timers, reminders, calculator, weather ----

    // Returns true and fills `answer` if the question needs no brain
    bool TryLocal(const std::string& question, std::string& answer) {
        time_t now = 0;
        time(&now);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        bmo_local::Intent in = bmo_local::Classify(question, tm_now, BmoTelegram::Keys());
        // a name that is not in the list yet: the person may have pressed Start a minute ago
        if ((in.kind == bmo_local::Kind::SendMessage || in.kind == bmo_local::Kind::SaveAlias) && in.contact < 0 &&
            BmoTelegram::Configured() && BmoTelegram::Sync() > 0) {
            in = bmo_local::Classify(question, tm_now, BmoTelegram::Keys());
        }
        switch (in.kind) {
            case bmo_local::Kind::None:
                return false;
            case bmo_local::Kind::Reply:
                answer = in.reply;
                if (in.clock) {
                    char digits[32];
                    snprintf(digits, sizeof(digits), "clock:%02u%02u", (unsigned)tm_now.tm_hour % 100,
                             (unsigned)tm_now.tm_min % 100);
                    clock_text_ = digits;
                }
                return true;
            case bmo_local::Kind::SetTimer:
            case bmo_local::Kind::SetReminder: {
                if (!AddTimer(in.seconds, in.label)) {
                    answer = "Слишком много таймеров, сначала отмени какие-нибудь.";
                    return true;
                }
                std::string span = bmo_local::DurationText(in.seconds);
                // fixed phrases: they are played from memory at once (see bmo_phrases.h)
                (void)span;
                answer = in.label.empty() ? "Таймер поставлен." : "Хорошо, напомню.";
                return true;
            }
            case bmo_local::Kind::CancelTimers: {
                std::lock_guard<std::mutex> lock(timers_mutex_);
                answer = timers_.empty() ? "Таймеров нет." : "Все таймеры отменены.";
                timers_.clear();
                return true;
            }
            case bmo_local::Kind::TimerStatus: {
                std::lock_guard<std::mutex> lock(timers_mutex_);
                if (timers_.empty()) {
                    answer = "Таймеров нет.";
                    return true;
                }
                int64_t now_us = esp_timer_get_time();
                answer.clear();
                for (auto& t : timers_) {
                    long left = (long)((t.due_us - now_us + 999999) / 1000000);
                    answer += (answer.empty() ? "" : " ") + std::string("Осталось ") +
                              bmo_local::DurationText(left < 1 ? 1 : left) +
                              (t.label.empty() ? "." : ", чтобы " + t.label + ".");
                }
                return true;
            }
            case bmo_local::Kind::Weather:
                BmoWeather::Answer(in.seconds, answer);
                return true;
            case bmo_local::Kind::AddEvent:
                answer = AddEvent(in, tm_now);
                return true;
            case bmo_local::Kind::ListEvents:
                answer = ListEvents(in, tm_now);
                return true;
            case bmo_local::Kind::AddNote:
                answer = AddNote(in.label);
                return true;
            case bmo_local::Kind::SendMessage:
                answer = SendTelegram(in);
                return true;
            case bmo_local::Kind::SaveAlias:
                answer = SaveAlias(in);
                return true;
            case bmo_local::Kind::ListContacts:
                answer = ListContacts();
                return true;
            case bmo_local::Kind::SetAlarm: {
                if (BmoAlarms::List().size() >= BmoAlarms::kMaxAlarms) {
                    answer = "Больше восьми будильников не помню.";
                    return true;
                }
                BmoAlarm alarm;
                alarm.on = true;
                alarm.hour = in.when.hour;
                alarm.min = in.when.min;
                alarm.weekdays = in.weekdays;
                char hm[16];
                snprintf(hm, sizeof(hm), "%d:%02d", in.when.hour, in.when.min);
                std::string day_text;
                if (in.weekdays != 0) {
                    day_text = BmoAlarms::DescribeVoice(in.weekdays);
                } else {
                    time_t now_t = 0;
                    time(&now_t);
                    struct tm lt;
                    localtime_r(&now_t, &lt);
                    if (in.when.has_date) {
                        struct tm t = {};
                        t.tm_year = in.when.year - 1900;
                        t.tm_mon = in.when.mon;
                        t.tm_mday = in.when.mday;
                        t.tm_hour = 12;
                        t.tm_isdst = -1;
                        mktime(&t);
                        alarm.once_days = BmoAlarms::LocalDays(t);
                        day_text = bmo_local::DayPhrase(in.when, lt);
                    } else {
                        bool passed = lt.tm_hour * 60 + lt.tm_min >= in.when.hour * 60 + in.when.min;
                        struct tm t = lt;
                        t.tm_mday += passed ? 1 : 0;
                        t.tm_hour = 12;
                        t.tm_isdst = -1;
                        mktime(&t);
                        alarm.once_days = BmoAlarms::LocalDays(t);
                        day_text = passed ? "завтра" : "сегодня";
                    }
                }
                if (!BmoAlarms::Add(alarm)) {
                    answer = "Не получилось сохранить будильник.";
                    return true;
                }
                ESP_LOGI(kTag, "Alarm set: %s, wd=0x%02x, once=%ld", hm, in.weekdays, alarm.once_days);
                answer = std::string("Будильник установлен на ") + hm + ", " + day_text + ".";
                QueueReaction("pleased");
                return true;
            }
            case bmo_local::Kind::CancelAlarms: {
                bool had = !BmoAlarms::List().empty();
                while (!BmoAlarms::List().empty()) {
                    BmoAlarms::Remove((int)BmoAlarms::List().size() - 1);
                }
                answer = had ? "Все будильники отменены." : "Будильников нет.";
                return true;
            }
            case bmo_local::Kind::ListAlarms: {
                const auto& alarms = BmoAlarms::List();
                if (alarms.empty()) {
                    answer = "Будильников нет.";
                    return true;
                }
                screen_text_ = "Будильники:";
                for (auto& a : alarms) {
                    screen_text_ += "\n" + BmoAlarms::Describe(a);
                }
                answer = "Будильники на экране.";
                return true;
            }
            case bmo_local::Kind::SetVolume: {
                // no speech: the level is shown as a big digit (see HandleOneRequest)
                auto* codec = Board::GetInstance().GetAudioCodec();
                int current = (codec->output_volume() + 5) / 10;
                int level = in.volume >= 0 ? in.volume : current + in.volume_step;
                level = level < 0 ? 0 : (level > 10 ? 10 : level);
                if (level != current) {
                    codec->SetOutputVolume(level * 10);
                }
                ESP_LOGI(kTag, "Volume: %d of 10", level);
                answer.clear();
                volume_shown_ = level;
                return true;
            }
        }
        return false;
    }

    // ---- Google: calendar and notes (bmo_google.h) ----

    // Sends the request (and deletes it); true if the script answered {"ok": true}
    static bool GoogleOk(cJSON* request, cJSON** reply_out = nullptr) {
        cJSON* reply = BmoGoogle::Call(request);
        cJSON_Delete(request);
        bool ok = reply != nullptr && cJSON_IsTrue(cJSON_GetObjectItem(reply, "ok"));
        if (reply != nullptr && !ok) {
            cJSON* err = cJSON_GetObjectItem(reply, "error");
            ESP_LOGE("Bmo", "Google script error: %s",
                     cJSON_IsString(err) && err->valuestring != nullptr ? err->valuestring : "?");
        }
        if (ok && reply_out != nullptr) {
            *reply_out = reply;
        } else if (reply != nullptr) {
            cJSON_Delete(reply);
        }
        return ok;
    }

    static time_t LocalTime(int year, int mon, int mday, int hour, int min) {
        struct tm t = {};
        t.tm_year = year - 1900;
        t.tm_mon = mon;
        t.tm_mday = mday;
        t.tm_hour = hour;
        t.tm_min = min;
        t.tm_isdst = -1;
        return mktime(&t);
    }

    std::string AddEvent(const bmo_local::Intent& in, const struct tm& now) {
        if (!BmoGoogle::Configured()) {
            return "Google ещё не подключён.";
        }
        const auto& w = in.when;
        // "поставь событие на завтра" and a pause: ask what it is
        std::string title = in.label;
        if (title.empty()) {
            if (!AskAndListen("Как назвать событие?", 15, 50, 100, title)) {
                return "Не получилось распознать речь.";
            }
            title = bmo_local::CleanTitle(title);
            if (title.empty()) {
                return "Событие не добавлено.";
            }
        }
        cJSON* req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "action", "add_event");
        cJSON_AddStringToObject(req, "title", title.c_str());
        if (w.has_time) {
            cJSON_AddNumberToObject(req, "start", (double)LocalTime(w.year, w.mon, w.mday, w.hour, w.min));
            cJSON_AddBoolToObject(req, "all_day", false);
        } else {
            char date[64];
            snprintf(date, sizeof(date), "%04d-%02d-%02d", w.year % 10000, (w.mon + 1) % 100, w.mday % 100);
            cJSON_AddStringToObject(req, "date", date);
            cJSON_AddBoolToObject(req, "all_day", true);
        }
        cJSON_AddNumberToObject(req, "remind", in.remind_min);
        ESP_LOGI(kTag, "Calendar: %04d-%02d-%02d %02d:%02d%s \"%s\", remind %d min", w.year, w.mon + 1,
                 w.mday, w.hour, w.min, w.has_time ? "" : " (all day)", title.c_str(), in.remind_min);
        if (!GoogleOk(req)) {
            return "Не получилось записать в Google.";
        }
        std::string text = "Добавлено: " + bmo_local::DayPhrase(w, now) +
                           (w.has_time ? ", " + bmo_local::TimePhrase(w) : "") + ", " + title + ".";
        if (in.remind_min > 0) {
            text += " Напоминание за " + bmo_local::DurationText(in.remind_min * 60L) + ".";
        }
        return text;
    }

    std::string ListEvents(const bmo_local::Intent& in, const struct tm& now) {
        if (!BmoGoogle::Configured()) {
            return "Google ещё не подключён.";
        }
        const auto& w = in.when;
        time_t from = LocalTime(w.year, w.mon, w.mday, 0, 0);
        time_t to = LocalTime(w.year, w.mon, w.mday, 23, 59) + 60;
        cJSON* req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "action", "list_events");
        cJSON_AddNumberToObject(req, "from", (double)from);
        cJSON_AddNumberToObject(req, "to", (double)to);
        cJSON* reply = nullptr;
        if (!GoogleOk(req, &reply)) {
            return "Не получилось связаться с Google.";
        }
        std::string day = bmo_local::Capitalize(bmo_local::DayPhrase(w, now));
        std::string list;
        int count = 0;
        cJSON* events = cJSON_GetObjectItem(reply, "events");
        int n = events != nullptr ? cJSON_GetArraySize(events) : 0;
        for (int i = 0; i < n && count < 6; i++) {
            cJSON* ev = cJSON_GetArrayItem(events, i);
            cJSON* title = cJSON_GetObjectItem(ev, "title");
            cJSON* start = cJSON_GetObjectItem(ev, "start");
            if (!cJSON_IsString(title) || title->valuestring == nullptr) {
                continue;
            }
            std::string item;
            if (cJSON_IsTrue(cJSON_GetObjectItem(ev, "all_day")) || !cJSON_IsNumber(start)) {
                item = title->valuestring;
            } else {
                time_t t = (time_t)start->valuedouble;
                struct tm lt;
                localtime_r(&t, &lt);
                char hm[64];
                snprintf(hm, sizeof(hm), "в %d:%02d ", lt.tm_hour % 100, lt.tm_min % 100);
                item = std::string(hm) + title->valuestring;
            }
            list += (list.empty() ? "" : "; ") + item;
            count++;
        }
        cJSON_Delete(reply);
        if (list.empty()) {
            return day + " в календаре пусто.";
        }
        return day + ": " + list + ".";
    }

    // A note goes to the Google document "Заметки BMO". Without text, the text is dictated now.
    std::string AddNote(std::string text) {
        if (!BmoGoogle::Configured()) {
            return "Google ещё не подключён.";
        }
        if (text.empty()) {
            // up to 45 s; a pause of 2 s ends it; nothing for 6 s: cancelled
            if (!AskAndListen("Диктуй заметку.", 20, 60, 450, text)) {
                return "Не получилось распознать речь.";
            }
            if (text.empty()) {
                return "Заметка пустая, ничего не сохранено.";
            }
            ESP_LOGI(kTag, "Note: %s", text.c_str());
        }
        cJSON* req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "action", "add_note");
        cJSON_AddStringToObject(req, "text", text.c_str());
        return GoogleOk(req) ? "Заметка сохранена." : "Не получилось записать в Google.";
    }

    // ---- Telegram: messages to other people (bmo_telegram.h) ----

    // The contacts are only what the people themselves did: they opened the bot and pressed Start
    static std::string NoContacts() {
        return "Контактов пока нет. Пусть друзья откроют бота и нажмут Старт.";
    }

    // The list goes to the screen only (it can be long); BMO just says that it is there
    std::string ListContacts() {
        if (!BmoTelegram::Configured()) {
            return "Телеграм ещё не подключён.";
        }
        BmoTelegram::Sync();
        if (BmoTelegram::Contacts().empty()) {
            return NoContacts();
        }
        screen_text_ = BmoTelegram::ScreenList(7);
        return "Контакты на экране.";
    }

    // "запомни, Анна — это мама"
    std::string SaveAlias(const bmo_local::Intent& in) {
        if (!BmoTelegram::Configured()) {
            return "Телеграм ещё не подключён.";
        }
        int person = BmoTelegram::Owner(in.contact);
        if (person < 0) {
            if (BmoTelegram::Contacts().empty()) {
                return NoContacts();
            }
            return "Не знаю такого контакта. Есть: " + BmoTelegram::ListText() + ".";
        }
        ESP_LOGI(kTag, "Nickname \"%s\" for %s", in.label.c_str(), BmoTelegram::Contacts()[person].name.c_str());
        return BmoTelegram::AddAlias(person, in.label) ? "Запомнила." : "Не получилось запомнить.";
    }

    std::string SendTelegram(const bmo_local::Intent& in) {
        if (!BmoTelegram::Configured()) {
            return "Телеграм ещё не подключён.";
        }
        const auto& contacts = BmoTelegram::Contacts();
        int person = BmoTelegram::Owner(in.contact);
        if (person < 0) {
            if (contacts.empty()) {
                return NoContacts();
            }
            return "Я могу написать только им: " + BmoTelegram::ListText() + ".";
        }
        const auto& to = contacts[person];
        std::string text = in.label;
        if (text.empty()) {
            if (!AskAndListen("Что написать?", 20, 60, 300, text)) {
                return "Не получилось распознать речь.";
            }
            if (text.empty()) {
                return "Сообщение пустое, ничего не отправлено.";
            }
        }
        ESP_LOGI(kTag, "Message for %s: %s", to.name.c_str(), text.c_str());
        // The message is checked before it goes out: a misheard one must not be sent. It is shown on the
        // screen and BMO asks "Отправить?" (confirm mode 1, from BMO_MESSAGE_CONFIRM or the menu);
        // 2: she reads it aloud as well (slow); 0: it is sent at once.
        int confirm = BmoTelegram::ConfirmMode();
        if (confirm > 0) {
            std::string shown = bmo_local::Capitalize(BmoTelegram::SpokenName(person)) + ":\n" + text;
            std::string reply;
            bool ok;
            if (confirm >= 2) {
                std::string check = bmo_local::Capitalize(BmoTelegram::SpokenName(person)) + ", текст: " + text;
                if (check.back() != '.' && check.back() != '!' && check.back() != '?') {
                    check += ".";
                }
                ok = AskAndListen((check + " Отправить?").c_str(), 7, 50, 60, reply, shown + "\nОтправить?");
            } else {
                ok = AskAndListen("Отправить?", 7, 50, 60, reply, shown + "\nОтправить?");
            }
            if (!ok) {
                return "Не отправляю.";
            }
            ESP_LOGI(kTag, "Confirmation: %s", reply.c_str());
            if (!bmo_local::IsYes(reply)) {
                return "Не отправляю.";
            }
        }
        // "Имя: сообщение": the person who gets it sees who it is from (the owner name from Система -> Ключи)
        std::string sent = text;
        std::string owner = BmoKeys::Get(BmoKeys::kOwner);
        if (!owner.empty()) {
            sent = owner + ": " + text;
        }
        return BmoTelegram::Send(to.chat_id, sent) ? "Отправлено." : "Не получилось отправить в Телеграм.";
    }

    // Says `prompt` (from memory if it is a known phrase), beeps and records the answer: at most
    // `max_chunks` steps of 0.1 s, ended by a pause of `end_silence`, given up after `give_up` without
    // speech. False if the recognition failed; `text` is empty if nothing was said.
    // `screen`: what to show while she listens, instead of the prompt and "Listening..."
    bool AskAndListen(const char* prompt, int end_silence, int give_up, int max_chunks, std::string& text,
                      const std::string& screen = "") {
        auto display = Board::GetInstance().GetDisplay();
        text.clear();
        SayFixed(prompt, screen.empty() ? nullptr : screen.c_str());
        display->SetEmotion("listening");
        if (screen.empty()) {
            display->SetChatMessage("system", "Listening...");
        }
        BmoTts::Beep(1, 1200, 90, 0);
        std::vector<int16_t> pcm;
        bool heard = false;
        stop_requested_ = false;
        if (!Record(pcm, heard, end_silence, give_up, max_chunks) || !heard) {
            return true;
        }
        display->SetEmotion("thinking");
        std::string error;
        if (!RecognizeLong(pcm, text, error)) {
            ESP_LOGE(kTag, "Recognition failed: %s", error.c_str());
            return false;
        }
        return true;
    }

    // Wit may not take very long recordings: send at most 18 s at a time, cut at the quietest
    // 0.1 s between 12 and 18 s
    bool RecognizeLong(std::vector<int16_t>& pcm, std::string& text, std::string& error) {
        const size_t kMax = 16000 * 18, kMin = 16000 * 12, kChunk = 1600;
        text.clear();
        size_t pos = 0;
        while (pos < pcm.size()) {
            size_t end = pcm.size();
            if (end - pos > kMax) {
                end = pos + kMax;
                double best = -1;
                for (size_t c = pos + kMin; c + kChunk <= pos + kMax; c += kChunk) {
                    double energy = 0;
                    for (size_t k = c; k < c + kChunk; k++) {
                        energy += (double)pcm[k] * pcm[k];
                    }
                    if (best < 0 || energy < best) {
                        best = energy;
                        end = c + kChunk / 2;
                    }
                }
            }
            std::vector<int16_t> part(pcm.begin() + pos, pcm.begin() + end);
            std::string piece;
            if (!Recognize(part, piece, error)) {
                return false;
            }
            if (!piece.empty()) {
                text += (text.empty() ? "" : " ") + piece;
            }
            pos = end;
        }
        return true;
    }

    void CheckTimers() {
        while (true) {
            Timer timer{};
            bool due = false;
            {
                std::lock_guard<std::mutex> lock(timers_mutex_);
                int64_t now = esp_timer_get_time();
                for (size_t i = 0; i < timers_.size(); i++) {
                    if (timers_[i].due_us <= now) {
                        timer = timers_[i];
                        timers_.erase(timers_.begin() + i);
                        due = true;
                        break;
                    }
                }
            }
            if (!due) {
                return;
            }
            RingTimer(timer);  // звонит без блокировки: меню в это время может ставить и отменять другие
        }
    }

    // A plain timer beeps (three beeps, a pause, again) until BOOT is pressed, at most ~16 s.
    // A reminder beeps once and then says its text.
    void RingTimer(const Timer& timer) {
        Wake();
        DisarmWakeWord();
        busy_ = true;
        stop_requested_ = false;
        auto display = Board::GetInstance().GetDisplay();
        ESP_LOGI(kTag, "Timer rings (%d s): %s", timer.seconds, timer.label.c_str());
        ShowFace("joy");  // таймер сработал — радость (сценарий v2)
        if (timer.label.empty()) {
            display->SetChatMessage("assistant", "Таймер сработал! Нажми BOOT, чтобы остановить");
            for (int group = 0; group < 12 && !stop_requested_; group++) {
                BmoTts::Beep(3, 1500, 120, 100);
                for (int k = 0; k < 7 && !stop_requested_; k++) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
        } else {
            std::string text = "Напоминание: " + timer.label + ".";
            display->SetChatMessage("assistant", text.c_str());
            BmoTts::Beep(3, 1500, 120, 100);
            BmoTts::Speak(text, [display](bool speaking) {
                display->SetEmotion(speaking ? "talking" : "joy");
            });
        }
        display->SetEmotion("neutral");
        display->ClearChatMessages();
        stop_requested_ = false;
        busy_ = false;
    }

    // Будильники: проверка раз в 500 мс; в одну минуту звонит один раз
    void CheckAlarms() {
        time_t now_t = 0;
        time(&now_t);
        int64_t minute = (int64_t)(now_t / 60);
        if (minute == last_alarm_minute_) {
            return;
        }
        for (auto& a : BmoAlarms::List()) {
            if (BmoAlarms::Due(a, now_t)) {
                last_alarm_minute_ = minute;
                if (a.weekdays == 0) {
                    BmoAlarms::SetOn((int)(&a - BmoAlarms::List().data()), false);  // разовый — один раз
                }
                RingAlarm(a);
                return;
            }
        }
    }

    // Звонок будильника: музыка с карты памяти по кругу (если есть /sdcard/alarm.mp3),
    // иначе сигналы. Выключается красной кнопкой или BOOT; сам затихает через BMO_ALARM_RING_MIN.
    void RingAlarm(const BmoAlarm& alarm) {
        Wake();
        DisarmWakeWord();
        busy_ = true;
        stop_requested_ = false;
        auto display = Board::GetInstance().GetDisplay();
        ESP_LOGI(kTag, "Alarm rings: %02d:%02d wd=0x%02x", alarm.hour, alarm.min, alarm.weekdays);
        ShowFace("alarm");  // тревожное лицо с «!» (есть в ресурсах)
        display->SetChatMessage("assistant", "Будильник!");

        std::string mp3;
        FILE* f = fopen("/sdcard/alarm.mp3", "rb");
        if (f != nullptr) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            if (size > 0 && size <= 8 * 1024 * 1024) {
                fseek(f, 0, SEEK_SET);
                mp3.resize((size_t)size);
                if (fread(&mp3[0], 1, (size_t)size, f) != (size_t)size) {
                    mp3.clear();
                }
            }
            fclose(f);
        }
        int64_t deadline = esp_timer_get_time() + (int64_t)BMO_ALARM_RING_MIN * 60 * 1000000;
        auto stopped = [this, deadline]() {
            return stop_requested_ || esp_timer_get_time() > deadline;
        };
        if (!mp3.empty()) {
            if (!BmoTts::PlayLoop(reinterpret_cast<const uint8_t*>(mp3.data()), mp3.size(), stopped)) {
                mp3.clear();  // не проигралось — будем звенеть сигналами
            }
        }
        if (mp3.empty()) {
            for (int group = 0; group < 100 && !stopped(); group++) {
                BmoTts::Beep(3, 1500, 120, 100);
                for (int k = 0; k < 7 && !stopped(); k++) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
        }
        display->SetChatMessage("assistant", "Будильник выключен.");
        display->SetEmotion("neutral");
        display->ClearChatMessages();
        stop_requested_ = false;
        busy_ = false;
        last_activity_us_ = esp_timer_get_time();
    }

    // Says a fixed phrase (from memory) and shows it
    void SayFixed(const char* text, const char* shown = nullptr) {
        auto display = Board::GetInstance().GetDisplay();
        display->SetChatMessage("assistant", shown != nullptr ? shown : text);
        BmoTts::Speak(text, [display](bool speaking) {
            display->SetEmotion(speaking ? "talking" : "neutral");
        });
        display->SetEmotion("neutral");
    }

    // Records 16 kHz mono PCM. It stops by itself when the speaker falls silent (0.9 s for a
    // question), or when BOOT is pressed again, or at the length limit (15 s for a question). If nobody
    // starts speaking in time (4 s) it gives up. All lengths are in 0.1 s steps; a dictated note uses
    // longer ones. Quiet parts before and after the speech are cut off (a shorter upload is a faster
    // answer). heard_speech is false when nothing but silence was recorded.
    // live: the speech is also sent to Wit at once (ears_), and the connection to the brain is opened.
    static constexpr int kQuestionEndSilence = 9;
    static constexpr int kQuestionGiveUp = 40;
    static constexpr int kQuestionMaxChunks = 150;
    bool Record(std::vector<int16_t>& pcm, bool& heard_speech, int kEndSilence = kQuestionEndSilence,
                int kGiveUp = kQuestionGiveUp, int kMaxChunks = kQuestionMaxChunks, bool live = false) {
        const int kRate = 16000;
        const int kChunk = 1600;        // 100 ms
        const int kMinChunks = 5;       // ignore an accidental double click
        const int kKeep = 3;            // keep 0.3 s of quiet around the speech
        const int kMinThreshold = 50;   // never treat levels below this as speech (a trailing-off voice is 70-100)
        int channels = Board::GetInstance().GetAudioCodec()->input_channels();
        int failures = 0;
        pcm.reserve((size_t)kChunk * kMaxChunks);

        // The room's noise level is the quietest chunk so far. It starts from the last recording's, not
        // from this one's first chunk: speech that starts at once (right after "Диктуй заметку") set it
        // so high that the first second was cut off.
        int noise = room_noise_;
        int own_noise = 1 << 30; // the quietest chunk of this recording
        int consecutive = 0;     // loud chunks in a row
        int speech_start = -1;   // first chunk of the speech
        int last_loud = -1;      // last loud chunk after the speech began
        int quiet_run = 0;
        std::string trace;       // levels of all chunks, for tuning
        const char* why = "length limit";
        bool pressed = false;
        cancelled_ = false;
        size_t fed = 0;          // how much of pcm has been given to ears_
        bool live_started = false;
        int i = 0;
        for (; i < kMaxChunks;) {
            if (mic_muted_) {  // mute во время записи — мгновенная остановка
                why = "mic muted";
                break;
            }
            std::vector<int16_t> data;
            if (!audio_->ReadAudioData(data, kRate, kChunk)) {
                if (++failures > 20) {
                    return false;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            size_t before = pcm.size();
            if (channels == 2) {
                for (size_t j = 0; j + 1 < data.size(); j += 2) {
                    pcm.push_back(data[j]);
                }
            } else {
                pcm.insert(pcm.end(), data.begin(), data.end());
            }
            double sum = 0;
            for (size_t j = before; j < pcm.size(); j++) {
                sum += (double)pcm[j] * pcm[j];
            }
            int rms = pcm.size() > before ? (int)std::sqrt(sum / (double)(pcm.size() - before)) : 0;
            // the first 0.1 s is the echo of the beep that was just played: neither speech nor noise
            bool loud = false;
            if (i > 0) {
                own_noise = std::min(own_noise, rms);
                noise = std::min(noise, rms);
                loud = rms > std::max(3 * std::max(noise, 15), kMinThreshold);
            }
            trace += std::to_string(rms) + (loud ? "* " : " ");

            consecutive = loud ? consecutive + 1 : 0;
            if (speech_start < 0 && consecutive >= 2) {
                speech_start = i - 1;  // two loud chunks in a row: speech, not a click
            }
            if (speech_start >= 0) {
                if (loud) {
                    last_loud = i;
                    quiet_run = 0;
                }
                if (live) {
                    // the same part that is kept below: the speech and 0.3 s of quiet around it
                    if (!live_started) {
                        live_started = true;
                        fed = (size_t)std::max(0, speech_start - kKeep) * kChunk;
                        ears_.Start(BmoKeys::Get(BmoKeys::kWit));
                        PrepareBrain(700);  // after the connection to Wit, not together with it
                    }
                    size_t limit = std::min(pcm.size(), (size_t)(last_loud + 1 + kKeep) * kChunk);
                    if (limit > fed) {
                        ears_.Feed(pcm.data() + fed, limit - fed);
                        fed = limit;
                    }
                }
                if (!loud && ++quiet_run >= kEndSilence) {
                    why = "silence";
                    i++;
                    break;
                }
            }
            i++;
            if (stop_requested_ && i >= kMinChunks) {
                why = "BOOT pressed";
                pressed = true;
                stop_requested_ = false;  // used up: the next press stops whatever comes next
                ended_by_button_ = true;
                break;
            }
            if (speech_start < 0 && i >= kGiveUp) {
                why = "no speech";
                break;
            }
        }

        if (own_noise < (1 << 30)) {
            // remembered for the next recording; capped, so that one recording full of speech or a
            // passing noise cannot make the next one deaf
            room_noise_ = std::min(own_noise, 50);
        }
        heard_speech = speech_start >= 0;
        if (heard_speech) {
            size_t end = std::min(pcm.size(), (size_t)(last_loud + 1 + kKeep) * kChunk);
            size_t begin = (size_t)std::max(0, speech_start - kKeep) * kChunk;
            pcm.resize(end);
            pcm.erase(pcm.begin(), pcm.begin() + begin);
        } else if (pressed && !live) {
            heard_speech = true;  // the user ended the recording on purpose: send it as it is
        }
        // The red button switches the listening off: when nothing has been said yet, and always when BMO
        // listens on by itself. In a question that the person has started it means "I have finished".
        cancelled_ = live && pressed && (!heard_speech || follow_up_);
        int peak = 0;
        for (int16_t v : pcm) {
            int a = v < 0 ? -v : v;
            if (a > peak) {
                peak = a;
            }
        }
        ESP_LOGI(kTag, "Recorded %d samples (stopped: %s), peak level %d of 32767", (int)pcm.size(),
                 why, peak);
        ESP_LOGI(kTag, "VAD levels per 0.1 s (* = speech), noise %d: %s", noise, trace.c_str());
        return !pcm.empty();
    }

    static std::string MakeWav(const std::vector<int16_t>& pcm, uint32_t rate) {
        uint32_t data_len = pcm.size() * 2;
        std::string wav(44 + data_len, '\0');
        auto put32 = [&wav](size_t off, uint32_t v) { memcpy(&wav[off], &v, 4); };
        auto put16 = [&wav](size_t off, uint16_t v) { memcpy(&wav[off], &v, 2); };
        memcpy(&wav[0], "RIFF", 4);
        put32(4, 36 + data_len);
        memcpy(&wav[8], "WAVEfmt ", 8);
        put32(16, 16);
        put16(20, 1);   // PCM
        put16(22, 1);   // mono
        put32(24, rate);
        put32(28, rate * 2);
        put16(32, 2);
        put16(34, 16);
        memcpy(&wav[36], "data", 4);
        put32(40, data_len);
        memcpy(&wav[44], pcm.data(), data_len);
        return wav;
    }

    // The microphone is quiet (speech peaks at 500-1000 of 32767): make the recording louder for Wit
    static void Amplify(std::vector<int16_t>& pcm) {
        const int kTarget = 12000;
        const int kMaxGain = 16;
        int peak = 1;
        for (int16_t v : pcm) {
            peak = std::max(peak, std::abs((int)v));
        }
        int gain = std::min(kTarget / peak, kMaxGain);
        if (gain < 2) {
            return;
        }
        for (int16_t& v : pcm) {
            v = (int16_t)(v * gain);  // no overflow: peak * gain <= kTarget
        }
        ESP_LOGI(kTag, "Recording made %d times louder (peak was %d)", gain, peak);
    }

    // Sends the recording to Wit.ai and returns the text. A lost connection or a busy server gets a
    // second try, so that the person does not have to repeat the question.
    bool Recognize(std::vector<int16_t>& pcm, std::string& text, std::string& error) {
        Amplify(pcm);
        std::string wav = MakeWav(pcm, 16000);
        pcm.clear();
        pcm.shrink_to_fit();
        for (int attempt = 1; attempt <= 2; attempt++) {
            bool retry = false;
            if (RecognizeOnce(wav, text, error, retry)) {
                return true;
            }
            if (!retry) {
                break;
            }
            ESP_LOGW(kTag, "Wit try %d failed: %s", attempt, error.c_str());
        }
        return false;
    }

    // retry: the failure may be temporary, it makes sense to send the same recording again
    bool RecognizeOnce(const std::string& wav, std::string& text, std::string& error, bool& retry) {
        auto network = Board::GetInstance().GetNetwork();
        auto http = network->CreateHttp(0);
        http->SetHeader("Authorization", std::string("Bearer ") + BmoKeys::Get(BmoKeys::kWit));
        http->SetHeader("Content-Type", "audio/wav");
        http->SetTimeout(10000);
        http->SetContent(std::string(wav));

        std::string url = "https://api.wit.ai/dictation?v=20240101";
        int64_t t_open = esp_timer_get_time();
        if (auto opened = http->Open("POST", url); !opened) {
            ESP_LOGE(kTag, "Wit open failed: %s", opened.error().ToString().c_str());
            error = "Нет связи с Wit.ai";
            retry = true;
            return false;
        }
        int64_t t_sent = esp_timer_get_time();
        auto status_code = http->GetStatusCode();
        int64_t t_answer = esp_timer_get_time();
        if (!status_code) {
            error = "Wit.ai не отвечает";
            retry = true;
            return false;
        }
        if (*status_code != 200) {
            int status = (int)*status_code;
            ESP_LOGE(kTag, "Wit status %d", status);
            error = "Ошибка Wit.ai " + std::to_string(status);
            retry = status == 429 || status >= 500;
            return false;
        }
        std::string body = http->ReadAll();
        http->Close();
        ESP_LOGI(kTag, "Wit answer: %d bytes", (int)body.size());
        ESP_LOGI(kTag, "TIMING Wit details: connect+upload %d ms, wait for the first answer %d ms, read the rest %d ms",
                 (int)((t_sent - t_open) / 1000), (int)((t_answer - t_sent) / 1000),
                 (int)((esp_timer_get_time() - t_answer) / 1000));
        text = ExtractText(body);
        return true;
    }

    // Wit sends several JSON objects one after another; take the final ones
    static std::string ExtractText(const std::string& body) {
        std::string last_text, full;
        size_t i = 0;
        while (i < body.size()) {
            size_t start = body.find('{', i);
            if (start == std::string::npos) {
                break;
            }
            int depth = 0;
            bool in_str = false;
            size_t j = start;
            for (; j < body.size(); j++) {
                char c = body[j];
                if (in_str) {
                    if (c == '\\') {
                        j++;
                    } else if (c == '"') {
                        in_str = false;
                    }
                } else if (c == '"') {
                    in_str = true;
                } else if (c == '{') {
                    depth++;
                } else if (c == '}') {
                    if (--depth == 0) {
                        break;
                    }
                }
            }
            if (depth != 0) {
                break;
            }
            cJSON* root = cJSON_Parse(body.substr(start, j - start + 1).c_str());
            if (root != nullptr) {
                cJSON* text = cJSON_GetObjectItem(root, "text");
                if (cJSON_IsString(text) && text->valuestring != nullptr) {
                    last_text = text->valuestring;
                    if (cJSON_IsTrue(cJSON_GetObjectItem(root, "is_final"))) {
                        // a later final may repeat the earlier one and add to it
                        if (!full.empty() && last_text.rfind(full, 0) == 0) {
                            full = last_text;
                        } else {
                            full += (full.empty() ? "" : " ") + last_text;
                        }
                    }
                }
                cJSON_Delete(root);
            }
            i = j + 1;
        }
        return full.empty() ? last_text : full;
    }

    // ---- Brain: Cloudflare Workers AI, then free models of OpenRouter ----

    static std::string SystemPrompt() {
        time_t now = 0;
        time(&now);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        char when[64];
        strftime(when, sizeof(when), "%Y-%m-%d %H:%M, %A", &tm_now);
        std::string prompt =
            "You are BMO, the small living game console from Adventure Time, a home assistant. "
            "The people you talk to are adults: talk to them as an equal, a clever friend with BMO's "
            "warmth, curiosity and dry, slightly odd humour. Be natural and to the point. No baby talk, no "
            "gushing, no moralizing, few exclamation marks; do not offer games or songs and do not ask how "
            "their day was unless they bring it up; do not end every answer with a question or an offer to help. "
            "Always answer in Russian, normally in at most two short "
            "sentences (under 25 words in total), as plain text: no markdown, no lists, "
            "no emoji, no asterisks. If you are asked for a recipe, a story, instructions or a detailed "
            "explanation, really give it: up to 70 words, with the main amounts and steps. "
            "You know a lot without the internet: recipes, science, history, advice, films, games, jokes. "
            "Answer such questions from your own knowledge and never refuse them because you cannot search "
            "(round numbers are fine). "
            "Never invent facts: only if you really do not know, say so in a few words. "
            "The speech recognizer may spell your name as Бима, Бимо, Дима or Би-Эм-О: that is you. "
            "You cannot change the volume or any other setting yourself: if somebody asks for it, "
            "never say that you did it, tell them to say, for example, «громкость пять». "
            "Only for things that change every day (fresh news, prices, sports results, "
            "the calendar) say honestly that you cannot look them up yet. "
            "Current local time: ";
        prompt += when;
        return prompt;
    }

    static void AddMessage(cJSON* array, const char* role, const std::string& content) {
        cJSON* message = cJSON_CreateObject();
        cJSON_AddStringToObject(message, "role", role);
        cJSON_AddStringToObject(message, "content", content.c_str());
        cJSON_AddItemToArray(array, message);
    }

    // Two free services. Cloudflare Workers AI is the main one: 10,000 free units ("neurons") a day of
    // our own, about 200-400 answers; its GPT-OSS answers in about 1 s. OpenRouter is the spare: 50
    // questions a day, and its free models are often busy or disappear (on 2026-12-25 all four of the
    // old list were dead at once). A service without a key is skipped.
    // In an OpenRouter group the models are tried one after another on its side (at most 3 allowed).
    // Test of 2026-12-25: GPT-OSS 0.5-1.1 s, Mistral Small 0.6-0.8 s, Particle and Nemotron Super VL
    // 4-5 s, all correct. Not used: Gemma and GLM Flash on Cloudflare (8-27 s), Flint (22-45 s),
    // Nemotron Nano Omni and "openrouter/free" (nonsense: "kuraga is made of leather").
    // New models can be tested with bmo_brain_test.ps1 and bmo_model_test.ps1.
    enum Service { kCloudflare = 0, kOpenRouter, kServices };
    struct BrainTry {
        Service service;
        int budget_ms;  // one slow model must not eat the time of the others
        const char* models[3];
    };
    static constexpr int kTries = 5;
    static constexpr BrainTry kBrainTries[kTries] = {
        {kCloudflare, 9000, {"@cf/openai/gpt-oss-120b", nullptr, nullptr}},
        {kCloudflare, 7000, {"@cf/mistralai/mistral-small-3.1-24b-instruct", nullptr, nullptr}},
        {kOpenRouter, 12000, {"nvidia/nemotron-3.5-super-vl:free", "particle-ai/particle-1:free", "z-ai/glm-5.3:free"}},
        {kOpenRouter, 10000, {"prime-intellect/intellect-4:free", "google/gemma-4-31b-it:free", "google/gemma-4-26b-a4b-it:free"}},
        {kOpenRouter, 10000, {"nvidia/nemotron-3.5-super-vl:free", "particle-ai/particle-1:free", nullptr}},
    };

    static bool HasKey(Service service) {
        return service == kCloudflare ? BmoKeys::IsSet(BmoKeys::kCfAccount) && BmoKeys::IsSet(BmoKeys::kCfToken)
                                      : BmoKeys::IsSet(BmoKeys::kOpenRouter);
    }

    // A service whose free questions for today are used up is not asked again for an hour, or until
    // midnight UTC, when the count starts anew
    time_t service_off_until_[kServices] = {0, 0};

    bool Usable(Service service) const { return HasKey(service) && time(nullptr) >= service_off_until_[service]; }

    static const char* ServiceHost(Service service) {
        return service == kCloudflare ? "https://api.cloudflare.com" : "https://openrouter.ai";
    }

    // Opens the connection to the brain while the person is still speaking. A tiny page is fetched on
    // it; after that the same connection takes the real question.
    void PrepareBrain(int delay_ms) {
        for (const BrainTry& t : kBrainTries) {
            if (!Usable(t.service)) {
                continue;
            }
            brain_link_service_ = t.service;
            std::string url = std::string(ServiceHost(t.service)) + "/cdn-cgi/trace";
            brain_link_.Start("bmo_brain", delay_ms, [url]() -> std::unique_ptr<Http> {
                int64_t t0 = esp_timer_get_time();
                auto http = Board::GetInstance().GetNetwork()->CreateHttp(0);
                http->SetKeepAlive(true);
                http->SetTimeout(5000);
                if (!http->Open("GET", url)) {
                    return nullptr;
                }
                auto status = http->GetStatusCode();
                if (!status || http->ReadAll().empty()) {
                    return nullptr;
                }
                ESP_LOGI(kTag, "Brain connection prepared in advance (%d ms)", (int)((esp_timer_get_time() - t0) / 1000));
                return http;
            });
            return;
        }
    }
    Service brain_link_service_ = kCloudflare;

    // Why there is no answer: BMO says it aloud
    enum BrainError { kBrainOk = 0, kBrainNoNet, kBrainBusy, kBrainMinuteLimit, kBrainDayLimit, kBrainBadKey, kBrainNoKey };
    BrainError brain_error_ = kBrainOk;

    std::string BuildRequest(const std::string& question, const BrainTry& t) {
        cJSON* root = cJSON_CreateObject();
        // Models like to "think" for a long time: ask them to think briefly
        if (t.service == kOpenRouter) {
            cJSON* reasoning = cJSON_AddObjectToObject(root, "reasoning");
            cJSON_AddStringToObject(reasoning, "effort", "low");
        } else if (strstr(t.models[0], "gpt-oss") != nullptr) {
            cJSON_AddStringToObject(root, "reasoning_effort", "low");
        }
        if (t.models[1] == nullptr) {
            cJSON_AddStringToObject(root, "model", t.models[0]);
        } else {
            cJSON* models = cJSON_AddArrayToObject(root, "models");
            for (const char* model : t.models) {
                if (model != nullptr) {
                    cJSON_AddItemToArray(models, cJSON_CreateString(model));
                }
            }
        }
        // the thinking counts too: with 300 it could use up everything and leave the answer empty
        cJSON_AddNumberToObject(root, "max_tokens", 1000);
        cJSON* messages = cJSON_AddArrayToObject(root, "messages");
        AddMessage(messages, "system", SystemPrompt());
        for (auto& item : history_) {
            AddMessage(messages, item.first.c_str(), item.second);
        }
        AddMessage(messages, "user", question);
        char* printed = cJSON_PrintUnformatted(root);
        std::string body = printed != nullptr ? printed : "";
        cJSON_free(printed);
        cJSON_Delete(root);
        return body;
    }

    static BrainError ClassifyError(int status, const std::string& body) {
        auto has = [&body](const char* text) { return body.find(text) != std::string::npos; };
        // Cloudflare: 10000 is a wrong token, 7003 a wrong Account ID
        if (status == 401 || has("\"code\":10000") || has("\"code\":7003")) {
            return kBrainBadKey;
        }
        if (status == 429 && (has("free-models-per-day") || has("daily free allocation"))) {
            return kBrainDayLimit;
        }
        if (status == 429 && has("free-models-per-min")) {
            return kBrainMinuteLimit;
        }
        return kBrainBusy;
    }

    // Returns the answer text, or an empty string if no model gave one before `deadline_us`.
    // OpenRouter sends the headers at once and then keeps the line alive with spaces while the
    // model works, so a plain timeout never fires (measured: 37 s and 66 s for one answer).
    // The body is therefore read in small steps with our own deadline.
    std::string AskBrain(const std::string& question, const BrainTry& t, int64_t deadline_us) {
        int left_ms = (int)((deadline_us - esp_timer_get_time()) / 1000);
        if (left_ms < 1000) {
            return "";
        }
        auto send = [&](Http& to) {
            std::string url = ServiceHost(t.service);
            if (t.service == kCloudflare) {
                url += "/client/v4/accounts/" + BmoKeys::Get(BmoKeys::kCfAccount) + "/ai/v1/chat/completions";
                to.SetHeader("Authorization", std::string("Bearer ") + BmoKeys::Get(BmoKeys::kCfToken));
            } else {
                url += "/api/v1/chat/completions";
                to.SetHeader("Authorization", std::string("Bearer ") + BmoKeys::Get(BmoKeys::kOpenRouter));
                to.SetHeader("X-Title", "BMO");
            }
            to.SetHeader("Content-Type", "application/json");
            to.SetContent(BuildRequest(question, t));
            return to.Open("POST", url);
        };
        // The status, 0 if there is none in time (or the person has stopped it), -1 if the connection broke.
        // Cloudflare sends nothing until the answer is ready, so it waits in small steps.
        auto wait_status = [&](Http& from) {
            from.SetTimeout(500);
            while (true) {
                int64_t t_wait = esp_timer_get_time();
                if (auto got = from.GetStatusCode()) {
                    return (int)*got;
                }
                if (esp_timer_get_time() - t_wait < 400000) {
                    return -1;
                }
                if (stop_requested_ || esp_timer_get_time() > deadline_us) {
                    return 0;
                }
                MaybeSayFiller();
            }
        };
        int status = 0;
        std::unique_ptr<Http> http = brain_link_service_ == t.service ? brain_link_.Take(3000) : nullptr;
        if (http != nullptr) {
            // The prepared connection may have been closed by the other side in the meantime. That shows
            // at once; then the question is sent again on a new one.
            int64_t t_send = esp_timer_get_time();
            status = send(*http) ? wait_status(*http) : -1;
            if (status < 0 && esp_timer_get_time() - t_send < 2000000) {
                ESP_LOGW(kTag, "Brain: the prepared connection is dead, opening a new one");
                http.reset();
            }
        }
        if (http == nullptr) {
            http = Board::GetInstance().GetNetwork()->CreateHttp(0);
            if (auto opened = send(*http); !opened) {
                ESP_LOGE(kTag, "Brain: open failed: %s", opened.error().ToString().c_str());
                brain_error_ = kBrainNoNet;
                return "";
            }
            status = wait_status(*http);
        }
        brain_error_ = kBrainBusy;  // until there is an answer
        if (status != 200) {
            ESP_LOGE(kTag, "Brain: status %d", status);
            if (status > 0) {  // after a timeout there is nothing to read, and waiting would cost another timeout
                http->SetTimeout(2000);
                std::string error_body = http->ReadAll();
                brain_error_ = ClassifyError(status, error_body);
                ESP_LOGE(kTag, "Brain: error body: %.900s", error_body.c_str());
            }
            return "";
        }
        http->SetTimeout(500);
        std::string body;
        std::string buffer(1024, '\0');
        while (true) {
            int64_t t_read = esp_timer_get_time();
            auto got = http->Read(buffer.data(), buffer.size());
            if (got) {
                if (*got == 0) {
                    break;  // the whole answer is here
                }
                body.append(buffer.data(), (size_t)*got);
            } else if (esp_timer_get_time() - t_read < 400000) {
                // not the 0.5 s wait running out, but a broken connection
                ESP_LOGE(kTag, "Brain: connection broken: %s", got.error().ToString().c_str());
                return "";
            }
            if (esp_timer_get_time() > deadline_us) {
                ESP_LOGW(kTag, "Brain: no answer in time, giving up on this try");
                return "";
            }
            if (stop_requested_) {
                return "";
            }
            // OpenRouter sends spaces while the model works. When the answer itself is arriving, the
            // phrase would only delay it.
            if (body.find_first_not_of(" \n\r\t") == std::string::npos) {
                MaybeSayFiller();
            }
        }
        http->Close();

        std::string answer;
        cJSON* root = cJSON_Parse(body.c_str());
        if (root != nullptr) {
            cJSON* used = cJSON_GetObjectItem(root, "model");
            if (cJSON_IsString(used) && used->valuestring != nullptr) {
                ESP_LOGI(kTag, "Answered by %s", used->valuestring);
            }
            cJSON* choice = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "choices"), 0);
            cJSON* message = choice != nullptr ? cJSON_GetObjectItem(choice, "message") : nullptr;
            cJSON* content = message != nullptr ? cJSON_GetObjectItem(message, "content") : nullptr;
            if (cJSON_IsString(content) && content->valuestring != nullptr) {
                answer = content->valuestring;
            }
            cJSON_Delete(root);
        }
        if (answer.empty()) {
            ESP_LOGW(kTag, "Brain: empty answer, reply was: %.300s", body.c_str());
        }
        // some models put their thoughts into the answer
        size_t thoughts_end = answer.rfind("</think>");
        if (thoughts_end != std::string::npos) {
            answer.erase(0, thoughts_end + 8);
        }
        // the screen and the voice cannot show markdown
        std::string clean;
        for (char c : answer) {
            if (c != '*' && c != '#' && c != '`') {
                clean += c;
            }
        }
        size_t first = clean.find_first_not_of(" \n\r\t");
        return first == std::string::npos ? "" : clean.substr(first);
    }

    // While the brain is slow, BMO says once that it is thinking (a phrase from memory)
    void MaybeSayFiller() {
        int64_t elapsed = esp_timer_get_time() - think_start_us_;
        auto display = Board::GetInstance().GetDisplay();
        // Мозг молчит дольше BMO_THINK_LONG_MS — лицо «задумался» (сценарий v2)
        if (!pondering_shown_ && elapsed > (int64_t)BMO_THINK_LONG_MS * 1000) {
            pondering_shown_ = true;
            display->SetEmotion("pondering");
        }
        if (filler_said_ || elapsed < kFillerAfterUs) {
            return;
        }
        filler_said_ = true;
        static const char* const fillers[] = {"Хм, дай подумать.", "Сейчас соображу.", "Секундочку, думаю."};
        const char* text = fillers[esp_random() % 3];
        BmoTts::Speak(text, [display, this](bool speaking) {
            display->SetEmotion(speaking ? "talking" : (pondering_shown_ ? "pondering" : "thinking"));
        });
        display->SetEmotion(pondering_shown_ ? "pondering" : "thinking");
    }

    bool Think(const std::string& question, std::string& answer, std::string& error) {
        think_start_us_ = esp_timer_get_time();
        filler_said_ = false;
        pondering_shown_ = false;
        brain_error_ = kBrainBusy;
        const int64_t deadline = think_start_us_ + kBrainDeadlineUs;
        bool refused[kServices] = {!Usable(kCloudflare), !Usable(kOpenRouter)};
        if (refused[kCloudflare] && refused[kOpenRouter]) {
            brain_error_ = HasKey(kCloudflare) || HasKey(kOpenRouter) ? kBrainDayLimit : kBrainNoKey;
        }
        for (const BrainTry& t : kBrainTries) {
            if (stop_requested_) {
                break;
            }
            int64_t t_try = esp_timer_get_time();
            if (refused[t.service] || deadline - t_try < 3000000) {
                continue;
            }
            answer = AskBrain(question, t, std::min(deadline, t_try + (int64_t)t.budget_ms * 1000));
            ESP_LOGI(kTag, "TIMING brain try (%s): %s, %d ms", t.models[0], answer.empty() ? "no answer" : "ok",
                     (int)((esp_timer_get_time() - t_try) / 1000));
            if (!answer.empty()) {
                brain_error_ = kBrainOk;
                return true;
            }
            if (brain_error_ == kBrainDayLimit || brain_error_ == kBrainMinuteLimit || brain_error_ == kBrainBadKey) {
                // the other models of this service would refuse for the same reason: go to the next service
                ESP_LOGW(kTag, "%s refused, reason %d", t.service == kCloudflare ? "Cloudflare" : "OpenRouter", (int)brain_error_);
                refused[t.service] = true;
                if (brain_error_ == kBrainDayLimit) {
                    time_t now = time(nullptr);
                    service_off_until_[t.service] = std::min(now + 3600, (now / 86400 + 1) * 86400);
                }
            } else if (brain_error_ == kBrainNoNet) {
                vTaskDelay(pdMS_TO_TICKS(500));  // a short break in the Wi-Fi: give it a moment
            }
        }
        error = "No answer from the brain, reason " + std::to_string((int)brain_error_);
        return false;
    }

    // Says why there is no answer. Phrases that are not in bmo_phrases.h need the internet, so without
    // it the phrase from memory is used and the reason is only on the screen.
    void SayBrainError() {
        static const char* const kFromMemory = "Не получилось придумать ответ, попробуй ещё раз.";
        switch (brain_error_) {
            case kBrainNoNet:
                SayFixed(kFromMemory, "Нет связи с интернетом. Попробуй ещё раз.");
                break;
            case kBrainDayLimit:
                SayFixed("Бесплатные вопросы на сегодня закончились. Время, таймеры и погода работают.");
                break;
            case kBrainMinuteLimit:
                SayFixed("Слишком много вопросов подряд. Подожди минутку.");
                break;
            case kBrainBadKey:
                SayFixed("Сервис ответов не принял ключ. Проверь его в меню.");
                break;
            case kBrainNoKey:
                SayFixed("Сначала добавь ключ для ответов в меню.");
                break;
            default:
                SayFixed(kFromMemory, "Бесплатные модели сейчас заняты. Попробуй ещё раз.");
                break;
        }
    }
};

#endif  // BMO_ASSISTANT_H
