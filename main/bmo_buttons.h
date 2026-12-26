// BMO: кнопки на расширителе PCF8574 (модуль на штатном разъёме I2C кодека).
//
// Драйвер: задача раз в 20 мс опрашивает модуль, снимает дребезг и кладёт события
// в очередь. События забирает задача меню (bmo_menu.h). Никакого вывода в монитор
// в рабочем режиме нет — только при проблемах с шиной.
//
// Подключение модуля (штатный разъём I2C платы):
//   VCC -> 3.3V, GND -> GND, SDA -> IO16, SCL -> IO15,
//   DIP-адрес 1-2-3 в OFF (= адрес 0x20). Пин INT пока не используем.
// Кнопки сажаются между выводами P0..P6 и GND (нажата = 0, отпущена = 1,
// подтяжки встроенные в PCF8574, внешних резисторов не нужно).
//
// Назначение (согласовано с пользователем 2026-11-16):
//   P0..P3 — крестовина: вверх/вниз/влево/вправо
//   P4 — треугольник = OK      P5 — красная = назад      P6 — зелёная = меню

#pragma once

#include <driver/i2c_master.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include "esp_log.h"
#include "bmo_anim_config.h"

#define BMO_BTN_I2C_ADDR 0x20  // DIP 1-2-3 в OFF
#define BMO_BTN_TAG      "BmoBtn"

// Кнопки по битам порта PCF8574
enum BmoButton : uint8_t {
    BMO_BTN_UP = 0,     // P0 — крестовина вверх
    BMO_BTN_DOWN = 1,   // P1 — крестовина вниз
    BMO_BTN_LEFT = 2,   // P2 — крестовина влево
    BMO_BTN_RIGHT = 3,  // P3 — крестовина вправо
    BMO_BTN_OK = 4,     // P4 — треугольник
    BMO_BTN_BACK = 5,   // P5 — красная
    BMO_BTN_MENU = 6,   // P6 — зелёная
};

enum BmoButtonEventType : uint8_t {
    BMO_EVT_PRESS = 0,   // короткое нажатие (отпущена быстрее, чем BMO_BTN_LONG_MS)
    BMO_EVT_LONG,        // удержана дольше BMO_BTN_LONG_MS (приходит один раз)
    BMO_EVT_REPEAT,      // крестовина удерживается: автоповтор после BMO_BTN_REPEAT_DELAY_MS
    BMO_EVT_RELEASE,     // отпущена (нужно меню только чтобы сбросить автоповтор)
};

struct BmoButtonEvent {
    uint8_t button;  // BmoButton
    uint8_t type;    // BmoButtonEventType
};

class BmoButtons {
public:
    // Запускает опрос. `bus` — уже созданная шина I2C кодека. Очередь событий
    // забирает меню через TakeEvent().
    static void Start(i2c_master_bus_handle_t bus) {
        Get().bus_ = bus;
        Get().queue_ = xQueueCreate(16, sizeof(BmoButtonEvent));
        xTaskCreate(&BmoButtons::TaskEntry, "bmo_btn", 4096, nullptr, 2, nullptr);
    }

    // true, если событие есть (заполняет ev); false, если очередь пуста
    static bool TakeEvent(BmoButtonEvent& ev) {
        return Get().queue_ != nullptr && xQueueReceive(Get().queue_, &ev, 0) == pdTRUE;
    }

    // Модуль отвечает на шине (меню рисует пункты кнопок только если он есть)
    static bool Present() { return Get().present_; }

    // --- Для игр (bmo_games.h) ---
    // Быстрый режим: опрос чаще и без задержки антидребезга на нажатие — отклик кнопки ~5-10 мс
    // вместо ~60 мс. Включается на время игры.
    static void SetFast(bool fast) { Get().fast_ = fast; }
    // Кнопки, нажатые прямо сейчас: бит (1 << BmoButton) = 1, если кнопка зажата
    static uint8_t Held() { return Get().down_; }
    // Кнопки, которые нажали с прошлого вызова (короткое нажатие не теряется между кадрами)
    static uint8_t TakePressed() { return __atomic_exchange_n(&Get().latched_, (uint8_t)0, __ATOMIC_ACQ_REL); }
    // Выбросить накопленные события меню (после игры, чтобы меню не «поймало» нажатия из игры)
    static void DrainEvents() {
        BmoButtonEvent ev;
        while (TakeEvent(ev)) {
        }
    }

private:
    static constexpr int kPollMs = 20;          // период опроса в меню
    static constexpr int kFastPollMs = 5;       // период опроса в играх (если тик FreeRTOS 10 мс — будет 10)

    // Реальный период цикла в миллисекундах (с учётом тика FreeRTOS)
    int PeriodTicks() const {
        TickType_t t = pdMS_TO_TICKS(fast_ ? kFastPollMs : kPollMs);
        return t < 1 ? 1 : (int)t;
    }
    int PeriodMs() const { return PeriodTicks() * (int)portTICK_PERIOD_MS; }
    int DebounceTicks() const { return fast_ ? 1 : 2; }  // меню: 2 подряд = 40 мс; игры: сразу
    int LongPressTicks() const { return BMO_BTN_LONG_MS / PeriodMs(); }
    int RepeatDelayTicks() const { return BMO_BTN_REPEAT_DELAY_MS / PeriodMs(); }
    int RepeatPeriodTicks() const { return BMO_BTN_REPEAT_PERIOD_MS / PeriodMs(); }

    static BmoButtons& Get() {
        static BmoButtons instance;
        return instance;
    }

    i2c_master_bus_handle_t bus_ = nullptr;
    i2c_master_dev_handle_t dev_ = nullptr;
    QueueHandle_t queue_ = nullptr;
    bool present_ = false;
    volatile bool fast_ = false;      // режим игр
    volatile uint8_t down_ = 0;       // нажатые сейчас (бит = 1 << кнопка)
    volatile uint8_t latched_ = 0;    // нажатые с прошлого TakePressed()

    static void TaskEntry(void* arg) {
        Get().Run();
        vTaskDelete(nullptr);
    }

    void Run() {
        uint8_t prev = 0xFF;             // предыдущее стабильное состояние
        uint8_t candidate = 0xFF;        // состояние-кандидат на «стабильное»
        int stable_count = 0;            // сколько опросов подряд оно держится
        int hold_ticks[8] = {0};         // сколько тиков удерживается каждая нажатая кнопка
        bool long_sent[8] = {false};     // долгое нажатие/автоповтор для неё уже послан
        int failures = 0;                // сколько чтений подряд не удалось
        int cooldown = 0;                // пауза перед следующей пробой модуля (в тиках опроса)
        TickType_t last_hb = xTaskGetTickCount();

        while (true) {
            if (!present_) {
                if (cooldown > 0) {
                    cooldown--;
                } else if (i2c_master_probe(bus_, BMO_BTN_I2C_ADDR, pdMS_TO_TICKS(200)) == ESP_OK) {
                    i2c_device_config_t dev_cfg = {
                        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                        .device_address = BMO_BTN_I2C_ADDR,
                        .scl_speed_hz = 100000,
                    };
                    if (i2c_master_bus_add_device(bus_, &dev_cfg, &dev_) == ESP_OK) {
                        present_ = true;
                        ESP_LOGI(BMO_BTN_TAG, "PCF8574 найден по адресу 0x%02X", BMO_BTN_I2C_ADDR);
                        cooldown = 5;  // дать модулю очнуться перед первым чтением
                    } else {
                        dev_ = nullptr;
                        cooldown = 50;  // не смогли занять дескриптор — секунда паузы
                    }
                } else {
                    cooldown = 50;  // модуля нет: не дёргаем шину чаще раза в секунду
                }
            }

            if (present_) {
                // Одна транзакция: записать 0xFF (все пины — входы со слабыми подтяжками) и прочитать
                uint8_t setup = 0xFF;
                uint8_t state = 0;
                if (i2c_master_transmit_receive(dev_, &setup, 1, &state, 1, pdMS_TO_TICKS(100)) == ESP_OK) {
                    failures = 0;
                    // антидребезг: состояние считается установившимся после kDebounceTicks подряд
                    if (state == candidate) {
                        if (stable_count < DebounceTicks()) {
                            stable_count++;
                        }
                    } else {
                        candidate = state;
                        stable_count = 1;
                    }
                    if (stable_count >= DebounceTicks() && state != prev) {
                        // стабильное состояние изменилось
                        uint8_t released = prev & ~state;  // биты 1->0: нажатые
                        uint8_t let_go = state & ~prev;    // биты 0->1: отпущенные
                        for (int pin = 0; pin < 8; pin++) {
                            if (released & (1 << pin)) {
                                hold_ticks[pin] = 0;
                                long_sent[pin] = false;
                                __atomic_fetch_or(&latched_, (uint8_t)(1 << pin), __ATOMIC_ACQ_REL);
                                // Зелёная (меню) решает «короткое или долгое» по отпускании,
                                // поэтому её PRESS откладывается; у остальных кнопок он сразу.
                                if (pin != BMO_BTN_MENU) {
                                    Put(pin, BMO_EVT_PRESS);
                                }
                            }
                            if (let_go & (1 << pin)) {
                                bool was_long = long_sent[pin];
                                hold_ticks[pin] = 0;
                                long_sent[pin] = false;
                                if (pin == BMO_BTN_MENU && !was_long) {
                                    Put(pin, BMO_EVT_PRESS);  // короткое нажатие зелёной — по отпускании
                                }
                                Put(pin, BMO_EVT_RELEASE);
                            }
                        }
                        prev = state;
                        down_ = (uint8_t)~prev;  // нажата = 0 на выводе
                    }
                    // удержание: долгое нажатие и автоповтор крестовины
                    for (int pin = 0; pin < 8; pin++) {
                        if (!(prev & (1 << pin))) {  // кнопка сейчас нажата
                            hold_ticks[pin]++;
                            if (!long_sent[pin] && hold_ticks[pin] >= LongPressTicks()) {
                                long_sent[pin] = true;
                                Put(pin, BMO_EVT_LONG);
                            } else if (long_sent[pin] && pin <= BMO_BTN_RIGHT &&
                                       hold_ticks[pin] >= LongPressTicks() + RepeatDelayTicks() &&
                                       (hold_ticks[pin] - LongPressTicks() - RepeatDelayTicks()) %
                                           RepeatPeriodTicks() == 0) {
                                Put(pin, BMO_EVT_REPEAT);
                            }
                        }
                    }
                } else if (++failures >= 5) {
                    // Одна-две ошибки на общей с кодеком шине — не повод терять кнопки на 2 секунды.
                    failures = 0;
                    // Модуль пропал (паяли, провода, питание). Аккуратно закрываем его сессию:
                    // без rm_device повторные add_device копят дескрипторы и ломают драйвер шины.
                    ESP_LOGW(BMO_BTN_TAG, "PCF8574 перестал отвечать — проверьте провода и питание 3.3V");
                    i2c_master_bus_wait_all_done(bus_, pdMS_TO_TICKS(1000));
                    if (dev_ != nullptr) {
                        i2c_master_bus_rm_device(dev_);
                        dev_ = nullptr;
                    }
                    present_ = false;
                    cooldown = 100;  // ~2 с паузы, потом пробуем найти заново
                    prev = candidate = 0xFF;
                    down_ = 0;
                    stable_count = 0;
                    memset(hold_ticks, 0, sizeof(hold_ticks));
                    memset(long_sent, 0, sizeof(long_sent));
                }
            }

            TickType_t now = xTaskGetTickCount();
            if (now - last_hb > pdMS_TO_TICKS(60000)) {
                last_hb = now;
                if (!present_) {
                    ESP_LOGW(BMO_BTN_TAG, "модуль не найден — жду (VCC->3.3V, SDA->16, SCL->15, DIP в OFF)");
                }
            }
            vTaskDelay(PeriodTicks());
        }
    }

    void Put(uint8_t button, uint8_t type) {
        BmoButtonEvent ev{button, type};
        xQueueSend(queue_, &ev, 0);
    }
};
