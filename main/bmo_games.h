#ifndef BMO_GAMES_H
#define BMO_GAMES_H

// BMO: игры (вкладка «Игры» в меню). Этот файл — «мост» между играми и платой:
// кнопки, экран, звук, рекорды. Сами игры лежат в bmo_dino.h, bmo_galaga.h, bmo_td.h и про плату
// ничего не знают — поэтому их проверяют на Mac до прошивки.
//
// Как рисуется: игра сама отправляет на панель только изменившиеся кусочки кадра (bmo_gfx.h),
// LVGL на время игры «спит» (блокировка дисплея удерживается). Кнопки — быстрый режим драйвера
// (bmo_buttons.h): состояние «нажата сейчас» и «нажали с прошлого кадра». Звуки играются в
// отдельной задаче и игру не задерживают. Зелёная кнопка — выход из игры.
// Настройки скоростей — bmo_games_config.h.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>

#include <lvgl.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <nvs.h>

#include "board.h"
#include "display.h"
#include "bmo_assistant.h"
#include "bmo_buttons.h"
#include "bmo_tts.h"

// Буферы отправки кадра должны лежать во внутренней DMA-памяти (до подключения bmo_gfx.h)
#define BMO_GFX_ALLOC_DMA(n) heap_caps_malloc((n), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)
#define BMO_GFX_FREE(p) heap_caps_free(p)

#include "bmo_game_host.h"
#include "bmo_games_config.h"
#include "bmo_gfx.h"
#include "bmo_dino.h"
#include "bmo_galaga.h"
#include "bmo_td.h"

class BmoGames {
public:
    // Названия игр для списка в меню (порядок = номер для Play)
    static const char* GameName(int index) {
        static const char* const kNames[] = {"Динозаврик", "Стрельба по мухам", "Защита базы"};
        return index >= 0 && index < kCount ? kNames[index] : "";
    }
    static constexpr int kCount = 3;

    // Выгрузка кусочка кадра прямо в контроллер дисплея (задаёт файл платы)
    static void SetRawFlusher(std::function<void(const uint16_t*, int, int, int, int)> fn) {
        flusher() = std::move(fn);
    }

    // Запускает игру и возвращается, когда игрок вышел (зелёная кнопка)
    static void Play(int game) {
        if (game < 0 || game >= kCount || !flusher()) {
            return;
        }
        StartSoundTask();
        xQueueReset(sound_queue());
        auto display = Board::GetInstance().GetDisplay();
        {
            DisplayLockGuard lock(display);  // LVGL спит, пока идёт игра
            BmoButtons::SetFast(true);
            BmoButtons::TakePressed();  // забыть нажатия, сделанные в меню
            DeviceHost host;
            switch (game) {
                case 0: {
                    BmoDino dino(host);
                    dino.Run();
                    break;
                }
                case 1: {
                    BmoGalaga* galaga = new BmoGalaga(host);  // в куче: объект большой, стек задачи небольшой
                    galaga->Run();
                    delete galaga;
                    break;
                }
                case 2: {
                    BmoTd* td = new BmoTd(host);  // в куче: объект большой (карта, враги, башни)
                    td->Run();
                    delete td;
                    break;
                }
            }
            BmoButtons::SetFast(false);
            BmoButtons::DrainEvents();
            // Панель теперь заполнена игрой: просим LVGL перерисовать весь экран
            lv_obj_invalidate(lv_screen_active());
        }
    }

private:
    static std::function<void(const uint16_t*, int, int, int, int)>& flusher() {
        static std::function<void(const uint16_t*, int, int, int, int)> fn;
        return fn;
    }

    // ---- Звук: отдельная задача, игра только кладёт номер звука в очередь ----

    static QueueHandle_t& sound_queue() {
        static QueueHandle_t q = xQueueCreate(8, sizeof(int));
        return q;
    }

    static void StartSoundTask() {
        static bool started = false;
        if (!started) {
            started = true;
            xTaskCreate(&BmoGames::SoundTask, "bmo_sfx", 5120, nullptr, 2, nullptr);
        }
    }

    static void SoundTask(void*) {
        while (true) {
            int id = 0;
            if (xQueueReceive(sound_queue(), &id, portMAX_DELAY) == pdTRUE) {
                PlaySfx(id);
            }
        }
    }

    static void PlaySfx(int id) {
        switch (id) {
            case kSfxJump:
                BmoTts::Beep(1, 700, 25, 0);
                BmoTts::Beep(1, 1000, 35, 0);
                break;
            case kSfxDie:
                BmoTts::Beep(1, 420, 80, 0);
                BmoTts::Beep(1, 300, 100, 0);
                BmoTts::Beep(1, 200, 180, 0);
                break;
            case kSfxMilestone:
                BmoTts::Beep(2, 1100, 45, 45);
                break;
            case kSfxStart:
                BmoTts::Beep(1, 600, 40, 0);
                break;
            case kSfxShoot:
                BmoTts::Beep(1, 1500, 18, 0);
                break;
            case kSfxEnemyHit:
                BmoTts::Beep(1, 500, 35, 0);
                BmoTts::Beep(1, 350, 50, 0);
                break;
            case kSfxPlayerHit:
                BmoTts::Beep(1, 250, 120, 0);
                BmoTts::Beep(1, 180, 200, 0);
                break;
            case kSfxLevelUp:
                BmoTts::Beep(1, 700, 60, 0);
                BmoTts::Beep(1, 900, 60, 0);
                BmoTts::Beep(1, 1200, 90, 0);
                break;
            default:
                break;
        }
    }

    // ---- Рекорды (NVS "bmo") ----

    // game 2 — не рекорд, а сохранение кампании «Защиты базы» (уровень, шансы, зерно карт одним числом)
    static const char* HiKey(int game) { return game == 0 ? "hi_dino" : (game == 1 ? "hi_flies" : "td_save"); }

    // ---- «Плата» для игры ----

    class DeviceHost : public BmoGameHost {
    public:
        uint8_t Held() override { return BmoButtons::Held(); }
        uint8_t TakePressed() override { return BmoButtons::TakePressed(); }
        int64_t NowUs() override { return esp_timer_get_time(); }
        uint32_t Rand() override { return esp_random(); }
        void Present(const uint16_t* pixels, int x0, int y0, int x1, int y1) override {
            auto& f = flusher();
            if (f) {
                f(pixels, x0, y0, x1, y1);
            }
        }
        void Sfx(int id) override {
            if (id == kSfxShoot && uxQueueMessagesWaiting(sound_queue()) > 0) {
                return;  // выстрелы сыплются часто: если звук ещё играет, новый не копим
            }
            int v = id;
            xQueueSend(sound_queue(), &v, 0);  // очередь полна — звук просто пропускаем
        }
        int GetHi(int game) override {
            nvs_handle_t handle;
            int32_t value = 0;
            if (nvs_open("bmo", NVS_READONLY, &handle) == ESP_OK) {
                nvs_get_i32(handle, HiKey(game), &value);
                nvs_close(handle);
            }
            return (int)value;
        }
        void SetHi(int game, int value) override {
            nvs_handle_t handle;
            if (nvs_open("bmo", NVS_READWRITE, &handle) == ESP_OK) {
                nvs_set_i32(handle, HiKey(game), value);
                nvs_commit(handle);
                nvs_close(handle);
            }
        }
        void FrameEnd() override { vTaskDelay(1); }  // минимальная пауза: отдать процессор другим задачам
        void Alive() override {
            int64_t now = esp_timer_get_time();
            if (now - last_alive_us_ > 1000000) {
                last_alive_us_ = now;
                BmoAssistant::Instance().NoteButtonActivity();  // игрок на месте: экран не гасим
            }
        }

    private:
        int64_t last_alive_us_ = 0;
    };
};

#endif  // BMO_GAMES_H
